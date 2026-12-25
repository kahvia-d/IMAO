"""Score native replay in source pixels. Only this evaluator knows the targets."""

import csv
import sys
from pathlib import Path
import numpy as np

HERE = Path(__file__).resolve().parent
D = Path("out/field-20261225")
ORIGINAL = (11687.81375, -5083.0915625, 340.6255078125)
TARGETS = {
    "field": (11574.2, -4712.7, 173.0),
    "far": (11454.8, -4743.5, 139.9),
    "ground": ORIGINAL,
    "flight": ORIGINAL,
}


def project(r, target, use_adjustment=True):
    if r.follow == -999 or not r.x or r.age > 0.2 or r.h < 0:
        return None
    if "eligible" in r.dtype.names and not r.eligible:
        return None
    v = target - np.array([r.x, r.y, r.z + 0.6])
    az = r.h
    if use_adjustment:
        v -= [r.sx, r.sy, r.sz]
        az += r.dh
    h, p = np.radians([az, r.follow])
    forward = v[0] * np.sin(h) - v[1] * np.cos(h)
    right = v[0] * np.cos(h) + v[1] * np.sin(h)
    depth = forward * np.cos(p) + v[2] * np.sin(p)
    down = forward * np.sin(p) - v[2] * np.cos(p)
    if depth <= 0 or np.linalg.norm(v) < 3:
        return None
    angle = 74
    if r.boost >= 0:
        angle = 86 + 8 * r.boost
        right += 1.15 * (1 - r.boost)
    point = np.array([1280, 720]) + 1280 / np.tan(np.radians(0.5 * angle)) * np.array([right, down]) / (
        depth + 6.3
    )
    if 72 <= point[0] <= 2488 and 88 <= point[1] <= 1413:
        return point


def read(clip, tag):
    return np.genfromtxt(D / f"{tag}-{clip}.csv", names=True, delimiter=",").view(np.recarray)


def score(tag, detail=False):
    rows = []
    data = {clip: read(clip, tag) for clip in "NQCB"}
    # DrawDirection observes yaw on the current minimap independently of
    # the slower optimizer. Never pair an old position with a newer label.
    bearings = {}
    for k in data:
        stream = read(k, "candidate") if tag == "lag" else data[k]
        bearings[k] = stream[stream.h >= 0]
    with (HERE / "references.csv").open() as f:
        for label in csv.DictReader(f):
            clip = label["clip"]
            frame = int(label["frame"])
            group = label["group"]
            stream = data[clip]
            compass = bearings[clip]
            j = np.searchsorted(stream.t, frame, side="right") - 1
            h = np.searchsorted(compass.t, frame, side="right") - 1
            point = raw = None
            if j < 0 or frame - stream.t[j] > 2:
                raise ValueError(f"missing replay frame {clip} {frame}")
            r = stream[j].copy()
            if h >= 0 and frame - compass.t[h] <= 6:
                r.h = compass.h[h]
                point = project(r, TARGETS[group])
                raw = project(r, TARGETS[group], False)
            live = (
                None if not label["liveX"] else np.array([float(label["liveX"]), float(label["liveY"])])
            )
            xy = np.array([float(label["x"]), float(label["y"])])

            def dist(v):
                return np.nan if v is None else np.linalg.norm(v - xy)

            err = dist(point)
            rows.append(
                [
                    group,
                    clip,
                    frame,
                    dist(live),
                    dist(raw),
                    err,
                    *(point if point is not None else [np.nan] * 2),
                ]
            )
            if detail and (not np.isfinite(err) or err > 100):
                print(
                    clip,
                    round(frame / 60, 2),
                    round(err, 1),
                    int(r.follow),
                    int(r.h),
                    int(r.speed),
                    int(r.mismatch),
                )
    with (D / f"score-{tag}.csv").open("w", newline="") as f:
        wr = csv.writer(f)
        wr.writerow("group clip frame old raw error x y".split())
        wr.writerows(rows)
    for g in ["field", "far", "flight", "ground", "all"]:
        cases = [row for row in rows if g == "all" or row[0] == g]

        def stats(col):
            v = np.array([row[col] for row in cases])
            v = v[np.isfinite(v)]
            if not len(v):
                return "0"
            return f"{len(v)} at {np.median(v):.0f}/{np.percentile(v,90):.0f} max {np.max(v):.0f} under100 {(v<100).sum()}"

        print(g, len(cases), "recorded", stats(3), "replay", stats(5))
    print(
        "worker ms",
        np.round(np.percentile(np.concatenate([v.cost for v in data.values()]), [50, 95, 99]), 2),
    )


if __name__ == "__main__":
    for tag in sys.argv[1:]:
        score(tag, True)
