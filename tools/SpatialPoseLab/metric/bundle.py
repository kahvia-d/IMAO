"""Metric bundle adjustment: use old HUD samples as soft priors, never a target.
Fit per-camera yaw, pitch, centre and log focal length, plus the points.
Camera projection is in the COLMAP pixel-centre convention.
"""

from world import D, pc, np, enu, sample, obs, models
from scipy import sparse as sp
from scipy.linalg import solve


def schur(h, g, n):
    """Eliminate 3x3 block-diagonal landmark equations before solving camera poses."""
    A = h[:n, :n].toarray()
    B = h[:n, n:].tocsr()
    H = h[n:, n:].tobsr(blocksize=(3, 3))
    assert np.array_equal(H.indices, np.arange(H.shape[0] // 3))
    inv = sp.bsr_matrix((np.linalg.inv(H.data), H.indices, H.indptr), shape=H.shape)
    Y = B @ inv
    dc = solve(A - (Y @ B.T).toarray(), Y @ g[n:] - g[:n], assume_a="pos")
    return np.r_[dc, -(inv @ (g[n:] + B.T @ dc))]


from pathlib import Path
import sys


def rotations(angles):
    h, p = angles[:, :2].T
    s, c, t, u = np.sin(h), np.cos(h), np.sin(p), np.cos(p)
    o = np.zeros_like(s)
    R = np.array([[c, -s, o], [s * t, c * t, -u], [s * u, c * u, t]]).transpose(2, 0, 1)
    H = np.array([[-s, -c, o], [c * t, -s * t, o], [c * u, -s * u, o]]).transpose(2, 0, 1)
    P = np.array([[o, o, o], [s * u, c * u, t], [-s * t, -c * t, u]]).transpose(2, 0, 1)
    return R, H, P


def track_data(model, ids, sim):
    xyz = []
    pid = []
    ix = []
    uv = []
    for j, pt in model.points3D.items():
        if pt.track.length() < 3 or pt.error > 2:
            continue
        for t in pt.track.elements:
            ix.append((ids[t.image_id], len(pid)))
            uv.append(model.images[t.image_id].points2D[t.point2D_idx].xy)
        xyz.append(pt.xyz)
        pid.append(j)
    X = sim["s"] * np.array(xyz) @ sim["R"].T + sim["b"]
    return np.array(pid), X, np.array(ix).T, np.array(uv)


def init(names, C, U, sim):
    aims = U[:, 2] @ sim["R"].T
    h = np.arctan2(aims[:, 0], aims[:, 1])
    p = np.arcsin(aims[:, 2])
    data = np.array([obs(n) for n in names])
    good = (
        (data[:, 4] > 0.8)
        & (abs(data[:, 1] - 11700) < 850)
        & (abs(data[:, 2] + 5100) < 900)
        & (abs(data[:, 3] - 350) < 150)
    )
    dh = (np.deg2rad(data[:, 5]) - h + np.pi) % (2 * np.pi) - np.pi
    angle = (data[:, 5] >= 0) & (abs(dh) < 0.26)
    h0 = h + np.where(angle, dh, 0.0)
    mapped = sim["s"] * C @ sim["R"].T + sim["b"]
    fly = names[0][0] == "f"
    speed = []
    for name, d in zip(names, data):
        window = (np.abs(data[:, 0] - d[0]) <= 50) & np.array([n[1] == name[1] for n in names]) & good
        q = data[window]
        speed.append(
            np.median(np.linalg.norm(np.diff(q[:, 1:4], axis=0), axis=1) * 60 / np.diff(q[:, 0]))
            if len(q) > 1
            else 26
        )
    boost = (np.array(speed) > 29) & fly
    off = np.where(boost, 0, 1.15 if fly else 0.0)
    arm = np.stack([off, np.zeros(len(C)), np.full(len(C), 6.3)], axis=1)
    lf = np.log(640 / np.tan(np.radians(np.where(boost, 94, 86 if fly else 74) / 2)))
    param = np.column_stack((h, p, mapped, lf))
    pivot = enu(data[:, 1:4]) + [0, 0, 0.6]
    prior = np.column_stack((h0, p, pivot, lf))
    sigma = np.empty_like(param)
    sigma[:, 0] = np.deg2rad(np.where(angle, 1.0, 7.0))
    sigma[:, 1] = np.deg2rad(4.0)
    sigma[:, 2:5] = np.where(good[:, None], 0.72 if fly else 0.53, 1.0e5)
    sigma[:, 5] = 0.035 if fly else 0.015
    return param, prior, sigma, arm


def geometry(cam, X, idx, uv, derivatives=False):
    i, j = idx
    R, H, P = rotations(cam)
    dv = X[j] - cam[i, 2:5]
    v = np.einsum("ijk,ik->ij", R[i], dv)
    dep = v[:, 2]
    k = np.exp(cam[i, 5]) / np.maximum(dep, 0.01)
    du = k[:, None] * v[:, :2]
    residual = du + [640, 360] - uv
    if not derivatives:
        return residual, dep
    A = np.zeros((len(i), 2, 3))
    A[:, 0, 0] = k
    A[:, 1, 1] = k
    A[:, :, 2] = -du / np.maximum(dep[:, None], 0.01)
    G = A @ R[i]
    J = np.empty((len(i), 2, 9))
    for n, dR in enumerate([H, P]):
        J[:, :, n] = np.einsum("ijk,ik->ij", A @ dR[i], dv)
    J[:, :, 2:5] = -G
    J[:, :, 5] = du
    J[:, :, 6:] = G
    return residual, dep, J


def priors(cam, centre, sigma, arm):
    R, H, P = rotations(cam)
    y = cam - centre
    y[:, 2:5] += np.einsum("nji,nj->ni", R, arm)
    jac = np.tile(np.eye(6), (len(cam), 1, 1))
    for i, dR in enumerate([H, P]):
        jac[:, 2:5, i] = np.einsum("nji,nj->ni", dR, arm)
    return y / sigma, jac / sigma[:, :, None]


def optimize(cam, X, idx, uv, centre, sigma, arm):
    i, j = idx
    N = cam.size + X.size
    cols = np.column_stack((6 * i[:, None] + np.arange(6), cam.size + 3 * j[:, None] + np.arange(3)))
    c1 = np.repeat(cols, 2, axis=0).ravel()
    c2 = np.tile(np.arange(cam.size).reshape(-1, 6), (1, 6)).ravel()
    ind = np.r_[c1, c2].astype(np.int32)
    ptr = np.r_[np.arange(0, len(c1), 9), len(c1) + np.arange(0, len(c2) + 1, 6)].astype(np.int32)

    def loss(cam, X, bound, prior_weight):
        err, z = geometry(cam, X, idx, uv)
        pr, _ = priors(cam, centre, sigma, arm)
        return bound**2 * np.log1p((err**2).sum(1) / bound**2).sum() + prior_weight * np.sum(
            18 * (np.sqrt(1 + (pr / 3) ** 2) - 1)
        )

    # Gradually tighten both photometric-track residuals and camera priors.
    for bound, pw in [(6.0, 5.0), (2.0, 3.0), (1.25, 2.0)]:
        damping = 1.0e-4
        cost = loss(cam, X, bound, pw)
        for it in range(16):
            e, z, J = geometry(cam, X, idx, uv, True)
            pr, G = priors(cam, centre, sigma, arm)
            wt = (1 + np.sum(e * e, axis=1) / bound**2) ** (-0.5)
            wp = pw**0.5 * (1 + (pr / 3) ** 2) ** (-0.25)
            b = np.r_[(e * wt[:, None]).ravel(), (pr * wp).ravel()]
            a = np.r_[(J * wt[:, None, None]).ravel(), (G * wp[:, :, None]).ravel()]
            T = sp.csr_matrix((a, ind, ptr), shape=(len(b), N))
            h = (T.T @ T).tocsc()
            g = T.T @ b
            diag = np.maximum(h.diagonal(), 1.0e-6)
            ok = False
            for trial in range(6):
                step = schur(h + sp.diags(diag * damping, format="csc"), g, cam.size)
                nxt = cam + step[: cam.size].reshape(cam.shape)
                pts = X + step[cam.size :].reshape(X.shape)
                if np.max(np.abs(nxt[:, 5] - centre[:, 5])) < 0.35:
                    val = loss(nxt, pts, bound, pw)
                    if val < cost:
                        decay = 1 - val / cost
                        cam, X, cost = nxt, pts, val
                        damping = max(1.0e-8, damping * 0.25)
                        ok = True
                        break
                damping *= 8
            if not ok or decay < 1.0e-6:
                break
    return cam, X


def adjust(path, m):
    sim = np.load(path / "metric.npz")
    if sim["s"] < 0.001:
        return
    ids = {v: i for i, v in enumerate(sorted(m.reg_image_ids()))}
    names, C, U = sample(m)
    cam, centre, sigma, arm = init(names, C, U, sim)
    pid, X, idx, uv = track_data(m, ids, sim)
    cam, X = optimize(cam, X, idx, uv, centre, sigma, arm)
    e, z = geometry(cam, X, idx, uv)
    err = np.linalg.norm(e, axis=1)
    valid = (err < 2.5) & (z > 2)
    keep = np.bincount(idx[1, valid], minlength=len(pid)) >= 3
    pr, _ = priors(cam, centre, sigma, arm)
    de = np.linalg.norm((pr * sigma)[:, 2:5], axis=1)
    print(
        path,
        "N",
        len(X),
        keep.sum(),
        "reproj",
        np.percentile(err, [50, 90]).round(2),
        "centre",
        np.percentile(de[sigma[:, 2] < 10], [50, 90]).round(2),
        "focal",
        np.percentile(np.exp(cam[:, 5]), [10, 50, 90]).round(1),
        flush=True,
    )
    np.savez(path / "adjusted.npz", pid=pid[keep], xyz=X[keep], cam=cam, names=names)


if __name__ == "__main__":
    for mode in sys.argv[1:] or "gf":
        for path, m in models(D / mode / "sfm"):
            adjust(path, m)
