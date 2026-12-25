"""High time resolution checks on low-support pairs using the intervening frame.

Read video in time order and only decode selected pairs, including exactly one
intermediate image. Save image observations separately from the camera solver.
"""

from concurrent.futures import ThreadPoolExecutor
import sys
from pathlib import Path
import numpy as np
import cv2 as cv
from belief import OUT, table

F = 640 / np.tan(np.deg2rad(37))


# Work in the same half-resolution scenery crop, excluding the side arcs.
def usable(p):
    x = np.abs(p[:, 0] - 429.5)
    y = p[:, 1]
    return (
        (x < 414)
        & (y > 12)
        & (y < 372)
        & ~((y > 120) & (x < 115))
        & ~((y > 86) & (x > 155) & (x < 374))
        & ~((y < 48) & (x < 162))
        & ~((y < 117) & (y > 45) & (x > 180))
    )


Y, X = np.mgrid[14:374:18, 15:870:18]
GRID = np.column_stack((X.ravel(), Y.ravel())).astype("f")
GRID = GRID[usable(GRID)]


def gray(image):
    a = cv.cvtColor(image[120:888, 420:2200], cv.COLOR_BGR2GRAY)
    a = cv.resize(a, (890, 384), interpolation=cv.INTER_AREA)
    # Make local contrast less sensitive to haze and flashes.
    a[95:, 70:244] = 0
    a[95:, 610:790] = 0
    return cv.addWeighted(a, 2.5, cv.GaussianBlur(a, (0, 0), 4), -1.9, 64)


def match(a, b):
    # Seed independent tracks in each image. The intermediate observation
    # can reconnect a pair for which a full 33 ms step is too large.
    p = GRID
    opts = dict(winSize=(19, 19), maxLevel=3, criteria=(3, 18, 0.03), minEigThreshold=0.000004)
    q, s, e = cv.calcOpticalFlowPyrLK(a, b, p, None, **opts)
    keep = (s.ravel() > 0) & (e.ravel() < 20) & usable(q)
    p = p[keep]
    q = q[keep]
    if len(p) < 10:
        return None
    r, s, _ = cv.calcOpticalFlowPyrLK(b, a, q, None, **opts)
    keep = (s.ravel() > 0) & (np.linalg.norm(r - p, axis=1) < 1.2)
    return p[keep], q[keep]


def fit(a, b):
    fail = np.zeros(8)
    pair = match(a, b)
    if pair is None:
        return fail
    p, q = pair
    if len(p) < 12:
        return fail
    xy = ((p + q) * 0.5 - [429.5, 299.5]) / F
    x, y = xy.T
    z = np.stack((1 + x * x, x * y, -y, x, x * y, 1 + y * y, x, y), axis=-1).reshape(-1, 2, 4)
    obs = (q - p).astype("d")
    seeds = cv.estimateAffinePartial2D(
        p, q, method=cv.RANSAC, ransacReprojThreshold=2.8, maxIters=140, confidence=0.98, refineIters=3
    )
    if seeds[0] is None:
        return fail
    w = seeds[1].ravel().astype("d")
    for scale in (3.5, 2.2, 1.5, 1.15):
        support = w > 0.1
        if np.count_nonzero(support) < 10 or np.ptp(x[support]) * F < 115:
            return fail
        wt = w[:, None, None] * z
        m = wt.reshape(-1, 4).T
        d = np.linalg.solve(m @ z.reshape(-1, 4) + np.eye(4) * 1e-8, m @ obs.ravel())
        e2 = ((obs - z @ d) ** 2).sum(1)
        w = np.maximum(0, 1 - e2 / (scale + 0.028 * np.linalg.norm(d[:2])) ** 2)
    good = w > 0.1
    if good.sum() < 10:
        return fail
    width = np.ptp(x[good]) * F
    # Mean of the outer motion percentiles after perspective / roll removal.
    vertical = d[1] + (obs[:, 1] - (z @ d)[:, 1]) / (1 + y * y)
    lo, hi = np.percentile(vertical[good], [15, 85])
    return np.array([d[1], d[0], d[2], d[3], good.sum(), width, lo, hi])


def wanted(k):
    a = table(OUT / f"trace-{k}.diag")
    b = table(OUT / f"masked-{k}.diag")
    times = np.rint(a.time * 0.00006).astype(int)
    np.testing.assert_allclose(a.time, b.time, rtol=0, atol=1)

    # The union is only for caching. Gate again on each run's own
    # diagnostics before accepting any estimates.
    def weak(x):
        return ((x.n <= 54) | (np.abs(x.tilt) > 0.65)) & (x.speed <= 17)

    return times, (weak(a) | weak(b)) & (np.diff(times, prepend=-1) == 2)


def capture(k, sub=False):
    import stream

    times, need = wanted(k)
    if sub:
        need &= (times >= 221 * 60) & (times < 268 * 60)
    if k in "QCBA":
        v = stream.cap(k)
    else:
        path = stream.src if k == "N" else stream.src.with_name("Desktop 2026.12.25 - 10.29.35.01.mp4")
        v = cv.VideoCapture(str(path), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
    if not v.isOpened() or abs(v.get(5) - 60) > 0.04 or int(v.get(3)) != 2560 or int(v.get(4)) != 1440:
        raise ValueError(k)
    path = OUT / (("preview-" if sub else "") + k + ".burst")
    prev = None
    done = 0
    with path.with_suffix(".partial").open("w") as fp:
        for i in np.flatnonzero(need):
            t = int(times[i])
            start = t - 2
            if v.get(1) < start - 240:
                v.set(1, start)
            while v.get(1) < start:
                if not v.grab():
                    raise IOError((k, t))
            seq = []
            if prev is not None and prev[0] == start:
                seq.append(prev[1])
            while len(seq) < 3:
                ok, image = v.read()
                if not ok or int(v.get(1)) != start + len(seq) + 1:
                    raise IOError((k, t, v.get(1)))
                seq.append(gray(image))
            prev = t, seq[-1]
            left = fit(seq[0], seq[1])
            right = fit(seq[1], seq[2])
            direct = fit(seq[0], seq[2])
            print(t, *np.r_[left, right, direct].round(5), file=fp)
            done += 1
    v.release()
    path.with_suffix(".partial").replace(path)
    print("pairs", k, done, flush=True)


if __name__ == "__main__":
    cv.setNumThreads(1)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    if "--dev" in sys.argv:
        capture("N", True)
    else:
        with ThreadPoolExecutor(max_workers=3) as pool:
            list(pool.map(capture, sys.argv[1] if len(sys.argv) > 1 else "NQMCB"))
