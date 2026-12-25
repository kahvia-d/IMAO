"""Can a vertical camera translation supply a pitch measurement?

Diagnostics only. Does not promote a rejected camera pose to a visible point.
"""

from collections import deque
import argparse
import numpy as np
from run import OUT
from orbit import tracks
from belief import table

F = 640 / np.tan(np.deg2rad(37))
C = np.array([429.5, 299.5])


def angle(p, q, dz):
    # Rotation-free vertical translation. Eliminate individual depths:
    # dx * cos(pitch) + (y * dx - x * dy) / f * sin(pitch) = 0.
    x, y = ((p + q) * 0.5).T
    dx, dy = (q - p).T
    ok = (np.abs(x) > 90) & (dy * np.sign(dz) > 2.3) & (np.abs(dy) < 155)
    if sum(ok) < 12:
        return
    u = dx[ok]
    v = (x[ok] * dy[ok] - y[ok] * u) / F
    t = np.degrees(np.arctan2(u, v))
    t = (t + 90) % 180 - 90
    median = np.median(t)
    mad = np.median(np.abs(t - median))
    # Bounded contribution prevents a single near-field track from setting the angle.
    w = np.minimum(1.0, np.abs(v) / 4)
    theta = median
    for cut in (15.0, 9.0, 5.5):
        weight = w * np.maximum(0, 1 - ((t - theta) / cut) ** 2) ** 2
        if weight.sum() < 4:
            return
        theta = (weight @ t) / weight.sum()
    keep = np.abs(t - theta) < 7
    if not np.any(keep):
        return
    return np.r_[
        theta, median, mad, sum(keep), sum(ok), np.ptp(x[ok][keep]), np.median(np.abs(dy[ok])), weight.sum()
    ]


def examine(k, mask=False):
    prefix = "mask-" if mask else ""
    a = table(OUT / f"{prefix}bridge-visual-{k}.csv")
    frames = deque()
    rows = []
    for i, m in enumerate(tracks(OUT / f"{prefix}{k}.lk", a.t)):
        if i == 0 or a.t[i] - a.t[i - 1] > 6:
            frames.clear()
        if m is None:
            continue
        while frames and a.t[i] - a.t[frames[0][0]] > 60:
            frames.popleft()
        if a.h[i] < 0 or not a.x[i] or a.age[i] > 0.20 or a.speed[i] > 3:
            frames.clear()
            continue
        for j, z in frames:
            dz = a.z[i] - a.z[j]
            if (
                abs(dz) < 1
                or np.hypot(a.x[i] - a.x[j], a.y[i] - a.y[j]) > 0.5
                or abs((a.h[i] - a.h[j] + 180) % 360 - 180) > 0.25
            ):
                continue
            _, u, v = np.intersect1d(z["id"], m["id"], assume_unique=True, return_indices=True)
            if len(u) < 16:
                continue
            fit = angle(z["uv"][u] - C, m["uv"][v] - C, dz)
            if fit is not None:
                rows.append([a.t[i], a.t[j], dz, *fit])
        frames.append((i, m))
    np.savetxt(
        OUT / f"{prefix}rise-{k}.csv",
        np.asarray(rows).reshape(-1, 11),
        header="t,origin,dz,angle,median,mad,kept,n,width,flow,weight",
        fmt="%.6f",
        delimiter=",",
        comments="",
    )
    print(k, len(rows), len(set(r[0] for r in rows)), flush=True)


def simulate():
    rng = np.random.default_rng(8401)
    errors = []
    for pitch in [-55, -33, -17, -5, 0, 12]:
        for z in [-3.0, 3.0]:
            p = rng.uniform([-360, -230], [360, 60], (300, 2))
            depth = rng.uniform(35, 120, (len(p), 1))
            r = np.radians(pitch)
            q = (depth * p + np.array([0, F * z * np.cos(r)])) / (depth - z * np.sin(r))
            assert abs(angle(p, q, z)[0] - pitch) < 1e-6
            noisy = q + rng.normal(0, 0.4, q.shape)
            noisy[::8] += rng.normal(0, 10, noisy[::8].shape)
            errors.append(abs(angle(p, noisy, z)[0] - pitch))
    print("Vertical controls 12 cases, median/max pitch error", np.median(errors), max(errors))
    assert np.median(errors) < 0.5 and max(errors) < 2


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBM")
    p.add_argument("--mask", action="store_true")
    args = p.parse_args()
    simulate()
    for k in args.keys:
        examine(k, args.mask)
