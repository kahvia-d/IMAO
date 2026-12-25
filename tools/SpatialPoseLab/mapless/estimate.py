"""Estimate pose for each endpoint from scratch. No target or spatial reference.
Assume flight vs on-foot is known. No observation after the endpoint is used.
"""

from windows import D, T, OUT, read, file, samples, extra, rows, np, csv, sys
from fit import optimize, axes
from functools import lru_cache
import time


@lru_cache(None)
def sensors(k):
    data = rows(k)
    if k in "QC":
        a = np.loadtxt(D / f"fill-{k}.csv", delimiter=",", skiprows=1, ndmin=2)
        data = np.vstack([data, a])
    return {int(r[0]): r for r in data}


@lru_cache(None)
def hud():
    return {(r["key"], int(r["t"])): float(r["boost"]) for r in read(D / "hud.csv")}


def prepare(k, t, mode, count, fixed=False, auto=False, upper=False):
    with np.load(file(k, t)) as ar:
        tr = ar["tr"][:count]
        ts = ar["times"][:count]
    if upper:
        tr[tr[:, :, 1] >= 320] = np.nan
    assert ts[0] == t and ts[-1] >= t - 120 and np.all(np.diff(ts) == -6)
    records = np.asarray([sensors(k)[v] for v in ts])
    if records[0, 5] < 0:
        raise ValueError("missing heading")
    P = records[:, 1:4] * [1, -1, 1]
    n = len(records)
    age = (t - ts) / 60.0
    # Require consistent neighbours, reject digits dropped at high OCR confidence.
    good = records[:, 4] >= 0.8
    lengths = np.linalg.norm(P[:, None] - P[None, :], axis=2)
    gaps = np.abs(age[:, None] - age[None, :])
    supported = (lengths < 48 * gaps + 2) & good[None, :]
    good &= supported.sum(1) >= max(3, int(n * 0.5))
    if good.sum() < 3 or np.argmax(good) > 2:
        raise ValueError("missing XYZ")
    v = np.flatnonzero(good)

    def interp(data, idx):
        table = np.array([np.interp(age, age[idx], a[idx]) for a in data.T]).T
        for end, other, direction in [(idx[0], idx[1], -1), (idx[-1], idx[-2], 1)]:
            sel = (age - age[end]) * direction > 0
            table[sel] = data[end] + (age[sel] - age[end])[:, None] * (data[other] - data[end]) / (
                age[other] - age[end]
            )
        return table

    pos = interp(P, v)
    ok = records[:, 5] >= 0
    if ok.sum() < 2:
        raise ValueError("few headings")
    h = np.interp(age, age[ok], np.unwrap(np.deg2rad(records[ok, 5])))
    # Estimate movement using the latest half second of consistent samples.
    w = v[age[v] <= 0.6]
    if len(w) < 3:
        w = v[:3]
    dt = age[w] - age[w].mean()
    vel = -(dt @ P[w]) / (dt @ dt)
    speed = np.linalg.norm(vel)
    states = np.array([hud()[k, int(tt)] for tt in ts]) if auto else None
    fly = states[0] >= 0 if auto else mode == "f"
    boost = fly and speed > 29
    fov = 94 if boost else 86 if fly else 74
    off = 1.15 if fly and not boost else 0
    arm = np.tile([off, 0, 6.3], (n, 1))
    focal = 640 / np.tan(np.radians(fov / 2))
    if auto:
        arm[:, 0] = np.where(states < 0, 0.0, 1.15 * (1 - states))
        angles = np.where(states < 0, 74.0, 86 + 8 * states)
        fs = 640 / np.tan(np.radians(angles / 2))
        focal = fs[0]
    slope = np.degrees(np.arctan2(vel[2], np.linalg.norm(vel[:2]))) if speed > 5 and fly else -8.0
    base = np.clip(slope, -35, 25)
    cam = np.column_stack(
        (h, np.full(n, np.radians(base)), pos + [0, 0, 0.6], np.full(n, np.log(focal)))
    )
    if auto:
        cam[:, 5] = np.log(fs)
    for i in range(1, n):
        x, y = tr[i - 1], tr[i]
        keep = np.isfinite(x[:, 0] + y[:, 0])
        if keep.sum() < 5:
            cam[i, 1] = cam[i - 1, 1]
            continue
        src = np.column_stack(((x[keep] - [639.5, 359.5]) / focal, np.ones(keep.sum())))
        a = axes(np.array([[h[i - 1], cam[i - 1, 1]], [h[i], cam[i - 1, 1]]]))[0]
        dst = src @ a[0] @ a[1].T
        move = np.arctan2(y[keep, 1] - 359.5, focal) - np.arctan2(dst[:, 1], dst[:, 2])
        cam[i, 1] = np.clip(cam[i - 1, 1] + np.median(move), -1, 1)
    sigma = np.tile(
        [np.deg2rad(0.7), np.deg2rad(15), 0.48, 0.48, 0.48, 0.00001 if fixed else 0.018], (n, 1)
    )
    sigma[~ok, 0] = np.radians(8)
    sigma[~good, 2:5] = 1.6
    return tr, cam, arm, sigma, speed, base, good[0]


def one(job, count=21, fixed=False, auto=False):
    k, t, m = job
    if auto:
        m = "f" if hud()[k, t] >= 0 else "g"
    try:
        tr, cam, arm, sigma, speed, base, fresh = prepare(k, t, m, count, fixed, auto)
        then = time.perf_counter()
        estimates, sd, n, span, uv = optimize(tr, cam, arm, sigma)
        ms = (time.perf_counter() - then) * 1000
    except ValueError as exc:
        if str(exc) not in ["few tracks", "missing heading", "few headings", "missing XYZ"]:
            raise
        return [k, t, m, str(exc), *([np.nan] * 21)]
    c = estimates[0]
    tag = "auto" if auto else "fixed" if fixed else "joint"
    (D / "inliers").mkdir(exist_ok=True)
    np.save(D / "inliers" / f"{tag}-{count}-{k}{t}.npy", uv)
    return [
        k,
        t,
        m,
        "fit",
        *cam[0, 2:5],
        np.degrees(cam[0, 0]) % 360,
        base,
        np.exp(cam[0, 5]),
        arm[0, 0],
        speed,
        int(fresh),
        *c[2:5],
        np.degrees(c[0]) % 360,
        np.degrees(c[1]),
        np.exp(c[5]),
        sd,
        n,
        *span,
        ms,
        np.ptp(cam[:, 0]) * 180 / np.pi,
    ]


def run(count=21, fixed=False, auto=False):
    from concurrent.futures import ThreadPoolExecutor

    tag = "auto" if auto else "fixed" if fixed else "joint"
    jobs = list(dict.fromkeys(samples() + extra()))
    with (D / f"{tag}-{count}.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        keys = "key t mode status x y z h slope k off speed fresh ax ay az yaw pitch focal sd n width height ms turn".split()
        w.writerow(keys)
        with ThreadPoolExecutor(3) as ex:
            for i, r in enumerate(ex.map(lambda job: one(job, count, fixed, auto), jobs)):
                assert len(r) == len(keys)
                w.writerow(r)
                if i % 20 == 0:
                    fp.flush()
    print(tag, count, len(jobs), flush=True)


if __name__ == "__main__":
    for count in [int(v) for v in sys.argv[1:] if v.isdigit()] or [21]:
        run(count, "--fixed" in sys.argv or "--auto" in sys.argv, "--auto" in sys.argv)
