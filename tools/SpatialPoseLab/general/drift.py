"""Estimate apparent roll caused by sideways translation across varying depths.

Use peripheral tracks from earlier intervals with nearly constant heading,
before the current turn. Each pair ends at or before the previous keyframe.
"""

from pathlib import Path
import sys
import numpy as np
import cv2 as cv
from peripheral import source, solve, enhance, matches
from belief import collect, OUT, breaks


def speed(a, i):
    if i < 9 or a.t[i] - a.t[i - 9] != 18:
        return 0.0
    r, s = a[i], a[i - 9]
    dt = 0.3 + s.age - r.age
    if dt < 0.14 or not s.x or not r.x:
        return 0.0
    h = np.radians(r.h)
    return ((r.x - s.x) * np.cos(h) + (r.y - s.y) * np.sin(h)) / dt


def history(a, i):
    if abs(speed(a, i)) < 3:
        return []
    js = []
    for j in range(i - 3, max(9, i - 19), -3):
        if a.t[i] - a.t[j] > 36 or a.t[j] - a.t[j - 3] != 6:
            break
        if min(a.h[j], a.h[j - 3]) < 0:
            break
        if abs((a.h[j] - a.h[j - 3] + 180) % 360 - 180) > 0.18:
            continue
        if abs((a.h[j] - a.h[i] + 180) % 360 - 180) > 28:
            break
        if abs(a.tilt[j - 2 : j + 1]).max() > 1 or a.speed[j] > 16:
            continue
        if speed(a, j) * speed(a, i) <= 0 or abs(speed(a, j)) < 3:
            continue
        js.append(j)
    return js[:3]


def read_drift(k):
    path = OUT / (k + ".drift")
    if not path.stat().st_size:
        return {}
    raw = np.loadtxt(path).reshape(-1, 3, 11)
    np.testing.assert_array_equal(raw[:, :, 0], raw[:, -1:, 0] + np.arange(-4, 1, 2))
    return {g[-1, 0]: g[:, 1:] for g in raw}


def correct(a, turn, bank, stored, arm=True):
    # With varying scene depth, lateral translation appears as a roll
    # in the four-coefficient image fit. Measure the effect per metre
    # from preceding intervals with almost no heading change.
    from rays import sweep

    reset = breaks(a)
    result = turn.copy()
    for i in np.flatnonzero(turn != -999):
        candidates = []
        right = speed(a, i)
        if abs(right) < 4:
            continue
        for j in history(a, i):
            if np.any(reset[max(0, j - 9) : i + 1]):
                continue
            z = stored[a.t[j]]
            v = speed(a, j)
            use = (z[:, 3] >= 90) & (z[:, 4] > 400) & (z[:, 5] > 200)
            if sum(use) < 2:
                continue
            r = z[use, 7]
            if np.ptp(r) > 0.22:
                continue
            candidates.append(np.median(r) * 30 / v)
        if len(candidates) < 2:
            continue
        b = np.median(candidates)
        if abs(b * right / 30) < 0.065 or np.median(abs(candidates - b)) * abs(right) / 30 > 0.08:
            continue
        z = bank[a.t[i]].copy()
        delta = (a.h[i] - a.h[i - 3] + 180) % 360 - 180
        travel = right / 60
        if arm:
            travel = travel - 6.3 * np.deg2rad(z[:, 1]) * np.cos(np.deg2rad(turn[i]))
        z[:, 7] -= np.clip(b * travel, -0.28, 0.28)
        val = sweep(z, delta, right, 100)
        if val is not None and abs(val - turn[i]) < 10:
            result[i] = val
    return result


def prepare(k):
    from rays import read_turns, turns

    bank = read_turns(k)
    times = set()
    for mask in [False, True]:
        a, _ = collect(k, mask)
        raw = turns(a, bank, "both")
        times.update(int(a.t[j]) for i in np.flatnonzero(raw != -999) for j in history(a, i))
    times = sorted(times)
    v = source(k)
    print(k, len(times), flush=True)
    rows = []
    for t in times:
        if v.get(1) < t - 186:
            v.set(1, t - 6)
        for b in range(t - 6, t + 1, 2):
            if b == t - 6 and v.get(1) == b + 1:
                continue
            while v.get(1) < b:
                if not v.grab():
                    raise IOError((k, t))
            ok, im = v.read()
            if not ok or int(v.get(1)) != b + 1:
                raise IOError((k, b, v.get(1)))
            q = enhance(
                cv.resize(cv.cvtColor(im, cv.COLOR_BGR2GRAY), (960, 540), interpolation=cv.INTER_AREA)
            )
            if b > t - 6:
                rows.append(np.r_[b, solve(*matches(p, q))])
            p = q
    v.release()
    np.savetxt(OUT / (k + ".drift"), np.asarray(rows).reshape(-1, 11), fmt="%.7g")


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    cv.setNumThreads(3)
    for k in "MNQCBA":
        prepare(k)
