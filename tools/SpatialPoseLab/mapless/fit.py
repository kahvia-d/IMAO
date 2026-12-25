"""Short-window joint fit. Inverse depths live only for one query.
Camera state per observation is yaw, pitch, pivot ENU and log focal.
A point has two free bearing offsets and inverse depth in a frozen local basis.
"""

from windows import np
from scipy.sparse import bsr_matrix
from scipy.linalg import solve


def axes(angles):
    h, p = angles[:, :2].T
    s, c, t, u = np.sin(h), np.cos(h), np.sin(p), np.cos(p)
    o = np.zeros(len(h))
    R = np.array([[c, -s, o], [s * t, c * t, -u], [s * u, c * u, t]]).transpose(2, 0, 1)
    H = np.array([[-s, -c, o], [c * t, -s * t, o], [c * u, -s * u, o]]).transpose(2, 0, 1)
    P = np.array([[o, o, o], [s * u, c * u, t], [-s * t, -c * t, u]]).transpose(2, 0, 1)
    return R, H, P


def mv(a, b):
    return np.einsum("nij,nj->ni", a, b)


def init(tr, cam, arm):
    valid = np.isfinite(tr[:, :, 0])
    active = valid.sum(0) >= 3
    tr = tr[:, active]
    valid = valid[:, active]
    if valid.shape[1] < 15:
        raise ValueError("few tracks")
    # Retain a distributed sample with preference for long tracks.
    if valid.shape[1] > 280:
        weight = valid.sum(0) ** 1.5
        keep = np.random.default_rng(89).choice(
            len(weight), 280, replace=False, p=weight / weight.sum()
        )
        tr = tr[:, keep]
        valid = valid[:, keep]
    i, j = np.nonzero(valid)
    uv = tr[i, j].astype(float) - [639.5, 359.5]
    first = valid.argmax(0)
    ii = np.arange(len(first))
    R = axes(cam)[0]
    basis = R[first]
    diff = (tr[first, ii] - [639.5, 359.5]) / np.exp(cam[first, 5, None])
    d = basis[:, 2] + diff[:, 0, None] * basis[:, 0] + diff[:, 1, None] * basis[:, 1]
    orig = cam[first, 2:5] - mv(basis.transpose(0, 2, 1), arm[first])
    pts = np.zeros((len(first), 3))
    bundle = (i, j, uv, d, basis[:, :2], orig, arm)
    # Linear initialization using the rays through all past observations.
    a = mv(R[i], d[j])
    b = mv(R[i], orig[j] - cam[i, 2:5]) + arm[i]
    unit = uv / np.exp(cam[i, 5, None])
    x = a[:, :2] - unit * a[:, 2:]
    y = b[:, :2] - unit * b[:, 2:]
    num = -np.bincount(j, weights=(x * y).sum(1))
    den = np.bincount(j, weights=(y * y).sum(1))
    pts[:, 2] = np.clip((num + 0.015) / (den + 2), 0.0005, 0.04)
    return pts, bundle


def residual(cam, pts, data, jac=False):
    i, j, uv, d, basis, orig, arm = data
    R, H, P = axes(cam)
    bearing = d + np.einsum("ni,nij->nj", pts[:, :2], basis)
    depth = pts[j, 2, None]
    delta = orig[j] - cam[i, 2:5]
    V = bearing[j] + delta * depth
    q = mv(R[i], V) + arm[i] * depth
    z = q[:, 2]
    norm = q[:, :2] / np.maximum(q[:, 2:], 0.12)
    fz = np.exp(cam[i, 5, None]) / np.maximum(q[:, 2:], 0.12)
    pred = fz * q[:, :2]
    e = pred - uv
    if not jac:
        return e, z

    def deriv(A):
        return (A[:, :2] - norm[:, :, None] * A[:, 2:]) * fz[:, :, None]

    rot = np.stack((mv(H[i], V), mv(P[i], V)), 2)
    c = np.concatenate(
        [deriv(np.concatenate([rot, -R[i] * depth[:, :, None]], 2)), pred[:, :, None]], 2
    )
    dx = np.einsum("nij,nkj->nik", R[i], basis[j])
    a = deriv(np.concatenate([dx, (mv(R[i], delta) + arm[i])[:, :, None]], 2))
    return e, z, c, a


def normal(cam, pts, data, prior, sigma, scale):
    e, z, c, a = residual(cam, pts, data, True)
    i, j = data[:2]
    w = 1 / (1 + (e * e).sum(1) / scale**2)
    w[z < 0.12] = 0
    nc = cam.size
    nx = pts.size

    # Block diagonal camera and point terms, one 6 by 3 block per observation.
    def accum(idx, l, r):
        v = np.einsum("nij,nik,n->njk", l, r, w)
        out = np.zeros((idx.max() + 1, *v.shape[1:]))
        np.add.at(out, idx, v)
        return out

    A = np.zeros((len(cam), 6, 6))
    parts = accum(i, c, c)
    A[: len(parts)] = parts
    A[:, range(6), range(6)] += 1 / sigma**2
    H = accum(j, a, a)
    H[:, 2, 2] += 1 / 0.08**2
    mixed = np.einsum("nij,nik,n->njk", c, a, w)
    indices = np.searchsorted(i, np.arange(len(cam) + 1))
    B = bsr_matrix((mixed, j.astype(np.int32), indices.astype(np.int32)), shape=(nc, nx)).tocsr()
    wa = e * w[:, None]
    g = (cam - prior) / sigma**2
    np.add.at(g, i, np.einsum("nji,nj->ni", c, wa))
    v = np.zeros_like(pts)
    v[:, 2] = pts[:, 2] / 0.08**2
    np.add.at(v, j, np.einsum("nji,nj->ni", a, wa))
    return A, B, H, g.ravel(), v.ravel()


def solve_blocks(system, damping):
    A, B, H, g, v = system
    T = H.copy()
    T[:, range(3), range(3)] *= 1 + damping
    T[:, range(3), range(3)] += 1e-7
    n = len(T)
    inv = bsr_matrix((np.linalg.inv(T), np.arange(n), np.arange(n + 1)), shape=(3 * n, 3 * n))
    Y = (B @ inv).tocsr()
    S = -(Y @ B.T).toarray()
    ix = np.arange(len(A))[:, None] * 6 + np.arange(6)
    S[ix[:, :, None], ix[:, None, :]] += A
    S[np.diag_indices_from(S)] += damping * A.diagonal(axis1=1, axis2=2).ravel()
    dc = solve(S, Y @ v - g, assume_a="pos", check_finite=False)
    dx = -inv @ (v + B.T @ dc)
    return dc.reshape(-1, 6), dx.reshape(-1, 3), S


def optimize(tr, cam, arm, sigma):
    prior = cam.copy()
    pts, data = init(tr, cam, arm)

    def loss(c, p, scale):
        r, z = residual(c, p, data)
        return (
            (scale**2 * np.log1p((r * r).sum(1) / scale**2)).sum()
            + np.sum(((c - prior) / sigma) ** 2)
            + np.sum((p[:, 2] / 0.08) ** 2)
            + np.sum(z < 0.12) * 100
        )

    lm = 0.0001
    for scale, steps in [(8, 6), (2, 5), (0.85, 5)]:
        cost = loss(cam, pts, scale)
        for _ in range(steps):
            sys = normal(cam, pts, data, prior, sigma, scale)
            ok = False
            for trial in range(7):
                dc, dx, _ = solve_blocks(sys, lm)
                c = cam + dc
                p = pts + dx
                p[:, 2] = np.clip(p[:, 2], 0, 0.35)
                if np.max(abs(c[:, 5] - prior[:, 5])) < 0.22:
                    val = loss(c, p, scale)
                    if val < cost:
                        diff = cost - val
                        cost = val
                        cam = c
                        pts = p
                        lm = max(1e-8, lm * 0.25)
                        ok = True
                        break
                lm *= 6
            if not ok or diff < 1e-5 * cost:
                break
    _, _, S = solve_blocks(normal(cam, pts, data, prior, sigma, 0.85), 1e-10)
    sd = np.degrees(np.sqrt(np.linalg.inv(S)[1, 1]))
    err, z = residual(cam, pts, data)
    i, j, uv = data[:3]
    good = (np.linalg.norm(err, axis=1) < 2) & (z > 0.12)
    active = good & (i == 0) & (np.bincount(j[good], minlength=len(pts))[j] >= 3)
    span = np.ptp(uv[active], axis=0) if active.sum() else [0, 0]
    return cam, sd, active.sum(), span, uv[active] + [639.5, 359.5]
