"""Constrain two-view epipolar geometry by HUD position and pan.
This is a flight-only ablation, never feeds the keyframes on foot."""

import csv
from scipy.optimize import least_squares
from lab import rows, np, OUT
from flight import sky, OFFSETS, flight_queries
from features import match
from rotation import basis
from rotation import rays
from score import project


def solve(s, k, f, j, focal, offset, prior):
    p1, p2 = s[j][1:4], s[f][1:4]
    H, h = s[j][5], s[f][5]
    if min(H, h) < 0 or s[j][4] < 0.8:
        return
    disp = p2 - p1
    if not 14 < np.linalg.norm(disp) * 60 / (f - j) < 46:
        return
    a, A = sky(k, j)
    b, B = sky(k, f)
    i, u = match(A, B, 0.78).T
    x, y = a[i], b[u]
    mask = np.linalg.norm(x - y, axis=1) > 2
    if mask.sum() < 18:
        return
    x, y = x[mask][:320], y[mask][:320]
    r1, r2 = rays(x, focal), rays(y, focal)

    def model(z):
        p, tilt, dh = z
        U, V = basis(H + dh, p - tilt), basis(h, p)
        baseline = V @ (-disp + 6.3 * (V[2] - U[2]) + offset * (V[0] - U[0]))
        return r1 @ (V @ U.T).T, baseline

    def residual(z):
        rot, t = model(z)
        normal = np.cross(t, rot)
        return focal * np.sum(normal * r2, axis=1) / np.maximum(np.linalg.norm(normal, axis=1), 1.0e-5)

    def objective(z):
        return np.r_[residual(z), (z[0] - prior) / 4, z[1] / 12, z[2] / 0.8]

    # Approximate tilt from image motion in the upper part, then robust refinement.
    approx = np.clip(np.degrees(np.median((y[:, 1] - x[:, 1]) / focal)), -20, 20)
    z = np.array([prior, approx, 0])
    for c in [3.0, 0.7]:
        z = least_squares(objective, z, loss="cauchy", f_scale=c, max_nfev=35).x
    good = abs(residual(z)) < 1.2
    rot, t = model(z)
    # Both depths must be positive. t is first centre relative to second.
    dot = (rot * r2).sum(axis=1)
    dep = (dot * (r2 @ t) - rot @ t) / np.maximum(1 - dot * dot, 1.0e-10)
    valid = good & (dep > 2) & (dep * dot + (r2 @ t) > 2)
    if valid.sum() < max(15, 0.48 * len(x)) or np.ptp(y[valid, 0]) < 205:
        return
    if abs(z[2]) > 3 or abs(z[0]) > 45 or abs(z[0] - prior) > 12:
        return
    return z[0]


def run():
    maps = {k: {int(r[0]): r for r in rows(k)} for k in "CBQ"}
    with (OUT / "constrained.csv").open("w", newline="") as dst:
        wr = csv.writer(dst)
        wr.writerow(["key", "frame", "angle", "slope", "pitch", "slopeX", "slopeY", "x", "y", *OFFSETS])
        for k, f in flight_queries():
            s = maps[k]
            vals = np.full(len(OFFSETS), np.nan)
            out = [np.nan] * 7
            if f in s and s[f][4] >= 0.8 and s[f][5] >= 0:
                pos, h = s[f][1:4], s[f][5]
                rates = [
                    (pos - s[f - d][1:4]) * 60 / d
                    for d in OFFSETS
                    if f - d in s
                    and s[f - d][4] >= 0.8
                    and 14 < np.linalg.norm(pos - s[f - d][1:4]) * 60 / d < 46
                ]
                if len(rates) >= 3:
                    v = np.median(rates, axis=0)
                    prior = np.degrees(np.arctan2(v[2], np.linalg.norm(v[:2])))
                    angle, offset = (94.0, 0.0) if np.linalg.norm(v) > 29 else (86.0, 1.15)
                    focal = 640 / np.tan(np.deg2rad(0.5 * angle))
                    for l, d in enumerate(OFFSETS):
                        if f - d in s:
                            p = solve(s, k, f, f - d, focal, offset, prior)
                            if p is not None:
                                vals[l] = p
                    votes = vals[np.isfinite(vals)]
                    p = np.nan
                    if len(votes) >= 2:
                        accept = abs(votes - np.median(votes)) < 2
                        if accept.sum() >= 2 and accept.sum() > len(votes) / 2:
                            p = np.median(votes[accept])
                    out = [
                        angle,
                        prior,
                        p,
                        *project(pos, h, prior, focal, offset),
                        *project(pos, h, p, focal, offset),
                    ]
            wr.writerow([k, f, *out, *vals])


if __name__ == "__main__":
    run()
