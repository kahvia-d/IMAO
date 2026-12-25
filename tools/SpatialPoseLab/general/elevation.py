"""Vertical motion as an independent pitch observation under fixed heading.

Image pairs constrain the direction of translation and the change in pitch.
No prebuilt map, absolute landmarks, annotated points or gauge readings.
"""

import argparse
from pathlib import Path
import sys
import numpy as np
import cv2 as cv
from belief import collect, OUT
from peripheral import matches, enhance, source, f as F


def recover(p, q, dz):
    # Axes in the second camera are x right, y down, z forward.
    # th is the pitch of the second camera with respect to the
    # translation direction, d is its change since the first frame.
    # Eliminate each point's depth by the epipolar equation.
    x, y = (p / F).T
    u, v = (q / F).T
    # Initializing straight ahead can select the opposite angular solution.
    # Profile the one-dimensional constraint for trial angular steps.
    step = np.deg2rad(np.arange(-6.0, 6.01, 1.0))[:, None]
    ca, sa = np.cos(step), np.sin(step)
    left = x - u * (ca - y * sa)
    right = x * v - u * (sa + y * ca)
    votes = np.arctan2(-left * np.sign(right), np.abs(right))
    votes[abs(right) < 1e-5] = np.nan
    valid = np.sum(np.isfinite(votes), axis=1) > 5
    if not valid.any():
        return np.zeros(10)
    pitch0 = np.nanmedian(votes[valid], axis=1)
    trial = step[valid, 0]
    residual = (np.cos(pitch0)[:, None] * left[valid] + np.sin(pitch0)[:, None] * right[valid]) * F
    scale = np.maximum(0.4, np.abs(np.cos(pitch0)))
    cost = np.median(abs(residual), axis=1) / scale + 0.006 * abs(np.degrees(trial))
    cost[abs(pitch0) > 1.3] += 50
    best = np.argmin(cost)
    th, d = pitch0[best], trial[best]
    for s in [3, 2, 1.2, 0.8, 0.6, 0.5, 0.5, 0.5]:
        c, h = np.cos(th), np.sin(th)
        r = th - d
        a, b = np.cos(r), np.sin(r)
        e = (x - u) * c + x * v * h - u * (a - c + y * b)
        w = 1 / (s * s + (e * F) ** 2)
        jac = np.column_stack([x * (v * c - h) - u * (y * a - b), u * (y * a - b)])
        mat = jac.T * w
        normal = mat @ jac * F**2
        rhs = mat @ e * F**2
        normal[1, 1] += 1 / 0.06**2
        rhs[1] += d / 0.06**2
        cov = np.linalg.inv(normal + 1.0e-6 * np.eye(2))
        th, d = np.array([th, d]) - np.clip(cov @ rhs, [-0.34, -0.1], [0.34, 0.1])
    # Account for the camera center moving on a lever arm around the pivot.
    c, h = np.cos(th), np.sin(th)
    r = th - d
    a, b = np.cos(r), np.sin(r)
    e = (x - u) * c + x * v * h - u * (a - c + y * b)
    pitch = th + np.arcsin(np.clip(6.3 * (c - a) / dz, -1, 1))
    amt = (v * (np.cos(d) - y * np.sin(d)) - y * np.cos(d) - np.sin(d)) * F
    good = (np.abs(e * F) < 1) & (amt * np.sign(dz) > 1.2)
    sf = np.rad2deg(np.sqrt(np.diag(cov)))
    return np.r_[
        np.rad2deg([pitch, d]),
        sf,
        sum(good),
        len(x),
        np.ptp(x[good]) * F if sum(good) else 0,
        np.median(abs(e * F)),
        np.percentile(amt * np.sign(dz), [25, 75]),
    ]


def pairs(a):
    hist = []
    for i in np.flatnonzero(a.h >= 0):
        if hist and (
            a.t[i] - a.t[hist[-1]] != 6
            or a.x[i] != a.x[hist[0]]
            or a.y[i] != a.y[hist[0]]
            or abs((a.h[i] - a.h[hist[0]] + 180) % 360 - 180) > 0.32
        ):
            hist.clear()
        if a.x[i] == 0 or a.age[i] > 0.200001:
            hist.clear()
            continue
        if a.speed[i] < 3:
            for j in hist[-6:]:
                dz = a.z[i] - a.z[j]
                if abs(dz) < 1 or abs(dz) > 22 * (a.t[i] - a.t[j]) / 60 + 2:
                    continue
                if np.min(np.diff(a.z[[*hist[hist.index(j) :], i]]) * np.sign(dz)) < 0:
                    continue
                yield int(a.t[i]), int(a.t[j]), dz
        hist = (hist + [i])[-6:]


def center_flow(k, mask=False):
    pref = "mask-" if mask else ""
    from orbit import tracks
    from collections import deque

    a, _ = collect(k, mask)
    allowed = {(t, j) for t, j, _ in pairs(a)}
    hist = deque()
    C = np.array([429.5, 299.5])
    for i, m in enumerate(tracks(OUT / f"{pref}{k}.lk", a.t)):
        if i == 0 or a.t[i] - a.t[i - 1] > 6:
            hist.clear()
        if m is None:
            continue
        while hist and a.t[i] - a.t[hist[0][0]] > 36:
            hist.popleft()
        if a.h[i] < 0 or not a.x[i] or a.age[i] > 0.2 or a.speed[i] > 3:
            hist.clear()
            continue
        for j, z in hist:
            dz = a.z[i] - a.z[j]
            if (a.t[i], a.t[j]) not in allowed:
                continue
            _, u, v = np.intersect1d(z["id"], m["id"], assume_unique=True, return_indices=True)
            p = (z["uv"][u] - C) * 0.75
            q = (m["uv"][v] - C) * 0.75
            take = (np.abs(p[:, 0]) > 72) & (np.linalg.norm(q - p, axis=1) > 1.7)
            if sum(take) >= 20:
                yield np.r_[a.t[i], a.t[j], dz, recover(p[take], q[take], dz)]
        hist.append((i, m))


def centers(k):
    for mask in [False, True]:
        prefix = "mask-" if mask else ""
        samples = np.asarray(list(center_flow(k, mask))).reshape(-1, 13)
        np.savetxt(OUT / (prefix + k + ".inner"), samples, fmt="%.7g")


def prepare(k, dev=False):
    from functools import lru_cache

    a, _ = collect(k)
    targets = list(pairs(a))
    path = OUT / (k + ".lift")
    v = source(k)
    if not v.isOpened() or abs(v.get(5) - 60) > 0.04 or v.get(3) != 2560 or v.get(4) != 1440:
        raise IOError(k)

    @lru_cache(10)
    def image(t):
        cache = OUT / "wide" / f"{t}.png"
        if dev and k == "N" and cache.exists():
            gray = cv.imread(str(cache), 0)
        else:
            if v.get(1) > t or v.get(1) < t - 180:
                v.set(1, t)
            while v.get(1) < t:
                if not v.grab():
                    raise IOError((k, t))
            ok, img = v.read()
            if not ok or int(v.get(1)) != t + 1:
                raise IOError((k, t))
            gray = cv.resize(
                cv.cvtColor(img, cv.COLOR_BGR2GRAY), (960, 540), interpolation=cv.INTER_AREA
            )
        return enhance(gray)

    keyframes = sorted(set(u for t, j, _ in targets for u in (t, j)))
    from collections import defaultdict

    groups = defaultdict(list)
    for t, j, dz in targets:
        groups[t].append((j, dz))
    data = []
    for t in keyframes:
        qframe = image(t)
        for j, dz in groups[t]:
            p, q = matches(image(j), qframe)
            use = (abs(p[:, 0]) > 85) & (np.linalg.norm(q - p, axis=1) > 0.8)
            fit = recover(p[use], q[use], dz) if sum(use) >= 20 else np.zeros(10)
            data.append(np.r_[t, j, dz, fit])
    v.release()
    np.savetxt(path, np.array(data).reshape(-1, 13), fmt="%.7g")
    print(k, len(data), len(keyframes), flush=True)


if __name__ == "__main__":
    cv.setNumThreads(1)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBMA")
    p.add_argument("--dev", action="store_true")
    args = p.parse_args()
    for k in args.keys:
        centers(k)
        prepare(k, args.dev)
