"""Camera-only observation stream for the mapless replay lab.

The first pass measures visual votes at fixed intervals. Pass two uses
only votes emitted up to the current frame. No reference or UI data.
"""

import argparse
from collections import deque
from concurrent.futures import ThreadPoolExecutor
import math
import numpy as np
from run import OUT, launch, CLIPS


def table(path):
    return np.genfromtxt(path, names=True, delimiter=",").view(np.recarray)


def collect(k, mask=False):
    prefix = "mask-" if mask else ""
    stem = OUT / f"{prefix}bridge-visual-{k}"
    return table(stem.with_suffix(".csv")), table(stem.with_suffix(".diag"))


def fused(t, v):
    # Fit a continuous mixture on the horizontal field of view. A burst
    # of overlapping windows should not have arbitrarily high weight.
    if not v:
        return 74.0, 0.0
    x = np.array(v)
    q = np.exp(-(t - x[:, 0]) / 1.6) * x[:, 2]
    dist = (x[:, None, 1] - x[None, :, 1]) / 5
    mode = np.argmax(np.exp(-0.5 * dist**2) @ q)
    w = np.exp(-0.5 * dist[mode] ** 2) * q
    support = w.sum()
    return (w @ x[:, 1]) / support, support


def extra_motion(a, d, bank, i, scale, variant):
    # Both shorter steps and the long step must have track support.
    # The extra signal can only replace a lost increment. It cannot
    # supply an absolute pitch or bypass the stale-position guards.
    out = -999.0
    if d.speed[i] > 17 or (d.n[i] > 54 and abs(d.tilt[i]) <= 0.65):
        return out
    x = bank.get(int(a.t[i]))
    if x is None:
        return out
    left, right, long = x
    h = left + right
    step = h[0] * scale
    z = long[0] * scale
    base = a.tilt[i]
    ok = min(left[4], right[4]) >= 16 and min(left[5], right[5]) >= 240
    if ok and abs(step) > 0.54 and abs(step) > abs(base) + 0.24 and step * base > -0.25:
        close = long[4] >= 16 and long[5] >= 225 and abs(step - z) < 0.21
        running = abs(a.tilt[i - 1]) > 0.55 and a.tilt[i - 1] * step > 0 and abs(step - base) < 1.35
        if (close or running) and max(abs(step), abs(z)) < 9:
            out = step
    if "lever" in variant:
        val = base if out == -999 else out
        # Orbit motion attenuates angular flow by approximately 1 - arm/depth.
        # Treat the signal as an experiment with an explicit assumed ratio.
        if abs(val) > 1.15 and abs(a.tilt[i - 1]) > 0.42 and a.tilt[i - 1] * val > 0 and d.n[i] <= 54:
            out = 1.06 * val
    return out


def read_bank(k):
    data = np.loadtxt(OUT / (k + ".burst"), ndmin=2)
    return {int(r[0]): r[1:].reshape(3, 8) for r in data}


def breaks(a):
    # Mirror the jump criterion of Fixes::add with the actual measurement
    # times. The camera time of a held coordinate is not a new measurement.
    reset = np.diff(a.t, prepend=-1000) > 13.5
    valid = np.flatnonzero((a.x != 0) & (a.age <= 0.400001))
    xyz = np.column_stack((a.x[valid], a.y[valid], a.z[valid]))
    dt = np.diff(a.t[valid] / 60.0 - a.age[valid])
    reset[valid[1:]] |= (dt > 0) & (np.linalg.norm(np.diff(xyz, axis=0), axis=1) > 10 + 60 * dt)
    return reset


def infer(a, d, variant, bank=None):
    votes = deque()
    course = "course" in variant
    use_yaw = "yaw" in variant
    reset = breaks(a)
    live, passed = False, -10
    state = []
    history = []
    for i, tick in enumerate(a.t):
        t = tick / 60
        if reset[i]:
            votes.clear()
            prev = None
            gate = 0
            lastH = -10
            lastMove = -10
            live = False
            passed = -10
            yaw = 0.0
            filtered = 74.0
            lens = 74.0
            decision = 74.0
            strength = 0
            wide = 0
        speed = d.speed[i]
        if speed > 12:
            lastMove = t
        if t - lastMove > 0.27:
            votes.clear()
            live = False
        while votes and t - votes[0][0] > 4.2:
            votes.popleft()
        fit = (d.best[i], d.gain[i], d.span[i], d.curve[i])
        changed = fit != prev
        if changed:
            prev = fit
            f, g, z, c = fit
            if speed > 12 and 62 < f < 100 and z >= 5 and c > 4:
                w = min(1, c / 25) * min(1, z / 7)
                if f > 80 and g <= 0:
                    w *= 0.25
                votes.append((t, f, w))
        if i == 0 or t - gate > 0.09 or changed:
            decision, strength = fused(t, votes)
            gate = t
            if strength >= 1.16:
                live = decision > 79
                if live:
                    wide = decision
                    passed = t
            if t - passed > 2.5:
                live = False
        if live:
            lens = wide
        else:
            lens = d.chosen[i]
        # A wide observation can act as a motion cue. The visual
        # method does not map a speed threshold to an FOV.
        moving = live and (t - lastMove < 0.27)
        forward = -1.0
        if moving and course:
            forward = np.clip((lens - 86) / 8, 0.0, 1.0)
        if a.h[i] >= 0:
            lastH = t
            yaw = 0.0
        elif a.inliers[i] >= 12 and a.spread[i] >= 260 and t - lastH <= 0.1:
            yaw += a.rot[i]
        else:
            lastH = -10
            yaw = 0.0
        if "stable" in variant:
            if speed > 0.3 and speed < 8 and live:
                live = False
                votes.clear()
                lens = d.chosen[i]
            filtered += np.clip(lens - filtered, -2.5, 2.5)
            lens = filtered
        if variant == "control":
            lens = 74.0
        add = yaw if use_yaw and abs(yaw) < 13 else 0
        increment = -999.0
        if bank is not None and not reset[i]:
            scale = math.degrees(math.tan(math.radians(0.5 * lens)) / 640.0)
            increment = extra_motion(a, d, bank, i, scale, variant)
        if "glide" in variant:
            # Displacements below the dead band also arise from strafing
            # and jitter while the camera is at rest. Never use an image
            # step to replace a fresh heading.
            if abs(yaw) >= 0.36 and abs(yaw) <= 22 and t - lastH <= 0.075:
                add = yaw
        state.append((tick, lens, forward, increment, add))
        history.append((tick, decision, strength, int(live), t - passed, add))
    return np.array(state), np.array(history)


def run(k, variants, mask):
    a, d = collect(k, mask)
    assert len(a) == len(d) == CLIPS[k]
    np.testing.assert_allclose(a.t, d.time * 0.000060, atol=0.001, rtol=0)
    prefix = "mask-" if mask else ""
    for variant in variants:
        bank = read_bank(k) if "burst" in variant or "lever" in variant else None
        x, h = infer(a, d, variant, bank)
        policy = "bridge-kinetic" if "coast" in variant else "bridge-fusion"
        stem = OUT / f"{prefix}pool-{variant}-{k}"
        np.savetxt(stem.with_suffix(".state"), x, fmt="%d %.8f %.8f %.8f %.8f")
        np.savetxt(
            stem.with_suffix(".votes"),
            h,
            fmt="%.6f",
            delimiter=",",
            header="frame,mode,weight,live,age,yaw",
            comments="",
        )
        launch(
            OUT / (k + ".obs"),
            stem.with_suffix(".csv"),
            policy,
            OUT / f"{prefix}{k}.lk",
            stem.with_suffix(".diag"),
        )
        if len(table(stem.with_suffix(".csv"))) != len(a):
            raise ValueError(stem)
        print(k, variant, "wide", int(sum(h[:, 3])), flush=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument(
        "variants",
        nargs="+",
        choices=[
            "control",
            "visual",
            "visual-yaw",
            "course",
            "course-yaw",
            "coast",
            "coast-stable-yaw",
            "coast-stable-yaw-burst",
            "coast-stable-yaw-lever",
            "coast-stable-glide",
            "coast-stable-glide-burst",
        ],
    )
    p.add_argument("--mask", action="store_true")
    p.add_argument("--keys", default="NQCBM")
    p.add_argument("--workers", type=int, default=4)
    args = p.parse_args()
    if not set(args.keys) <= set(CLIPS) or len(set(args.keys)) != len(args.keys):
        p.error("unknown or duplicate clip")
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        list(pool.map(lambda k: run(k, args.variants, args.mask), args.keys))


if __name__ == "__main__":
    main()
