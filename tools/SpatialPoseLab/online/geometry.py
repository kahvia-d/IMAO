"""Matched-input sensitivity study. Offline counterfactuals only, outside the live camera.

Freeze eligibility, optical flow, side-motion history, FOV and vertical readings
from the previous lab. Vary only the depth or arm in the turn measurement.
Supply geometry from the trailing video-only solver before each turn starts.
"""

from pathlib import Path
import shutil
import argparse
from camera import OUT, LIB, np, rays, drift, belief, per, CLIPS
from run import launch

MODES = ("fixed", "depth", "arm", "joint", "edge", "paired")
REFERENCE = "ray-shear"


def prior(x, i, reset):
    # Never look through a jump, a cut or the current 100 ms turn.
    t = x.t[i]
    lo = max(np.searchsorted(x.t, t - 90), np.flatnonzero(reset[: i + 1])[-1])
    r = x[lo : max(lo, i - 2)]
    good = (
        (r.samples >= 30)
        & (r.nearZ >= 8)
        & (r.medianZ > 0)
        & (r.farZ < 8 * r.nearZ)
        & (r.age <= 0.2)
    )
    z = r.medianZ[good & (r.t >= t - 36)]
    d = 100.0
    if len(z) >= 2 and np.median(abs(np.log(z / np.median(z)))) < 0.28:
        # A weak prior limits extrapolation from central tracks to the periphery.
        d = 1.0 / (0.25 / 100 + 0.75 / np.clip(np.median(z), 42, 300))
    k = good & (r.observability >= 2) & (r.arm > 3.3) & (r.arm < 9.3)
    arm = 6.3
    if k.sum() >= 3:
        w = r.arm[k]
        m = np.median(w)
        if np.median(abs(w - m)) < 0.8:
            arm = 0.25 * 6.3 + 0.75 * m
    return d, arm, len(z), int(k.sum())


def side(a, i, dh):
    m = max(0, i - 9)
    if not a.x[m] or a.t[i] - a.t[m] != 18 or np.any(belief.breaks(a[m : i + 1])[1:]):
        return 0.0
    dt = 0.30 + a.age[m] - a.age[i]
    if dt <= 0.14:
        return 0.0
    angle = np.deg2rad(a.h[i] - 0.5 * dh)
    return np.clip(
        ((a.x[i] - a.x[m]) * np.cos(angle) + (a.y[i] - a.y[m]) * np.sin(angle)) / dt, -14, 14
    )


def shear(a, i, reset, stored):
    right = drift.speed(a, i)
    if abs(right) < 4:
        return 0.0
    vals = []
    for j in drift.history(a, i):
        if np.any(reset[max(0, j - 9) : i + 1]):
            continue
        z = stored[a.t[j]]
        use = (z[:, 3] >= 90) & (z[:, 4] > 400) & (z[:, 5] > 200)
        if sum(use) < 2 or np.ptp(z[use, 7]) > 0.22:
            continue
        vals.append(np.median(z[use, 7]) * 30 / drift.speed(a, j))
    if len(vals) < 2:
        return 0.0
    b = np.median(vals)
    if abs(b * right / 30) < 0.065 or np.median(abs(vals - b)) * abs(right) / 30 > 0.08:
        return 0.0
    return b


def estimate(a, i, z, b, d, arm):
    dh = (a.h[i] - a.h[i - 3] + 180) % 360 - 180

    def solve(v, travel):
        y = v.copy()
        # sweep's fixed 6.3 arm affects only this roll coefficient.
        y[:, 7] *= (1 - arm / d) / (1 - 6.3 / d)
        return rays.sweep(y, dh, travel, d)

    raw = solve(z, side(a, i, dh))
    if raw is None or not b:
        return raw
    right = drift.speed(a, i)
    step = right / 60 - arm * np.deg2rad(z[:, 1]) * np.cos(np.deg2rad(raw))
    revised = z.copy()
    revised[:, 7] -= np.clip(b * step, -0.28, 0.28)
    v = solve(revised, right)
    return v if v is not None and abs(v - raw) < 10 else raw


def peripheral_depth(a, i, reset, stored):
    # Approximate an effective depth from the same image regions used
    # in sweep. Require close agreement between two disjoint intervals.
    if abs(drift.speed(a, i)) < 4:
        return 100.0
    slopes = []
    for j in drift.history(a, i):
        if np.any(reset[max(0, j - 9) : i + 1]):
            continue
        z = stored[a.t[j]]
        mask = (z[:, 3] >= 90) & (z[:, 4] > 400) & (z[:, 5] > 200)
        if sum(mask) < 2:
            continue
        u = z[mask, 6]
        if np.ptp(u) > 0.22:
            continue
        inv = -np.median(np.radians(u)) * 30 / drift.speed(a, j)
        if 1 / 350 < inv < 1 / 30:
            slopes.append(inv)
    if len(slopes) < 2:
        return 100.0
    inv = np.median(slopes)
    if np.ptp(slopes) > 0.45 * inv:
        return 100.0
    return 1 / (0.25 / 100 + 0.75 * inv)


def trials(k, run, only=None):
    a, _ = belief.collect(k)
    x = belief.table(OUT / f"live-restore-{k}.csv")
    bank = rays.read_turns(k)
    stored = drift.read_drift(k)
    base = OUT / f"{REFERENCE}-{k}"
    raw = np.loadtxt(base.with_suffix(".rays"))
    np.testing.assert_array_equal(a.t, x.t)
    np.testing.assert_array_equal(a.t, raw[:, 0])
    reset = belief.breaks(a)
    epochs = belief.breaks(x)
    variants = {m: raw.copy() for m in MODES}
    log = []
    for i in np.flatnonzero(raw[:, 1] != -999):
        z = bank[a.t[i]]
        b = shear(a, i, reset, stored)
        depth, arm, n, l = prior(x, i, epochs)
        edge = peripheral_depth(a, i, reset, stored)
        for mode, v in variants.items():
            d = depth if mode in ("depth", "joint") else 100.0
            if mode in ("edge", "paired"):
                d = edge
            length = arm if mode in ("arm", "joint", "paired") else 6.3
            val = estimate(a, i, z, b, d, length)
            if val is not None and abs(val) < 70:
                v[i, 1] = val
        if abs(variants["fixed"][i, 1] - raw[i, 1]) > 1.0e-5:
            raise ValueError((k, i, "control mismatch"))
        log.append([a.t[i], depth, arm, n, l, b, edge, *[v[i, 1] for v in variants.values()]])
    np.savetxt(
        LIB / f"geometry-{k}.csv",
        np.array(log).reshape(-1, 13),
        delimiter=",",
        header="t,depth,arm,n,l,shear,edgeDepth,fixed,depthOnly,armOnly,joint,edge,paired",
        comments="",
        fmt="%.9g",
    )
    for mode, v in variants.items():
        if mode == "fixed" or (only and mode not in only):
            continue
        affected = np.sum(abs(v[:, 1] - raw[:, 1]) > 1e-5)
        prefix = OUT / f"geometry-{mode}-{k}"
        print(k, mode, affected, flush=True)
        if run:
            if not affected:
                shutil.copyfile(base.with_suffix(".csv"), prefix.with_suffix(".csv"))
                continue
            shutil.copyfile(base.with_suffix(".state"), prefix.with_suffix(".state"))
            np.savetxt(prefix.with_suffix(".rays"), v, fmt="%d %.8f %.8f")
            launch(
                OUT / f"{k}.obs",
                prefix.with_suffix(".csv"),
                "bridge-parallax",
                OUT / f"{k}.lk",
                prefix.with_suffix(".diag"),
            )


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NMQCBA")
    p.add_argument("--replay", action="store_true")
    p.add_argument("--only", choices=MODES[1:], nargs="+")
    args = p.parse_args()
    if not set(args.keys) <= set(CLIPS):
        p.error("invalid keys")
    for k in args.keys:
        trials(k, args.replay, args.only)
