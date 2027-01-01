"""Stage both native tables from the incoming archive, or check them offline."""
import argparse
import hashlib
import json
import math
import struct
import sys
from collections import Counter
from dataclasses import astuple
from pathlib import Path

import generate
from matching import Point, cell, neighbors, write_audit

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RUNTIME = ROOT / "IMao-Core/src/Runtime"
sys.path.insert(0, str(HERE.parent / "KoutianPointCloud"))
from local_scene import directory, placement, plain_record


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def catalogue(root):
    manifest = load(root / "manifest.json")
    aliases = manifest["aliases"]
    types = {}
    states = manifest["states"]
    for state in states:
        for group in load(root / "catalogs" / f"catalog-{state['state']}.json"):
            if group["name"] in ("角色", "武器"):
                continue
            for leaf in group["children"]:
                if isinstance(leaf.get("children"), list):
                    continue
                tid = aliases.get(leaf["id"], leaf["id"])
                category = (leaf.get("tableName") or group["name"]).split("-")[-1]
                value = leaf["name"], category
                if not all(value) or types.setdefault(tid, value) != value:
                    raise ValueError(f"Invalid or conflicting catalogue type {tid}")

    points = {}
    for state in states:
        scene = state["state"]
        start = len(points)
        for group in load(root / "states" / f"state-{scene}.json"):
            tid = aliases.get(group["id"], group["id"])
            name, category = types[tid]
            for item in group["location"]:
                pid = item["id"]
                if (pid in points or str(int(pid)) != pid or item["stateId"] != scene
                        or aliases.get(item["typeId"], item["typeId"]) != tid):
                    raise ValueError(f"Invalid point identity in scene {scene}: {pid}")
                x, y = item["x"] / 100, item["y"] / 100
                if not all(map(math.isfinite, (x, y))):
                    raise ValueError(f"Invalid coordinates for {pid}")
                points[pid] = Point(pid, scene, item["countryId"], tid, name, category,
                                    item["floorId"], item["gravityType"], x, y)
        if len(points) - start != state["points"]:
            raise ValueError(f"Unexpected number of points in scene {scene}")
    return list(points.values())


def packages(client):
    base = client / "Content/Paks/pakchunk43-WindowsNoEditor.pak"
    patches = list((client / "Saved/Resources").glob("*/Resource/*/pakchunk43-WindowsNoEditor_P.pak"))
    if not base.is_file() or len(patches) != 1:
        raise ValueError(f"Expected a game Client with base package and one patch, found "
                         f"base={base.is_file()}, patches={len(patches)}. Check -GameClient.")
    return [base, patches[0]]


def read_entities(points, paths):
    scenes = {p.scene for p in points}
    cells = {c for p in points for c in neighbors(p)}
    entities = {}
    for path in paths:
        counts = Counter()
        with path.open("rb") as stream:
            index, meta, start = directory(stream, levels=scenes)
            counts["entries"] = len(index)
            for key, loc in sorted(index.items(), key=lambda pair: pair[1]):
                # A patch shadows its base record even if its position is unavailable.
                entities.pop(key, None)
                data = plain_record(stream, meta, start, loc)
                if data is None:
                    counts["unsupported"] += 1
                    continue
                try:
                    entry = placement(data, key[1], survey_only=False)
                except (KeyError, ValueError, struct.error) as error:
                    counts[f"invalid ({error})"] += 1
                    continue
                if entry is None:
                    counts["no position"] += 1
                elif cell(key[0], entry["x"], entry["y"]) in cells:
                    entities[key] = entry
        print(path.name, dict(counts), flush=True)
    missing = scenes - {key[0] for key in entities}
    if missing:
        raise ValueError(f"No local scene positions near catalogue points in scenes {sorted(missing)}")
    return entities


def fingerprint(points):
    # Hash the actual matching inputs. Upstream can change points without
    # changing a version, and two catalogues can give the same ID different names.
    rows = sorted(astuple(p) for p in points)
    return digest(json.dumps(rows, ensure_ascii=False, separators=(",", ":")))


def verify(points, receipt, tables):
    if receipt["points"] != len(points) or receipt["inputSha256"] != fingerprint(points):
        raise ValueError("Elevation inputs changed. Run Sync-KuroMapData.ps1 -ElevationsOnly.")
    if receipt["rulesSha256"] != rules_digest():
        raise ValueError("Elevation rules changed. Run Sync-KuroMapData.ps1 -ElevationsOnly.")
    for name in ("MarkerElevation.inc", "AnchorPositions.inc"):
        if digest((tables / name).read_text(encoding="utf-8")) != receipt["tables"][name]:
            raise ValueError(f"Stale elevation table {name}")
    print(f"Verified local patch {receipt['patch']}: {receipt['heights']}/{len(points)} heights, "
          f"{receipt['anchors']} verified XYZ")


def rules_digest():
    return digest("".join((HERE / name).read_text(encoding="utf-8")
                          for name in ("entity-types.json", "matching.py", "generate.py", "refresh.py",
                                       "../KoutianPointCloud/local_scene.py")))


def stage(points, client, output):
    def package_state():
        return [(p, p.stat().st_size, p.stat().st_mtime_ns) for p in packages(client)]

    inputs = package_state()
    paths = [p for p, _, _ in inputs]
    print(f"Scanning local game patch {paths[1].parent.name} for {len(points)} points", flush=True)
    entities = read_entities(points, paths)
    output.mkdir(parents=True, exist_ok=True)
    audit = output / "all-points-z.csv"
    count = write_audit(audit, points, entities)
    anchors = {}
    heights = generate.generate(audit, anchors)
    positions = generate.render_positions(anchors, entities)
    if not anchors or inputs != package_state():
        raise ValueError("No verified anchors or game packages changed during scan")
    tables = {"MarkerElevation.inc": heights, "AnchorPositions.inc": positions}
    receipt = dict(patch=paths[1].parent.name, points=len(points), heights=count, anchors=len(anchors),
                   inputSha256=fingerprint(points), rulesSha256=rules_digest(),
                   tables={name: digest(text) for name, text in tables.items()})
    for name, text in tables.items():
        (output / name).write_text(text, encoding="utf-8", newline="\n")
    (output / "snapshot.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8", newline="\n")
    verify(points, receipt, output)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--map-root", type=Path, default=ROOT / "Assets/KuroMap")
    cli.add_argument("--client", type=Path)
    mode = cli.add_mutually_exclusive_group(required=True)
    mode.add_argument("--stage", type=Path)
    mode.add_argument("--check", action="store_true")
    args = cli.parse_args()
    if args.check:
        verify(catalogue(args.map_root), load(HERE / "snapshot.json"), RUNTIME)
    elif args.client:
        stage(catalogue(args.map_root), args.client, args.stage)
    else:
        cli.error("--stage requires --client")
