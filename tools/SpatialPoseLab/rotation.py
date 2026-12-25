"""Estimate yaw and both absolute pitches of an upright, mostly rotating view pair."""

from lab import np, cv, FOCAL, PRINCIPAL
from features import features, match
from functools import lru_cache


def basis(yaw, pitch):
    h, p = np.radians([yaw, pitch])
    a, b, c, d = np.cos(h), np.sin(h), np.cos(p), np.sin(p)
    return np.array([[a, b, 0.0], [-b * d, a * d, c], [b * c, -a * c, d]])


def rays(xy, focal=FOCAL):
    a = np.column_stack(((xy - PRINCIPAL) * [1, -1], np.full(len(xy), focal)))
    return a / np.linalg.norm(a, axis=1)[:, None]


def orthogonal(a, idx):
    i, j = idx.T
    z = np.cross(a[i], a[j])
    z /= np.maximum(1.0e-10, np.linalg.norm(z, axis=1, keepdims=True))
    return np.stack((a[i], np.cross(z, a[i]), z), axis=1)


def consensus(x, y, turn, fa=FOCAL, fb=FOCAL, relative=False):
    n = len(x)
    if n < 10:
        return
    a, b = rays(x, fa), rays(y, fb)
    # Rotation hypotheses from pairs of separated rays of similar separation.
    pair = np.random.default_rng(7).integers(n, size=(1200, 2))
    i, j = pair.T
    alpha = np.linalg.norm(a[i] - a[j], axis=1)
    beta = np.linalg.norm(b[i] - b[j], axis=1)
    candidate = pair[(alpha > 0.095) & (abs(alpha - beta) < 0.007)][:100]
    if len(candidate) == 0:
        return
    M = orthogonal(b, candidate).transpose(0, 2, 1) @ orthogonal(a, candidate)
    e2 = (2 - 2 * np.sum((M @ a.T) * b.T, axis=1)) * fb**2
    R = M[np.maximum(0, 1 - e2 / 12).sum(1).argmax()]
    for tol in [4, 2.8, 2, 1.6]:
        e = np.linalg.norm(a @ R.T - b, axis=1) * fb
        w = np.maximum(0, 1 - (e / tol) ** 2)
        if (w > 0).sum() < 8:
            return
        u, _, vt = np.linalg.svd((b * w[:, None]).T @ a)
        if np.linalg.det(u @ vt) < 0:
            u[:, -1] *= -1
        R = u @ vt
    err = np.linalg.norm(a @ R.T - b, axis=1) * fb
    inlier = err < 1.7
    if inlier.sum() < 9:
        return
    if relative:
        return R, inlier, np.median(err[inlier])
    sign = np.sign(R[2, 0])
    dh = sign * np.degrees(np.arccos(np.clip(R[0, 0], -1, 1)))
    if abs(dh - turn) > 4 or abs(dh) < 4:
        return
    p0 = np.degrees(np.arctan2(sign * R[0, 1], -sign * R[0, 2]))
    p1 = np.degrees(np.arctan2(-sign * R[1, 0], sign * R[2, 0]))
    if max(abs(p0), abs(p1)) > 55:
        return
    span = min(np.ptp(x[inlier, 0]), np.ptp(y[inlier, 0]))
    return (p0, p1, dh, int(inlier.sum()), span, np.median(err[inlier]), R, inlier)


@lru_cache(200)
def subset(k, f):
    xy, d = features(k, f)
    idx = np.where((xy[:, 1] < 276) & (np.abs(xy[:, 0] - 640) < 478))[0]
    # Limit the cost of exhaustive descriptor matching with a repeatable sample.
    if len(idx) > 740:
        rng = np.random.default_rng(53)
        idx = idx[rng.choice(len(idx), 740, replace=False)]
    return xy[idx], d[idx]


def edge(a, b, turn, fa=FOCAL, fb=FOCAL):
    x, A = subset(*a)
    y, B = subset(*b)
    i, j = match(A, B, 0.825).T
    z = consensus(x[i], y[j], turn, fa, fb)
    return None if z is None else z[:6]


def wrap(d):
    return (d + 180) % 360 - 180
