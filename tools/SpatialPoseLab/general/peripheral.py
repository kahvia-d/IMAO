"""Independent peripheral motion over one compass interval, for replay only.

Use the original game pixels. Mask before detection, without consulting
the instrument or anchor. No keypoint map or future images required.
"""

import sys
from pathlib import Path
import argparse
import time
from concurrent.futures import ThreadPoolExecutor
from belief import OUT, collect
import cv2 as cv
import numpy as np

f = 480 / np.tan(np.deg2rad(37))
center = np.array([479.5, 269.5])


def clear(uv):
    x, y = (uv / 0.75).T
    return (
        ((x > 20) & (x < 940) & (y > 427) & (y < 637) & ((x < 446) | (x > 808)))
        | ((y > 110) & (y < 185) & (x > 224) & (x < 1090) & ((x < 574) | (x > 704)))
        | ((x > 442) & (x < 535) & (y > 163) & (y < 331))
        | ((x > 764) & (x < 837) & (y > 163) & (y < 340))
        | ((x > 32) & (x < 150) & (y > 183) & (y < 264))
    )


y, x = np.mgrid[10:540:13, 10:960:13]
p0 = np.stack([x.ravel(), y.ravel()], 1).astype("f")
p0 = p0[clear(p0)]


def enhance(gray):
    # Suppress the side panels before calculating the low-frequency image.
    a = gray.copy()
    a[116:333, 210:341] = 0
    a[116:333, 615:750] = 0
    l = cv.GaussianBlur(a, (0, 0), 1.2)
    return cv.addWeighted(l, 4.5, cv.GaussianBlur(l, (0, 0), 10), -3.7, 64)


def matches(im, jm, points=p0):
    opt = dict(winSize=(23, 23), maxLevel=3, criteria=(3, 24, 0.02), minEigThreshold=2e-6)
    p = points
    q, s, e = cv.calcOpticalFlowPyrLK(im, jm, p, None, **opt)
    keep = (s.ravel() > 0) & (e.ravel() < 24) & clear(q)
    p = p[keep]
    q = q[keep]
    if len(q) < 3:
        return np.zeros((0, 2)), np.zeros((0, 2))
    r, s, e = cv.calcOpticalFlowPyrLK(jm, im, q, None, **opt)
    keep = (s.ravel() > 0) & (np.linalg.norm(r - p, axis=1) < 1.35)
    return p[keep] - center, q[keep] - center


def solve(p, q):
    if len(p) < 9:
        return np.zeros(10)
    x, y = ((p + q) * 0.5 / f).T
    z = np.stack([1 + x * x, x * y, -y, x, x * y, 1 + y * y, x, y], 1).reshape(-1, 2, 4)
    obs = q - p
    rng = np.random.default_rng(2)
    u, v = rng.integers(len(p), size=(2, 160))
    j = np.abs(x[u] - x[v]) + 0.7 * np.abs(y[u] - y[v]) > 0.29
    sel = np.stack([u[j], v[j]], 1)
    if not len(sel):
        return np.zeros(10)
    mat = z[sel].reshape(-1, 4, 4)
    rhs = obs[sel].reshape(-1, 4, 1)
    par = np.linalg.solve(mat + np.eye(4) * 1e-9, rhs).reshape(-1, 4)
    e2 = ((z @ par.T - obs[:, :, None]) ** 2).sum(1)
    i = np.maximum(0, 1 - e2 / 2.2**2).sum(0).argmax()
    d = par[i]
    for thresh in (2.5, 1.6, 1.05, 0.90):
        w = np.maximum(0, 1 - ((z @ d - obs) ** 2).sum(1) / thresh**2)
        m = (z * w[:, None, None]).reshape(-1, 4).T
        d = np.linalg.solve(m @ z.reshape(-1, 4) + np.eye(4) * 1e-6, m @ obs.ravel())
    good = w > 0.1
    if good.sum() < 8:
        return np.zeros(10)
    u, dp, r, div = np.rad2deg(d / f)
    yaw = np.hypot(u, r) * np.sign(-u)
    ang = np.rad2deg(np.arctan2(r * np.sign(-u), abs(u))) + 0.5 * dp
    return np.array(
        [dp, yaw, ang, good.sum(), np.ptp(x[good]) * f, np.ptp(y[good]) * f, u, r, div, len(p)]
    )


def triggers(a):
    j = np.flatnonzero(a.h >= 0)
    take = (np.diff(a.t[j]) == 6) & (np.abs((np.diff(a.h[j]) + 180) % 360 - 180) >= 3.5)
    return a.t[j[1:][take]].astype(int)


def needed(a):
    # Only use signals from the baseline, available by the current tick.
    # Recheck when pitch is unknown, large, or the central flow lost yaw.
    result = []
    for i in np.searchsorted(a.t, triggers(a)):
        if i < 3 or a.t[i] - a.t[i - 3] != 6 or a.speed[i] >= 16:
            continue
        s = a[i - 3 : i + 1]
        turn = abs((s.h[-1] - s.h[0] + 180) % 360 - 180)
        suspect = abs(turn - abs(s.rot[1:].sum())) > max(1.8, turn * 0.42)
        if suspect or np.any(abs(s.follow) >= 26) or np.any((abs(s.rot) >= 0.65) & (abs(s.angle) > 26)):
            result.append(int(a.t[i]))
    return result


def source(k):
    import stream

    if k in "QCBA":
        return stream.cap(k)
    path = stream.src if k == "N" else stream.src.with_name("Desktop 2026.12.25 - 10.29.35.01.mp4")
    return cv.VideoCapture(str(path), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])


def extract(k):
    v = source(k)
    if not v.isOpened() or abs(v.get(5) - 60) > 0.04 or v.get(3) != 2560 or v.get(4) != 1440:
        raise IOError(k)
    a, _ = collect(k)
    times = triggers(a)
    path = OUT / (k + ".peripheral")
    work = path.with_suffix(".peripheral-part")
    start = time.perf_counter()
    prev = None
    with work.open("w") as fp:
        for j, t in enumerate(times):
            if v.get(1) < t - 6 - 190:
                v.set(1, t - 6)
            while v.get(1) < t - 6:
                if not v.grab():
                    raise IOError((k, t))
            for tick in range(t - 6, t + 1):
                if prev is not None and prev[0] == tick:
                    continue
                ok, image = v.read()
                if not ok or int(v.get(1)) != tick + 1:
                    raise IOError((k, t, tick, v.get(1)))
                wall = time.perf_counter()
                gray = cv.resize(
                    cv.cvtColor(image, cv.COLOR_BGR2GRAY), (960, 540), interpolation=cv.INTER_AREA
                )
                im = enhance(gray)
                if tick > t - 6:
                    vals = solve(*matches(prev[1], im))
                    print(tick, *vals.round(6), round(1000 * (time.perf_counter() - wall), 3), file=fp)
                prev = tick, im
            if (j + 1) % 60 == 0:
                fp.flush()
                print(k, j + 1, len(times), round(time.perf_counter() - start, 1), flush=True)
    v.release()
    work.replace(path)
    print("done", k, len(times), round(time.perf_counter() - start, 1), flush=True)


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBMA")
    p.add_argument("--workers", type=int, default=3)
    args = p.parse_args()
    if not set(args.keys) <= set("NQCBMA") or len(set(args.keys)) != len(args.keys):
        p.error("unexpected clip")
    cv.setNumThreads(1)
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        list(pool.map(extract, args.keys))
