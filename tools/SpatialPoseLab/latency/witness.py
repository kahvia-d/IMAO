"""Independent fits of image regions. No reference labels or pose targets."""

import sys, argparse
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "online"))
from camera import cv, np, per, contrast, OUT, belief, CLIPS, drift, rays, perf_counter

LAB = Path("out/pose-lag-1225")
LAB.mkdir(parents=True, exist_ok=True)


def regions(p, q):
    # A feature must stay on its own side for the whole pair.
    left = (p[:, 0] < -65) & (q[:, 0] < -65)
    right = (p[:, 0] > 65) & (q[:, 0] > 65)
    return np.stack([per.solve(p[m], q[m]) for m in (left, right)])


def observe(a, b):
    p, q = per.matches(a, b)
    z = per.solve(p, q)
    start = perf_counter()
    s = regions(p, q)
    return z, s, (perf_counter() - start) * 1000


def angle(z, delta, lateral):
    dp, yaw, _, n, w, h, u, r, div, total = z.T
    sign = np.sign(delta)
    ok = (
        (yaw * sign > 0.45)
        & (w > 155)
        & (h > 175)
        & (n >= 15)
        & (n >= 0.14 * total)
        & (abs(div) < 0.52)
    )
    if np.count_nonzero(ok) < 3:
        return np.array([-999.0, 0.0, 0.0, 0.0, 0.0])
    tail = np.cumsum(dp[::-1])[::-1] - 0.5 * dp
    # Retain the uncorrected rotation on each side. Any history-derived
    # shear is deliberately absent from both witnesses.
    pitch = np.degrees(
        np.arctan2(sign * r * (1 - 6.3 / 100), -sign * (u + np.degrees(lateral / 6000)))
    )
    samples = (pitch + 1.06 * tail)[ok]
    centre = np.median(samples)
    return np.array(
        [centre, ok.sum(), np.median(abs(samples - centre)), np.ptp(samples), yaw[ok].sum() / delta]
    )


def corroborate(a, z):
    i = len(a) - 1
    delta = (a.h[i] - a.h[i - 3] + 180) % 360 - 180
    v = 0.0
    if i >= 9 and a.x[i - 9] and a.t[i] - a.t[i - 9] == 18 and not any(belief.breaks(a[-10:])[1:]):
        dt = 0.3 + a.age[i - 9] - a.age[i]
        if dt > 0.14:
            h = np.radians(a.h[i] - 0.5 * delta)
            v = np.clip(
                ((a.x[i] - a.x[i - 9]) * np.cos(h) + (a.y[i] - a.y[i - 9]) * np.sin(h)) / dt,
                -14.0,
                14.0,
            )
    return np.r_[angle(z[:, 0], delta, v), angle(z[:, 1], delta, v)]


def recover(k):
    # For the full-sequence *controlled* replay only, recover the two
    # disjoint fits at the exact observation times previously recorded.
    # Compare the recomputed whole-frame result before using any side fit.
    a = belief.table(OUT / f"live-restore-{k}.csv")
    wanted = np.flatnonzero(a.ray != -999)
    data = np.zeros((len(a), 11))
    data[:, 0] = a.t
    if len(wanted):
        packed = np.loadtxt(OUT / f"live-restore-{k}.sweep").reshape(-1, 6, 11)
        bank = {int(g[-1, 0]): g[:, 1:] for g in packed}
        cap = per.source(k)
        cache = {}
        with ThreadPoolExecutor(max_workers=3) as pool:
            for i in wanted:
                t = int(a.t[i])
                for j in range(t - 6, t + 1):
                    if j in cache:
                        continue
                    if cap.get(1) > j or cap.get(1) < j - 120:
                        cap.set(1, j)
                    while cap.get(1) < j:
                        if not cap.grab():
                            raise IOError(k)
                    valid, frame = cap.read()
                    if not valid or int(cap.get(1)) != j + 1:
                        raise IOError((k, j))
                    cache[j] = contrast(
                        cv.resize(
                            cv.cvtColor(frame, cv.COLOR_BGR2GRAY),
                            (960, 540),
                            interpolation=cv.INTER_AREA,
                        )
                    )
                jobs = [pool.submit(observe, cache[j - 1], cache[j]) for j in range(t - 5, t + 1)]
                z, s, cost = zip(*[r.result() for r in jobs])
                np.testing.assert_allclose(z, bank[t], atol=0.0001, rtol=1e-6, err_msg=f"{k} {t}")
                data[i, 1:] = corroborate(a[max(0, i - 31) : i + 1], np.asarray(s))
                cache = {t: cache[t]}
        cap.release()
    np.save(LAB / f"eyes-{k}.npy", data)
    print(k, len(wanted), "witness observations", flush=True)


if __name__ == "__main__":
    cv.setNumThreads(1)
    parser = argparse.ArgumentParser()
    parser.add_argument("--keys", default="MQBCAN")
    args = parser.parse_args()
    if not set(args.keys) <= set(CLIPS):
        parser.error("unknown clip")
    for k in args.keys:
        recover(k)
