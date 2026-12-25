"""Repeatable, isolated per-pair timings and detection costs on difficult turns.

Run after background replays exit. The clock excludes video decoding, resizing
and the primary tracker. These are not end-to-end latency measurements.
"""

import json
from pathlib import Path
import sys
import time
import cv2 as cv
import numpy as np
from rays import read_turns, turns, OUT, collect
from peripheral import enhance, matches, solve, p0, source


def contrast(gray):
    a = gray.copy()
    a[116:333, 210:341] = 0
    a[116:333, 615:750] = 0
    q = cv.GaussianBlur(a, (5, 5), 1.1)
    return cv.addWeighted(q, 4.5, cv.blur(q, (31, 31)), -3.7, 64)


def timed(images, windows, stride, fast):
    fn = contrast if fast else enhance
    pts = p0[::stride].copy()
    times = []
    bank = {}
    for t in windows:
        old = fn(images[t - 6])
        z = []
        for j in range(t - 5, t + 1):
            t0 = time.perf_counter()
            cur = fn(images[j])
            t1 = time.perf_counter()
            p, q = matches(old, cur, pts)
            t2 = time.perf_counter()
            z.append(solve(p, q))
            t3 = time.perf_counter()
            times.append([(t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3, (t3 - t0) * 1e3])
            old = cur
        bank[t] = np.array(z)
    return bank, np.round(np.percentile(times, [50, 90], axis=0), 3).tolist()


def bench():
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    cv.setNumThreads(4)
    a, _ = collect("N")
    bank = read_turns("N")
    ids = sorted(
        int(t)
        for t in bank
        if 223 <= t / 60 <= 226 or 262.7 <= t / 60 <= 266.1 or 382.5 <= t / 60 <= 385
    )
    v = source("N")
    images = {}
    for j in sorted(set(i for t in ids for i in range(t - 6, t + 1))):
        if v.get(1) < j - 150:
            v.set(1, j)
        while v.get(1) < j:
            if not v.grab():
                raise IOError(j)
        ok, frame = v.read()
        if not ok or int(v.get(1)) != j + 1:
            raise IOError(j)
        images[j] = cv.resize(
            cv.cvtColor(frame, cv.COLOR_BGR2GRAY), (960, 540), interpolation=cv.INTER_AREA
        )
    v.release()
    data = {}
    timed(images, ids[:1], 1, False)
    for name, stride, fast in [
        ("full", 1, False),
        ("box", 1, True),
        ("half", 2, True),
        ("third", 3, True),
        ("quarter", 4, True),
    ]:
        z, perf = timed(images, ids, stride, fast)
        pred = turns(a, z, "both", stride)
        ys = {int(a.t[i]): round(float(pred[i]), 2) for i in np.flatnonzero(pred != -999)}
        data[name] = {"frames": len(ids) * 6, "times": perf, "sweeps": ys}
        print(name, stride, perf, ys, flush=True)
    (OUT / "cost-rays.json").write_text(json.dumps(data, indent=2))


if __name__ == "__main__":
    bench()
