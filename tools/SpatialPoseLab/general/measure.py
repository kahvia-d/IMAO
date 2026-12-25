"""Only this scorer sees marked objects. All distances use source pixels."""

from pathlib import Path
import csv
import sys
import numpy as np

HERE = Path(__file__).resolve().parent
OUT = Path("out/pose-general-1225")
FIELD = Path("out/field-20261225")
sys.path.insert(0, str(HERE.parent / "field"))
from score import TARGETS

GOALS = {**TARGETS, "slope": (11778.3, -4367.7, 119.4)}
HILL = {
    255: (1856, 804),
    256.2: (1504, 950),
    257.4: (1370, 684),
    258.6: (1276, 588),
    259: (1276, 588),
    267: (994, 692),
    268: (862, 730),
    269: (996, 686),
    270: (874, 760),
    271: (1092, 632),
    284: (1380, 952),
    285: (1036, 596),
    288: (1476, 588),
    291: (1336, 1130),
    293: (1420, 1126),
    294: (1458, 1200),
}


def read(tag, k):
    if tag == "hud":
        path = FIELD / f"candidate-{k}.csv" if k != "M" else Path("out/field-102935/base.csv")
    else:
        path = OUT / f"{tag}-{k}.csv"
    a = np.genfromtxt(path, names=True, delimiter=",").view(np.recarray)
    if not len(a) or not np.all(np.diff(a.t) > 0):
        raise ValueError(path)
    return a


def references(k):
    # A was annotated separately and is never part of the development totals.
    if k == "A":
        with (HERE / "reserve.csv").open() as f:
            return [
                ("ground", int(r["sec"]) * 60, np.array([int(r["x"]), int(r["y"])]))
                for r in csv.DictReader(f)
            ]
    if k == "M":
        return [("slope", round(t * 60), np.array(pt)) for t, pt in HILL.items()]
    with (HERE.parent / "field/references.csv").open() as f:
        return [
            (r["group"], int(r["frame"]), np.array([float(r["x"]), float(r["y"])]))
            for r in csv.DictReader(f)
            if r["clip"] == k
        ]


def pixel(r, xyz, h):
    if r.follow == -999 or not r.x or r.age > 0.2 or not r.eligible or h < 0:
        return None
    x, y, z = np.array(xyz) - [r.x + r.sx, r.y + r.sy, r.z + r.sz + 0.6]
    az, p = np.radians([h + r.dh, r.follow])
    forward = x * np.sin(az) - y * np.cos(az)
    side = x * np.cos(az) + y * np.sin(az) + r.ooff
    depth = forward * np.cos(p) + z * np.sin(p)
    down = forward * np.sin(p) - z * np.cos(p)
    if depth <= 0 or not 3 <= np.linalg.norm([x, y, z]) <= 100000:
        return None
    pt = np.array([1280, 720]) + 1280 / np.tan(np.radians(r.ofov * 0.5)) * np.array([side, down]) / (
        depth + 6.3
    )
    if 72 <= pt[0] <= 2488 and 88 <= pt[1] <= 1413:
        return pt


def evaluate(tag, keys):
    results = []
    for k in keys:
        a = read(tag, k)
        compass = a[a.h >= 0]
        for group, t, xy in references(k):
            j = np.searchsorted(a.t, t, side="right") - 1
            if j < 0 or t - a.t[j] > 2:
                raise ValueError(f"missing {k} {t}")
            i = np.searchsorted(compass.t, t, side="right") - 1
            h = compass.h[i] if i >= 0 and t - compass.t[i] <= 6 else -1
            r = a[j]
            pt = pixel(r, GOALS[group], h)
            err = np.linalg.norm(pt - xy) if pt is not None else np.nan
            results.append(
                (tag, k, group, t, *xy, *(pt if pt is not None else [np.nan, np.nan]), r.follow, r.ofov, err)
            )
    return results


def report(tag, keys="QCBNM"):
    rows = evaluate(tag, keys)
    with (OUT / f"eval-{tag}.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow("tag clip group frame x y predX predY pitch fov error".split())
        w.writerows(rows)
    print(tag, end=" ")
    for g in ["flight", "ground", "field", "far", "slope", "all"]:
        e = np.array([r[-1] for r in rows if r[2] == g or g == "all"])
        if not len(e):
            continue
        v = e[np.isfinite(e)]
        stats = "/".join(f"{x:.0f}" for x in np.percentile(v, [50, 90])) if len(v) else "-"
        print(f"{g} {len(v)}/{len(e)} {stats} <100:{sum(v<100)}", end=" | ")
    print()
    return rows


if __name__ == "__main__":
    for tag in sys.argv[1:]:
        report(tag)
