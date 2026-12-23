r"""Build an offline IMao point-cloud experiment for 叩天关.

From the repository root in PowerShell, load scripts/Enter-DevEnvironment.ps1,
then run python tools/KoutianPointCloud/generate.py [--game "...\Wuthering Waves Game"].
Only the output under out/ contains local game data.
"""
import argparse
import base64
import json
import math
import os
from pathlib import Path

from local_scene import check, read_scene


TOOL = Path(__file__).resolve().parent
ROOT = TOOL.parents[1]
OUTPUT = ROOT / "out/koutianguan"
PAIR = (141900072, 133900250)
CROSSING = (157800030, 157800031)
CHESTS = {"qzx_01": "朴素", "qzx_02": "基准", "qzx_03": "精密", "qzx_04": "辉光"}
TYPES = {
    "Teleport001": ("beacon", "小型信标"), "Gameplay314": ("lift", "升降梯"),
    "Gameplay_CXS_12": ("lift", "电梯呼叫器"), "Gameplay006": ("hook", "定点钩索"),
    "Gameplay_CXS_10": ("gate", "单向门"), "Cave_14": ("gate", "楼层连接点"),
}


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def classify(row):
    name = row["name"].removeprefix("TsEntity_").removeprefix("TsEntit_")
    kind = row["kind"]
    if kind in TYPES:
        group, label = TYPES[kind]
        if kind == "Cave_14":
            label = name.split("KTG")[-1]
    elif "Treasure" in kind or "宝箱" in name:
        group, label = "chest", name.split("_")[0]
    elif kind.startswith("Collect"):
        group, label = "collect", name.split("_")[-1]
    elif kind.startswith(("Monster", "Animal", "NPC", "Player")):
        group, label = "actor", name.split("_")[-1]
    else:
        group, label = "other", name.removeprefix("特殊_").removeprefix("玩法_")
    row.update(group=group, label=label or kind, name=name)


def match_chests(rows, records):
    """Attach only unambiguous XY, category and floor matches, in both directions."""
    candidates = []
    for item in records:
        if item["id"] not in CHESTS:
            continue
        for chest in item["location"]:
            if str(chest["floorId"]) != "1":
                continue
            floor = int(chest["level"].split("/")[0])
            near = [p for p in rows if p["group"] == "chest" and p["area"] == 1600-floor
                    and math.hypot(p["x"]-chest["x"]/100, p["y"]-chest["y"]/100) <= 0.1]
            candidates.append((near, item["id"]))
    ids = [p["id"] for near, _ in candidates for p in near]
    matched = 0
    for near, kind in candidates:
        if len(near) == 1 and ids.count(near[0]["id"]) == 1:
            near[0].update(label=CHESTS[kind] + "奇藏箱", matched=True)
            matched += 1
    return matched, len(candidates)


def floor_tiles():
    # Same tile grid as scripts/LayeredFeatureSources.ps1. Missing local art
    # should leave a usable point cloud, with a visible diagnostic.
    root = ROOT / "map-regions/layers"
    state = read_json(root / "layers.manifest.json")["states"]["8"]
    layer = next(layer for layer in state["layers"] if str(layer["id"]) == "1")
    folder = (root / state["resourceVersion"] / "8").resolve()
    tiles = []
    for level in layer["floors"]:
        for path in level["tiles"]:
            tile = (folder / path.lstrip("/")).resolve()
            check(tile.is_relative_to(folder) and tile.suffix == ".png", "Invalid tile")
            tx, ty = map(int, tile.stem.split("_"))
            tiles.append(dict(area=1600-int(level["id"].split("/")[0]),
                              x=(tx-1)*850, y=-ty*850,
                              src=base64.b64encode(tile.read_bytes()).decode("ascii")))
    check({tile["area"] for tile in tiles} == {1601, 1602, 1603}, "Incomplete floor plans")
    return tiles


def payload(rows, stats, version):
    by_id = {p["id"]: p for p in rows}
    check(len(by_id) == len(rows) and all(k in by_id for k in PAIR+CROSSING),
          "Missing reference entities or duplicate IDs")
    for area in (1601, 1602, 1603):
        check(any(p["area"] == area for p in rows), f"Missing floor {area}")
    for row in rows:
        classify(row)
    matched, total = match_chests(rows, read_json(ROOT / "Assets/KuroMap/states/state-8.json"))
    check(by_id[PAIR[0]]["group"] == "beacon" and by_id[PAIR[1]].get("matched"),
          "Reference beacon or chest no longer matches")
    check(all(by_id[k]["kind"] == "Cave_14" for k in CROSSING),
          "Reference crossing no longer matches")
    try:
        tiles = floor_tiles()
    except (OSError, KeyError, StopIteration, ValueError) as error:
        print(f"Floor plans unavailable: {error}")
        tiles = []
    for row in rows:
        for axis in "xyz":
            row[axis] = round(row[axis], 6)
    return dict(rows=rows, tiles=tiles, stats=stats, version=version,
                pair=PAIR, crossing=CROSSING, matched=matched, total=total)


def render(model):
    template = (TOOL / "viewer.html").read_text(encoding="utf-8")
    check(template.count("__POINT_CLOUD__") == 1, "Missing data placeholder")
    raw = json.dumps(model, separators=(",", ":"), ensure_ascii=False, allow_nan=False)
    return template.replace("__POINT_CLOUD__", raw.replace("<", "\\u003c"))


def main():
    default = Path(os.environ.get("ProgramFiles", "C:/Program Files"))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, default=default / "Wuthering Waves/Wuthering Waves Game")
    args = parser.parse_args()
    game = args.game.resolve(strict=True)
    check(not OUTPUT.resolve().is_relative_to(game), "Output cannot be inside the game")
    model = payload(*read_scene(game))
    html = render(model)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    target = OUTPUT / "index.html"
    check(not target.is_symlink(), "Refusing a linked output file")
    target.write_text(html, encoding="utf-8")
    print(f"{target} | {len(model['rows'])} points, {len(model['tiles'])} tiles, "
          f"{model['matched']}/{model['total']} chest matches, package statistics {model['stats']}")


if __name__ == "__main__":
    main()
