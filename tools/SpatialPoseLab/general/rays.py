"""Compare the two independent optical observers in the native offline replay.

The command does not load any target locations or image annotations.
"""

from concurrent.futures import ThreadPoolExecutor
import argparse
import shutil
from collections import deque
import numpy as np
from belief import OUT, collect, breaks
from settle import SOURCE
from run import launch, CLIPS
from peripheral import triggers


def read_lift(k, extension=".lift"):
    src = OUT / (k + extension)
    if not src.stat().st_size:
        return np.empty((0, 13))
    return np.loadtxt(src, ndmin=2)


def usable_lift(row, inner):
    t, start, z, p, delta, err, sd, n, total, w, m, lo, hi = row
    if not (
        abs(z) >= 1
        and 12 <= t - start <= 36
        and abs(p) < 55
        and abs(delta) < 6
        and sd < 0.75
        and hi < 115
        and lo > 1.5
    ):
        return False
    if inner:
        return err < 3 and n >= 45 and n >= total * 0.63 and w >= 375 and m < 0.62
    return err < 2 and n >= 55 and n >= total * 0.50 and w >= 450 and m < 0.72


def vertical(a, data, central, relative=False):
    # Compare separate image regions and several start times. The history
    # is restarted at a lateral step, a heading change or loss of coordinates.
    out = np.full(len(a), -999.0)
    detections = {}
    for rows, inner in [(data, False), (central, True)]:
        for row in rows:
            if usable_lift(row, inner):
                detections.setdefault(int(row[0]), []).append(row)
    result = 0.0
    t0 = -100
    hold = -100
    hist = deque()
    axis = None
    record = {}
    h = last = -1
    reset = breaks(a)
    for i, t in enumerate(a.t):
        if a.h[i] >= 0:
            h = a.h[i]
        xyz = (a.x[i], a.y[i])
        if (
            reset[i]
            or a.speed[i] >= 3
            or not a.x[i]
            or a.age[i] > 0.200001
            or axis is None
            or axis != xyz
            or abs((h - last + 180) % 360 - 180) > 0.35
        ):
            hist.clear()
            record.clear()
            axis = xyz
            last = h
            t0 = t
            hold = -100
        if a.speed[i] >= 3 or not a.x[i] or a.age[i] > 0.200001:
            continue
        while hist and t - hist[0][0] > 24:
            hist.popleft()
        pool = [r for r in detections.get(t, []) if r[1] >= t0]
        if pool and max(abs(r[2]) for r in pool) >= 2:
            sign = np.sign(pool[0][2])
            if hist and sign != hist[-1][2]:
                hist.clear()
                record.clear()
                hold = -100
            ps = np.array([r[3] for r in pool])
            origins = {r[1] for r in pool}
            cand = np.median(ps)
            if len(origins) > 1 or len(hist):
                # One vote per end time. Nearly coincident starting images
                # often support the same keypoints.
                prior = [x for ts, x, old_sign in hist if abs(x - cand) < 5]
                if prior and np.median(abs(ps - cand)) < 4:
                    guess = np.median(prior + [cand, cand])
                    # The same ray pair also measures a change in pitch.
                    # Where possible, transport each old observation to
                    # this instant before blending in absolute orientation.
                    step = [record[r[1]] + r[4] for r in pool if r[1] in record]
                    if t - hold > 14:
                        result, hold = guess, t
                    elif relative and step:
                        predicted = np.median(step)
                        result = predicted + np.clip(0.24 * (guess - predicted), -1, 1)
                        hold = t
                    elif abs(guess - result) < (5 if relative else 6):
                        gain, limit = (0.50, 1.35) if relative else (0.68, 2.0)
                        result += np.clip(gain * (guess - result), -limit, limit)
                        hold = t
                elif relative and t - hold <= 14:
                    step = [record[r[1]] + r[4] for r in pool if r[1] in record]
                    if len(step) >= 2 and np.ptp(step) < 3:
                        result, hold = np.median(step), t
            hist.append((t, cand, sign))
        if t - hold <= 14 and a.inliers[i] >= 16 and abs(a.tilt[i]) <= 1.2:
            out[i] = result
            if a.h[i] >= 0:
                record[t] = result
            record = {u: p for u, p in record.items() if t - u <= 36}
    return out


def read_turns(k):
    raw = np.loadtxt(OUT / (k + ".peripheral"), ndmin=2)
    assert len(raw) % 6 == 0 and raw.shape[1] == 12
    pack = raw.reshape(-1, 6, 12)
    np.testing.assert_array_equal(pack[:, :, 0], pack[:, -1:, 0] + np.arange(-5, 1))
    return {q[-1, 0]: q[:, 1:-1] for q in pack}


def sweep(z, turn, right, depth, stride=1):
    dp, yaw, angle, count, width, height, u, roll, dilation, n = z.T
    sign = np.sign(turn)
    ok = (
        (yaw * sign > 0.45)
        & (width > 420)
        & (height > 210)
        & (count >= max(14, 35 / stride))
        & (count >= 0.14 * n)
        & (abs(dilation) < 0.52)
    )
    if np.count_nonzero(ok) < 3 or np.sum(abs(yaw[ok])) < 2.8:
        return
    if not 0.45 < np.sum(yaw[ok]) / turn < 1.65:
        return
    # In a third-person orbit, the image-plane yaw term includes
    # the displacement of the camera centre. Remove lateral motion
    # and account for attenuation by the camera arm.
    lateral = np.rad2deg(right / depth / 60)
    adj = np.rad2deg(np.arctan2(sign * roll * (1 - 6.3 / depth), -sign * (u + lateral)))
    tail = np.cumsum(dp[::-1])[::-1] - 0.5 * dp
    axis = (adj + 1.06 * tail)[ok]
    med = np.median(axis)
    if np.ptp(axis) > 14 or np.median(abs(axis - med)) > 2 or abs(med) >= 69:
        return
    return med


def turns(a, bank, mode, stride=1):
    result = np.full(len(a), -999.0)
    keys = np.flatnonzero(a.h >= 0)
    resets = breaks(a)
    for j, i in zip(keys, keys[1:]):
        t = a.t[i]
        if t not in bank or t - a.t[j] != 6 or np.any(resets[j : i + 1]) or a.speed[i] >= 16:
            continue
        delta = (a.h[i] - a.h[j] + 180) % 360 - 180
        v = 0.0
        m = max(0, i - 9)
        if a.x[m] and a.t[i] - a.t[m] == 18 and not np.any(resets[m + 1 : i + 1]):
            dh = np.deg2rad(a.h[i] - 0.5 * delta)
            dt = 0.30 + a.age[m] - a.age[i]
            if dt > 0.14:
                v = ((a.x[i] - a.x[m]) * np.cos(dh) + (a.y[i] - a.y[m]) * np.sin(dh)) / dt
        v = np.clip(v, -14, 14)
        if mode == "center":
            val = sweep(bank[t], delta, 0, 1.0e8, stride)
        else:
            val = sweep(bank[t], delta, v, 100, stride)
        if val is not None and (mode == "all" or abs(val) > 38):
            result[i] = val
    return result


MODES = [
    "control",
    "center",
    "turn",
    "lift",
    "both",
    "consensus",
    "all",
    "outer",
    "inner",
    "chain",
    "parallax",
    "shear",
    "lateral",
]


def signal(a, bank, wide, central, mode):
    turn = np.full(len(a), -999.0)
    lift = turn.copy()
    if mode in ["center", "turn", "both", "consensus", "all", "chain", "parallax"]:
        turn = turns(a, bank, mode)
    if mode in ["both", "consensus", "lift", "outer", "inner", "all", "chain", "parallax"]:
        lift = vertical(
            a,
            wide if mode != "inner" else [],
            central if mode != "outer" else [],
            mode in ["chain", "parallax"],
        )
        lift[turn != -999] = -999.0
    return np.column_stack([a.t, turn, lift])


def adjusted(a, bank, wide, central, drift, lever=True):
    from drift import correct
    from peripheral import needed

    keep = needed(a)
    subset = {t: bank[t] for t in keep}
    v = signal(a, subset, wide, central, "parallax")
    v[:, 1] = correct(a, v[:, 1], subset, drift, lever)
    return v


def run(k, mask, modes):
    pref = "mask-" if mask else ""
    a, _ = collect(k, mask)
    bank = read_turns(k)
    assert set(bank) == set(triggers(a))
    wide = read_lift(k)
    central = read_lift(pref + k, ".inner")
    for mode in modes:
        stream = signal(a, bank, wide, central, mode)
        op = {"consensus": "consensus", "chain": "consensus", "parallax": "parallax"}.get(mode, "rays")
        path = OUT / f"{pref}ray-{mode}-{k}"
        if mode in ("shear", "lateral"):
            from drift import read_drift

            stream = adjusted(a, bank, wide, central, read_drift(k), mode == "shear")
            op = "parallax"
        np.savetxt(path.with_suffix(".rays"), stream, fmt="%d %.8f %.8f")
        shutil.copyfile(OUT / f"{pref}{SOURCE}-{k}.state", path.with_suffix(".state"))
        launch(
            OUT / f"{k}.obs",
            path.with_suffix(".csv"),
            "bridge-" + op,
            OUT / f"{pref}{k}.lk",
            path.with_suffix(".diag"),
        )
        print(pref + k, mode, np.sum(stream[:, 1] != -999), np.sum(stream[:, 2] != -999), flush=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBMA")
    p.add_argument("--mask", action="store_true")
    p.add_argument("--workers", type=int, default=3)
    p.add_argument("modes", nargs="+", choices=MODES)
    opt = p.parse_args()
    if not set(opt.keys) <= set(CLIPS) or len(set(opt.keys)) != len(opt.keys):
        p.error("bad keys")
    with ThreadPoolExecutor(max_workers=opt.workers) as pool:
        list(pool.map(lambda k: run(k, opt.mask, opt.modes), opt.keys))
