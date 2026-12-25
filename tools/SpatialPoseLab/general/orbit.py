"""Independent two-view pitch observations from an inward-facing orbit camera.

Only keyframes with the same measured pivot are eligible. Along each view
ray the point's unknown depth is eliminated analytically. No prior on pitch,
screen targets, boost status or knowledge of any static landmark.
"""

import numpy as np
import struct
from collections import deque
import argparse
from run import OUT
from belief import table
from synthetic import axes

MARK = np.dtype([("id", "<u4"), ("uv", "<f4", (2,))])


def tracks(path, frames):
    with path.open("rb") as fp:
        for tick in frames:
            header = fp.read(20)
            timestamp, n, p, key = struct.unpack("<q3I", header)
            if abs((timestamp - 20_000_000_000) * 6e-8 - tick) > 0.001 or max(n, p) > 512:
                raise ValueError("track stream is out of sync")
            fp.seek(n * 16, 1)
            if not key:
                fp.seek(p * 12, 1)
                yield None
            else:
                yield np.frombuffer(fp.read(p * 12), dtype=MARK)
        if fp.read(1):
            raise ValueError("excess tracks")


def rot(par):
    a, b, yaw = par
    return axes(yaw, b) @ axes(0, a).T


def fit(p, q, turn, f, free_depth=True):
    p = np.column_stack((p / f, np.ones(len(p))))
    q = q / f
    v = np.column_stack((q, np.ones(len(q))))

    def unit(r):
        return r / np.linalg.norm(r, axis=1, keepdims=True)

    u, s, w = np.linalg.svd(unit(v).T @ unit(p))
    r = u @ np.diag([1.0, 1.0, np.linalg.det(u @ w)]) @ w
    sign = np.sign(turn)
    first = np.degrees(np.arctan2(-sign * r[0, 1], -sign * r[0, 2]))
    last = np.degrees(np.arctan2(sign * r[1, 0], sign * r[2, 0]))
    if abs(first) > 80 or abs(last) > 80:
        return
    par = np.array([first, last, turn])

    def residual(theta):
        # Camera origin = pivot - arm * forward. In the second camera's
        # coordinates the displacement term is (e3 - R e3) * arm/depth.
        r = rot(theta)
        a = p @ r.T
        b = np.array([0.0, 0.0, 1.0]) - r[:, 2]
        x = a[:, :2] - a[:, 2:] * q
        y = b[None, :2] - b[2] * q
        t = -np.sum(x * y, axis=1) / (np.sum(y * y, axis=1) + 1e-8)
        t = np.clip(t[:, None], 0, 0.42) if free_depth else 0
        return f * (x + y * t) / np.maximum(0.2, a[:, 2:] + b[2] * t)

    for sigma in [6, 4, 2.5, 1.5, 1.0, 1.0]:
        e = residual(par)
        d = np.column_stack([((residual(par + h) - e) / 0.002).ravel() for h in np.eye(3) * 0.002])
        weight = np.repeat(1 / (1 + np.sum(e * e, axis=1) / sigma**2), 2)
        H = (d.T * weight) @ d
        z = d.T @ (weight * e.ravel())
        H[2, 2] += 1 / 0.85**2
        z[2] += (par[2] - turn) / 0.85**2
        cov = np.linalg.inv(H + 0.001 * np.eye(3))
        par -= np.clip(cov @ z, -4, 4)
    e = np.linalg.norm(residual(par), axis=1)
    use = e < 1.6
    if sum(use) < 20 or max(abs(par[:2])) > 72:
        return
    width = np.ptp(q[use, 0]) * f
    return np.r_[par, np.sqrt(cov[1, 1]), width, np.median(e), sum(use), np.mean(use)]


def sample(k, mask=False):
    stem = "mask-" if mask else ""
    a = table(OUT / f"{stem}bridge-visual-{k}.csv")
    hist = deque()
    results = []
    for i, mark in enumerate(tracks(OUT / f"{stem}{k}.lk", a.t)):
        if not i or a.t[i] - a.t[i - 1] > 12:
            hist.clear()
        if mark is None:
            continue
        if not a.x[i] or a.age[i] > 0.2 or a.h[i] < 0 or a.speed[i] > 2:
            hist.clear()
            continue
        while hist and a.t[i] - a.t[hist[0][0]] > 90:
            hist.popleft()
        pos = np.array([a.x[i], a.y[i], a.z[i]])
        if hist and np.linalg.norm(pos - hist[-1][2]) > 1.05:
            hist.clear()
        sel = []
        for j, ls, old in hist:
            if np.linalg.norm(pos - old) > 1.05 or a.t[i] - a.t[j] < 8:
                continue
            dy = (a.h[i] - a.h[j] + 180) % 360 - 180
            if 7 <= abs(dy) <= 32:
                sel.append((abs(18 - abs(dy)), j, ls, dy))
        hist.append((i, mark, pos))
        for _, j, ls, dy in sorted(sel)[:4]:
            _, u, v = np.intersect1d(ls["id"], mark["id"], assume_unique=True, return_indices=True)
            p = ls["uv"][u] - [429.5, 299.5]
            q = mark["uv"][v] - [429.5, 299.5]
            ok = np.linalg.norm(q - p, axis=1) > 8
            p = p[ok]
            q = q[ok]
            if len(p) < 25 or np.ptp(q[:, 0]) < 340:
                continue
            focal = 640 / np.tan(np.deg2rad(37))
            fit1 = fit(p, q, dy, focal, True)
            fit0 = fit(p, q, dy, focal, False)
            if fit1 is not None:
                results.append([a.t[i], a.t[j], dy, len(p), *fit1, fit0[1] if fit0 is not None else -999])
                break
    out = OUT / f"{stem}orbit-{k}.csv"
    np.savetxt(
        out,
        np.asarray(results).reshape(-1, 13),
        fmt="%.7f",
        delimiter=",",
        header="t,origin,measured,n,p0,p1,yaw,sigma,width,residual,valid,fraction,fixed",
        comments="",
    )
    print(k, len(results), flush=True)


def adjust(a, obs, quality):
    # Apply a *relative* correction to a valid connected track. It never
    # authorizes a position, survives a missing frame, or changes the lens.
    result = a.copy().view(np.recarray)
    index = {int(x.t): x for x in obs}
    delta = 0.0
    accepted = 0
    last = -1e5
    candidates = deque()
    for i, t in enumerate(a.t):
        if not i or t - a.t[i - 1] > 6 or a.follow[i] == -999 or a.speed[i] > 2 or abs(a.ofov[i] - 74) > 1.1:
            candidates.clear()
            delta = 0.0
            continue
        while candidates and t - candidates[0][0] > 21:
            candidates.popleft()
        x = index.get(int(t))
        if x is not None:
            d = x.p1 - a.follow[i]
            strong = (
                x.sigma < 0.8
                and x.fraction > 0.64
                and x.width > 365
                and abs(x.yaw - x.measured) < 2.1
                and abs(d) < 5
            )
            if not quality or strong:
                candidates.append((t, d))
                offsets = [r[1] for r in candidates]
                if not quality:
                    delta = d
                    last = t
                    accepted += 1
                elif len(offsets) >= 2 and np.ptp(offsets) < 1.6:
                    delta += np.clip(0.65 * (np.median(offsets) - delta), -0.65, 0.65)
                    last = t
                    accepted += 1
        if t - last > 30:
            delta *= 0.82
        if abs(a.follow[i] + delta) < 70:
            result.follow[i] += delta
    return result, accepted


def apply(k, base):
    from measure import read

    a = read(base, k)
    path = OUT / f"orbit-{k}.csv"
    if path.read_text().count("\n") < 2:
        obs = []
    else:
        obs = np.atleast_1d(table(path)).view(np.recarray)
    for typ in ["raw", "voted"]:
        r, n = adjust(a, obs, typ == "voted")
        print(k, typ, len(obs), n, flush=True)
        path = OUT / f"arc-{typ}-{k}.csv"
        np.savetxt(
            path,
            np.stack([r[f] for f in r.dtype.names], axis=1),
            header=",".join(r.dtype.names),
            comments="",
            delimiter=",",
            fmt="%.12g",
        )


def simulation():
    rng = np.random.default_rng(7083)
    out = []
    for i in range(180):
        f = 850
        p = rng.uniform([-380, -260], [380, 60], (160, 2))
        depths = np.exp(rng.uniform(np.log(20), np.log(230), (len(p), 1)))
        start = rng.uniform(-59, 9)
        end = start + rng.uniform(-6, 6)
        yaw = rng.uniform(7, 27) * (-1 if i % 2 else 1)
        # Generate directly in world coordinates about a common target.
        r0, r1 = axes(0, start), axes(yaw, end)
        xyz = (np.column_stack([p / f, np.ones(len(p))]) * depths) @ r0 - 6.3 * r0[2]
        v = (xyz + 6.3 * r1[2]) @ r1.T
        q = f * v[:, :2] / v[:, 2:] + rng.normal(0, 0.25, (len(v), 2))
        q[::9] += rng.normal(0, 10, (len(q[::9]), 2))
        ok = (abs(q[:, 0]) < 410) & (abs(q[:, 1] + 100) < 190)
        scores = [fit(p[ok], q[ok], yaw + 0.25, f, b) for b in (False, True)]
        out.append([start, end, yaw, *[np.nan if t is None else abs(t[1] - end) for t in scores]])
    np.savetxt(
        OUT / "arc-control.csv",
        np.array(out),
        header="first,last,turn,centerOnly,orbit",
        comments="",
        delimiter=",",
    )
    a = np.array(out)[:, 3:]
    common = a[np.isfinite(a).all(1)]
    print("synthetic valid", np.isfinite(a).sum(0), "paired median", np.median(common, axis=0))
    assert np.isfinite(a[:, 1]).sum() >= 170 and np.nanmedian(a[:, 1]) < 0.3
    assert len(common) > 10 and np.median(common[:, 0]) > np.median(common[:, 1])


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBM")
    p.add_argument("--mask", action="store_true")
    p.add_argument("--apply")
    p.add_argument("--synthetic", action="store_true")
    args = p.parse_args()
    if args.synthetic:
        simulation()
    for k in args.keys:
        if args.apply:
            apply(k, args.apply)
        else:
            sample(k, args.mask)
