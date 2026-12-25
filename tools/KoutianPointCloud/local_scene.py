"""Read plain entity placements from the local version-12 config package (Levels/8 by default).

No package discovery, protected content, decompression, or general asset export.
Index format here is specific to the inspected build. Refuse other layouts.
"""

import math
import struct
from collections import Counter
from pathlib import Path
from typing import BinaryIO


def check(condition, message):
    if not condition:
        raise ValueError(message)


def read_at(stream, start, length):
    stream.seek(start)
    result = stream.read(length)
    check(len(result) == length, "Truncated package")
    return result


def directory(stream: BinaryIO, *, levels=None):
    """Read only named levels. The default single-world caller uses integer keys."""
    allowed = {f"Levels/{level}/": level for level in (levels if levels is not None else (8,))}
    length = stream.seek(0, 2)
    check(length > 512, "Invalid package size")
    footer = read_at(stream, length - 512, 512)
    magic = footer.rfind(struct.pack("<I", 0x5A6F12E1))
    check(17 <= magic <= len(footer) - 44, "Unrecognized package footer")
    flag, _, version, start, size = struct.unpack_from("<BIIqq", footer, magic - 1)
    check(flag == 0 and version == 12, "Protected or unsupported index")
    check(start > 0 and 12 < size <= 24_000_000 and start + size < length, "Invalid index")
    header = read_at(stream, start, size)
    mount = b"../../../Client/Content/Aki/Config/UniverseEditorConfig/\0"
    n = struct.unpack_from("<i", header)[0]
    check(n == len(mount) and header[4:4+n] == mount, "Unexpected config mount")
    total, _, path_table = struct.unpack_from("<iQi", header, 4+n)
    check(path_table in (0, 1), "Unrecognized catalogue layout")
    pos = 4 + n + 16 + 36 * path_table
    present, offset, count = struct.unpack_from("<iqq", header, pos)
    check(present == 1 and 4 <= count <= 40_000_000 and
          start + size <= offset <= length - count, "Missing plain directory")
    pos += 40
    meta_size = struct.unpack_from("<i", header, pos)[0]
    check(0 < meta_size <= size - pos - 4 and meta_size % 13 == 0, "Unsupported metadata")
    metadata = header[pos+4:pos+4+meta_size]
    data = read_at(stream, offset, count)
    cursor = 0

    def integer():
        nonlocal cursor
        value = struct.unpack_from("<i", data, cursor)[0]
        cursor += 4
        return value

    def name():
        nonlocal cursor
        chars = integer()
        check(abs(chars) <= 2048, "Invalid catalogue string")
        end = cursor + (chars if chars >= 0 else -2 * chars)
        check(end <= len(data), "Truncated catalogue string")
        value = data[cursor:end].decode("utf-8" if chars >= 0 else "utf-16le")
        cursor = end
        return value.rstrip("\0")

    records = {}
    folders = integer()
    check(0 < folders <= 100_000 and 0 < total <= 1_000_000, "Invalid catalogue size")
    seen = 0
    for _ in range(folders):
        path = name()
        entries = integer()
        check(0 <= entries <= total - seen, "Invalid catalogue count")
        seen += entries
        for _ in range(entries):
            file_name, location = name(), integer()
            if path not in allowed:
                continue
            stem = file_name.removesuffix(".bytes")
            check(stem.isdecimal() and file_name.endswith(".bytes"), "Unexpected level entry")
            key = int(stem) if levels is None else (allowed[path], int(stem))
            check(key not in records, "Duplicate level entity")
            records[key] = location
    check(seen == total, "Incomplete directory")
    return records, metadata, start


def plain_record(stream, metadata, start, location):
    # Only accept explicitly plain, uncompressed entries with matching headers.
    if location < 0:
        return None
    check(location % 13 == 0 and location+13 <= len(metadata), "Invalid entry location")
    tag, flags, size, offset = struct.unpack_from("<IBII", metadata, location)
    if tag != 0xE0000000 or flags != 0:
        return None
    check(0 < size <= 2_000_000 and offset + 53 + size <= start, "Invalid record size")
    header = read_at(stream, offset, 53)
    at, stored, raw, method, flags = struct.unpack_from("<qqqi20xB", header)
    if flags != 0 or method != 0:
        return None
    check(at in (0, offset) and raw == stored == size, "Inconsistent record header")
    return read_at(stream, offset + 53, size)


def placement(data, expected_id, *, survey_only=True):
    """Read a small subset of the Entity FlatBuffer. Coordinates use game units."""
    def integer(p):
        return struct.unpack_from("<I", data, p)[0]

    def fields(slot):
        p = slot + integer(slot)
        v = p - struct.unpack_from("<i", data, p)[0]
        check(0 <= v <= len(data)-4, "Invalid vtable")
        size, width = struct.unpack_from("<HH", data, v)
        check(4 <= size <= 200 and size % 2 == 0 and v+size <= len(data) and
              4 <= width <= len(data)-p, "Invalid table")
        offsets = struct.unpack_from("<" + "H"*(size//2 - 2), data, v+4)
        check(all(not n or 4 <= n < width for n in offsets), "Invalid table field")
        return {j: p+n for j, n in enumerate(offsets) if n}

    def text(slot):
        p = slot + integer(slot)
        n = integer(p)
        check(n <= 1024 and p+4+n < len(data), "Invalid entity field")
        return data[p+4:p+4+n].decode("utf-8")

    root = fields(0)
    check(text(root[0]) == "Entity" and integer(root[7]) == expected_id, "Entity mismatch")
    area = integer(root[17]) if 17 in root else 0
    if survey_only and area not in (1601, 1602, 1603, 1612):
        return None
    pos = fields(fields(root[15])[0])
    xyz = [struct.unpack_from("<f", data, pos[j])[0]/100 if j in pos else 0.0
           for j in range(3)]
    check(all(math.isfinite(v) for v in xyz), "Nonfinite coordinates")
    if not any(xyz):
        return None
    x, y, z = xyz
    if survey_only and area == 1612 and not (2060 < x < 2270 and 3310 < y < 3530):
        return None
    return dict(id=expected_id, area=area, name=text(root[4]), kind=text(root[5]),
                x=x, y=y, z=z, defaultZ=2 not in pos)


def read_scene(game: Path):
    client = game / "Client"
    base = client / "Content/Paks/pakchunk43-WindowsNoEditor.pak"
    patches = sorted((client / "Saved/Resources").glob(
        "*/Resource/*/pakchunk43-WindowsNoEditor_P.pak"))
    check(len(patches) == 1, f"Expected one local config patch, found {len(patches)}")
    rows = {}
    stats = []
    for file in [base, *patches]:
        counts = Counter()
        with file.open("rb") as stream:
            records, metadata, start = directory(stream)
            counts["entries"] = len(records)
            for key, location in sorted(records.items(), key=lambda r: r[1]):
                # A newer, unreadable entry still invalidates the old one.
                rows.pop(key, None)
                data = plain_record(stream, metadata, start, location)
                if data is None:
                    counts["skipped"] += 1
                    continue
                try:
                    point = placement(data, key)
                except (KeyError, ValueError, struct.error) as error:
                    raise ValueError(f"Cannot parse entity {key} in {file.name}") from error
                if point is not None:
                    rows[key] = point
        stats.append(dict(counts))
    return [rows[i] for i in sorted(rows)], stats, patches[0].parent.name
