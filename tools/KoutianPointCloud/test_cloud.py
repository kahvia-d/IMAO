"""Offline regression tests. Fixtures are synthetic and need no game installation."""
import io
import json
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from generate import match_chests, render
from local_scene import directory, placement, plain_record, read_scene


def entity(z=-750.0):
    # A minimal Entity with a translation table. No game records in test fixtures.
    data = bytearray(160)
    pack = lambda fmt, start, *v: struct.pack_into("<"+fmt, data, start, *v)
    pack("I", 0, 48)
    slots = [0]*18
    slots[0], slots[4], slots[5], slots[7], slots[15], slots[17] = 4, 8, 12, 16, 20, 24
    pack("HH18H", 4, 40, 28, *slots)
    pack("i6I", 48, 44, 76, 84, 88, 123, 16, 1602)
    pack("HHH", 76, 6, 8, 4)
    pack("iI", 84, 8, 16)
    pack("HHHHH", 92, 10, 16, 4, 8, 12 if z is not None else 0)
    pack("i3f", 104, 12, 450, 800, z or 0)
    pack("I6s", 128, 6, b"Entity")
    pack("I1s", 140, 1, b"A")
    pack("I1s", 148, 1, b"B")
    return data


class LocalSceneTests(unittest.TestCase):
    def test_signed_game_coordinates_and_default_z(self):
        p = placement(entity(), 123)
        self.assertEqual((p["x"], p["y"], p["z"], p["area"]), (4.5, 8.0, -7.5, 1602))
        self.assertFalse(p["defaultZ"])
        missing = placement(entity(None), 123)
        self.assertTrue(missing["defaultZ"])
        self.assertEqual(missing["z"], 0)
        self.assertFalse(placement(entity(0.0), 123)["defaultZ"])
        with self.assertRaises(ValueError):
            placement(entity(), 321)
        with self.assertRaises(ValueError):
            placement(entity(float("nan")), 123)

    def test_unsupported_index_is_rejected(self):
        data = bytearray(700)
        struct.pack_into("<BIIqq", data, 550, 1, 0x5A6F12E1, 12, 20, 200)
        with self.assertRaisesRegex(ValueError, "Protected or unsupported"):
            directory(io.BytesIO(data))

    def test_only_plain_records_with_matching_headers(self):
        header = struct.pack("<qqqi20xB4x", 0, 4, 4, 0, 0)
        data = header + bytes(4)
        meta = struct.pack("<IBII", 0xE0000000, 0, 4, 0)
        self.assertEqual(plain_record(io.BytesIO(data), meta, len(data), 0), bytes(4))
        self.assertIsNone(plain_record(io.BytesIO(), meta, 0, -1))
        self.assertIsNone(plain_record(io.BytesIO(), bytes(13), 0, 0))
        with self.assertRaises(ValueError):
            plain_record(io.BytesIO(data), meta, len(data)-1, 0)

    def test_skipped_patch_never_revives_stale_position(self):
        with TemporaryDirectory() as tmp:
            client = Path(tmp) / "Client"
            base = client / "Content/Paks/pakchunk43-WindowsNoEditor.pak"
            update = client / "Saved/Resources/v/Resource/patch/pakchunk43-WindowsNoEditor_P.pak"
            for path in (base, update):
                path.parent.mkdir(parents=True)
                path.touch()
            directories = [({123: 0}, b"", 0), ({123: -1}, b"", 0)]
            with patch("local_scene.directory", side_effect=directories), \
                 patch("local_scene.plain_record", side_effect=[entity(), None]):
                rows, stats, version = read_scene(Path(tmp))
            self.assertEqual((rows, version), ([], "patch"))
            self.assertEqual(stats[1]["skipped"], 1)


class DisplayTests(unittest.TestCase):
    def test_only_unique_same_floor_matches(self):
        items = [{"id": "qzx_02", "location": [{"floorId": "1", "level": "-2/1", "x": 450, "y": 800}]}]
        row = dict(group="chest", id=1, x=4.5, y=8, area=1602)
        for invalid in ({"area": 1601}, {"x": 4.61}, {"group": "other"}):
            self.assertEqual(match_chests([row | invalid], items), (0, 1))
        self.assertEqual(match_chests([row, row | {"id": 2}], items), (0, 1))
        self.assertEqual(match_chests([row], items*2), (0, 2))
        self.assertEqual(match_chests([row], items), (1, 1))
        self.assertEqual(row["label"], "基准奇藏箱")

    def test_html_embeds_plain_data_without_script_injection(self):
        model = {"name": "</script><script>alert(0)</script>"}
        html = render(model)
        embedded = html.split('type="application/json">', 1)[1].split("</script>", 1)[0]
        self.assertEqual(json.loads(embedded), model)


if __name__ == "__main__":
    unittest.main()
