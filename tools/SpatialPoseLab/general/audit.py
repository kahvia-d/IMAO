"""Evaluate the independent sample and camera-only diagnostics."""

import json
import numpy as np
from measure import OUT, GOALS, evaluate, pixel, read

PICK = "pool-coast-stable-glide-burst"
OLDER = "bridge-visual"
MASK = "mask-"
CLIPS = "QCBNM"


def stats(e):
    x = np.asarray(e, float)
    v = x[np.isfinite(x)]
    return (
        [len(x), len(v), *[round(float(k), 2) for k in np.percentile(v, [50, 90])], int(np.sum(v < 100))]
        if len(v)
        else [len(x), 0, None, None, 0]
    )


def headings(k, tag=PICK):
    # The replay admits heading packets at 10 Hz. Read unused intermediate
    # headings from the 30 Hz recording strictly on the evaluation side.
    a = read(tag, k)
    raw = np.fromfile(OUT / f"{k}.obs", dtype=[("t", "<i4"), ("v", "<5f8")])
    np.testing.assert_array_equal(a.t, raw["t"])
    h = raw["v"][:, 4]
    data = np.loadtxt(OUT / f"{tag}-{k}.state")
    np.testing.assert_array_equal(data[:, 0], a.t)
    last = np.maximum.accumulate(np.where(a.h >= 0, np.arange(len(a)), 0))
    use = (a.h < 0) & (h >= 0) & (a.t - a.t[last] <= 4) & (a.h[last] >= 0)
    error = (h - a.h[last] + 180) % 360 - 180

    def compare(ok):
        sel = use & ok
        return [stats(abs(r[sel]))[:4] for r in (error, error - data[:, 4])]

    return {"all": compare(True), "turn": compare(abs(error) > 1), "still": compare(abs(error) < 0.1)}


def trace(tag):
    a = read(tag, "A")
    latest = np.maximum.accumulate(np.where(a.h >= 0, np.arange(len(a)), 0))
    xy = np.full((len(a), 2), np.nan)
    for i, r in enumerate(a):
        if r.t - a.t[latest[i]] > 6:
            continue
        pos = pixel(r, GOALS["ground"], a.h[latest[i]])
        if pos is not None:
            xy[i] = pos
    return a, xy


def overlay(tag, tr):
    a, xy = trace(tag)
    points = tr[a.t.astype(int)]
    np.testing.assert_array_equal(a.t, points.f)
    # The native badge is above the actual center. Only compare *changes*
    # in the horizontal coordinate on the continuous ground segment.
    use = (points.chest >= 0.86) & (a.t >= 49 * 60) & (a.t < 87 * 60)
    shift = np.diff(points.cx)
    ok = (np.diff(a.t) == 2) & use[1:] & use[:-1] & (abs(shift) < 200)
    diff = np.diff(xy[:, 0]) - shift
    diff[~ok] = np.nan
    return diff, ok, abs(shift) > 10


def badge():
    tr = np.genfromtxt("out/pan-root/track.csv", names=True, delimiter=",").view(np.recarray)
    tags = ["hud", OLDER, "pool-coast", PICK, "ease-pivot", "ease-compass", "ease-pivot-compass"]
    info = [overlay(tag, tr) for tag in tags]
    common = np.logical_and.reduce([np.isfinite(a[0]) for a in info])
    result = {}
    for tag, (diff, ok, motion) in zip(tags, info):
        result[tag] = {
            "eligible": stats(abs(diff[ok]))[:4],
            "paired": stats(abs(diff[common]))[:4],
            "move": stats(abs(diff[common & motion]))[:4],
            "small": stats(abs(diff[common & ~motion]))[:4],
        }
    # Vary time separation for displacement and require all alternatives
    # to output both endpoints. Measure horizontal registration for a range
    # of relative time shifts using the exact same moving samples per shift.
    tags = [OLDER, PICK, "ease-pivot", "ease-pivot-compass"]
    a = read(PICK, "A")
    points = tr[a.t.astype(int)]
    use = (points.chest >= 0.86) & (a.t >= 49 * 60) & (a.t < 87 * 60)
    pos = {tag: trace(tag)[1][:, 0] for tag in tags}
    visible = np.isfinite(np.sum(list(pos.values()), axis=0))
    for dt in [3, 6, 15]:
        sel = visible[dt:] & visible[:-dt] & use[dt:] & use[:-dt]
        for tag in tags:
            r = pos[tag] - points.cx
            result[tag][str(dt)] = stats(abs(r[dt:] - r[:-dt])[sel])[:4]
    center = np.arange(3, len(a) - 3)
    good = (
        use[center]
        & use[center - 1]
        & use[center + 1]
        & (abs(points.cx[center + 1] - points.cx[center - 1]) > 20)
    )
    for j in range(-3, 4):
        good &= visible[center + j]
    center = center[good]
    for tag in tags:
        result[tag]["lag"] = [stats(abs(pos[tag][center + j] - points.cx[center]))[2] for j in range(-3, 4)]
        result[tag]["movingN"] = len(center)
    return result


def batch(tag, keys):
    values = evaluate(tag, keys)
    return {
        g: stats([r[-1] for r in values if g == "all" or r[2] == g])
        for g in sorted(set(r[2] for r in values) | {"all"})
    }


def comparison(first, second, keys):
    a = evaluate(first, keys)
    b = evaluate(second, keys)
    assert len(a) == len(b) and all(x[1:6] == y[1:6] for x, y in zip(a, b))
    x, y = [np.array([r[-1] for r in rows]) for rows in (a, b)]
    shared = np.isfinite(x + y)
    return dict(
        both=[stats(z[shared]) for z in (x, y)],
        closer=int(sum(y + 0.1 < x)),
        worse=int(sum(x + 0.1 < y)),
        lost=int(sum(np.isfinite(x) & ~np.isfinite(y))),
        gained=int(sum(~np.isfinite(x) & np.isfinite(y))),
    )


def assess():
    result = {"new_labels": {}, "development": {}, "yaw": {}}
    for tag in (
        "hud",
        "fixed",
        OLDER,
        "bridge-guarded",
        "pool-coast",
        PICK,
        "mask-bridge-visual",
        MASK + PICK,
        "ease-pivot",
        "ease-compass",
        "ease-pivot-compass",
    ):
        result["new_labels"][tag] = batch(tag, "A")["all"]
        print("A", tag, result["new_labels"][tag])
        result["development"][tag] = batch(tag, CLIPS)
    result["paired"] = {k: comparison(OLDER, PICK, k) for k in (CLIPS, "A")}
    result["badge"] = badge()
    result["yaw"] = {k: headings(k) for k in "BCA"}
    print("paired", result["paired"])
    print("badge", result["badge"])
    print("withheld compass samples", result["yaw"])
    (OUT / "audit.json").write_text(json.dumps(result, indent=2, allow_nan=False))


if __name__ == "__main__":
    assess()
