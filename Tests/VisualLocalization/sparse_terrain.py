"""Generate and score the native sparse terrain replay. Images stay local."""
import argparse
import json
import math
from collections import Counter
from pathlib import Path


def fixtures(run_root, out, screen, evolved):
    tiles = (run_root / "MapTiles/8").resolve()
    snapshot = json.loads((run_root / ".maptest-state/ResourceUpdates/activation.json").read_text("utf-8-sig"))
    state = json.loads((run_root / "Assets/KuroMap/states/state-8.json").read_text("utf-8-sig"))
    def write(name, rows):
        if not rows:
            raise ValueError("Empty fixture " + name)
        data = dict(resourceSnapshot=snapshot["activePath"], sparseTiles=str(tiles), samples=rows)
        (out / (name + ".json")).write_text(json.dumps(data, indent=1), encoding="utf-8")
        print(name, len(rows))

    locations = []
    skipped = Counter()
    for group in state:
        if group["id"] not in ("CS_01", "CS_02"):
            continue
        for loc in group["location"]:
            if loc["floorId"] or loc["gravityType"] != 1:
                skipped["not_surface"] += 1
                continue
            locations.append((loc["id"], loc["x"]/100, loc["y"]/100, loc["countryId"]))
    samples = []
    for identifier, x, y, country in sorted(locations):
        seed = int(identifier) % 1000003
        for offset, (u, v) in enumerate([(x, y), (x+110*math.cos(seed), y+110*math.sin(seed))]):
            cols = {math.floor((u*1024/850+d)/1024)+1 for d in (-112,111)}
            rows = {-math.floor((v*1024/850+d)/1024) for d in (-112,111)}
            if not all((tiles/f"8_{i}_{j}.png").is_file() for i in cols for j in rows):
                skipped["tile_missing"] += 1
                continue
            for variant in (0, 1):
                samples.append(dict(id=f"{identifier}-{offset}-{variant}", x=u, y=v,
                                    country=country, seed=seed, variant=variant, offset=offset,
                                    split="holdout" if seed%4==0 else "dev"))
    print("excluded", skipped)
    write("terrain", samples)
    blind = [dict(row, blind=True) for row in samples
             if row["variant"] == 1 and row["seed"] % 13 == 0 and row["offset"] == 0]
    write("live", blind)
    write("blind", [dict(row, completePage=True) for row in blind])
    write("off-site", [dict(row, blind=True) for row in samples
                       if row["offset"] == 1 and row["variant"] == 1 and row["split"] == "holdout"])
    if screen:
        plain = dict(snapshot=str(screen.resolve()), x=-756, y=1274, scene=1, blind=True)
        cases = [dict(plain, id="beacon", completePage=True, requireBlind=True),
                 dict(plain, id="beacon-live-budget", requireBlind=True)]
        if evolved:
            cases.append(dict(id="construction", snapshot=str(evolved.resolve()), x=1452, y=757, scene=7))
        write("real", cases)


def report(path):
    rows = [json.loads(line) for line in path.read_text().splitlines()]
    if not rows or len({r["case"]["id"] for r in rows}) != len(rows):
        raise ValueError("Empty or duplicate results")
    for subset in ["all", "clean", "hud", "low", "holdout", "holdout-low"]:
        group = [r for r in rows if (subset=="all" or
                 (subset=="clean" and r["case"].get("variant")==0) or
                 (subset=="hud" and r["case"].get("variant")==1) or
                 ("holdout" in subset and r["case"].get("split")=="holdout" and
                  ("low" not in subset or r["points"]<40)) or
                 (subset=="low" and r["points"]<40))]
        if not group:
            continue
        print(subset, len(group), "no features", sum(not r["ready"] for r in group), end=" ")
        for key in ["probe","track","wrong","wrongTrack","other","blind"]:
            values = [r[key] for r in group if key in r]
            if values:
                ms = sorted(v["ms"] for v in values)
                good = sum(v["correct"] for v in values)
                print(f'{key}={good}/{sum(v["ok"] for v in values)-good}({ms[len(ms)//2]:.2f},{ms[int(.95*len(ms))]:.2f})', end=" ")
        print()
    unsafe = [(r["case"]["id"], key) for r in rows
              for key in ("probe", "track", "wrong", "wrongTrack", "other", "blind")
              if key in r and r[key]["ok"] and (key in ("wrong", "wrongTrack", "other") or not r[key]["correct"])]
    if unsafe:
        raise ValueError(f"Unexpected acceptances: {unsafe[:10]}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--run", type=Path, default=Path("out/map-test"))
    parser.add_argument("--out", type=Path)
    parser.add_argument("--screen", type=Path)
    parser.add_argument("--evolved", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    if args.report:
        report(args.report)
    elif args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        fixtures(args.run, args.out, args.screen, args.evolved)
    else:
        parser.error("Pass --out or --report")
