"""Numerical and data-isolation checks for the offline prototype."""

from fit import axes, init, residual, mv, np, normal, solve_blocks, optimize
from windows import file, samples, extra, read, D


def synthetic():
    rng = np.random.default_rng(3)
    n = 13
    a = np.linspace(0.0, 1.0, n)
    cam = np.column_stack(
        (a * 0.52, -0.38 + 0.11 * a, a * 11, a * 23, 2 - a * 3, np.full(n, np.log(688.0)))
    )
    arm = np.tile([1.15, 0.0, 6.3], (n, 1))
    sigma = np.tile([0.012, 0.27, 0.48, 0.48, 0.48, 0.00001], (n, 1))
    X = rng.uniform([-27, 59, -35], [36, 169, -1], (170, 3))
    R = axes(cam)[0]
    v = np.einsum("ijk,ilk->ilj", R, X[None] - cam[:, None, 2:5]) + arm[:, None]
    tr = v[:, :, :2] / v[:, :, 2:] * 688 + [639.5, 359.5]
    pts, data = init(tr, cam, arm)
    i, j = data[:2]
    c = cam.copy()
    c[:, 1] += 0.09
    e, _, A, B = residual(c, pts, data, True)
    ds = rng.normal(size=cam.shape)
    dx = rng.normal(size=pts.shape) * 0.05
    eps = 1e-6
    fd = (
        residual(c + ds * eps, pts + dx * eps, data)[0]
        - residual(c - ds * eps, pts - dx * eps, data)[0]
    ) / (2 * eps)
    err = np.max(np.abs(fd - (mv(A, ds[i]) + mv(B, dx[j]))))
    assert err < 1e-4, err
    est = optimize(tr, c, arm, sigma)[0]
    angle = abs(np.degrees(est[0, 1] - cam[0, 1]))
    print("Jacobian max abs error", err, "synthetic error degrees", angle)
    assert angle < 0.35
    # Two identical rendered windows with very different absolute pitch assumptions.
    c = np.repeat(cam[:1], n, axis=0)
    y = np.repeat(tr[:1], n, axis=0)
    fits = []
    for p in [-0.38, -0.08]:
        c[:, 1] = p
        result = optimize(y, c, arm, sigma)
        fits.append(result[0][0, 1])
    assert abs(fits[0] - fits[1]) > 0.28
    print("static inputs still depend on prior, degrees", np.degrees(fits))


def timing():
    jobs = list(dict.fromkeys(samples() + extra()))
    assert len(jobs) == 134
    for k, t, m in jobs:
        with np.load(file(k, t)) as ar:
            assert list(ar["times"]) == list(range(t, t - 121, -6))
            assert len(ar["tr"]) == 21
    print("Checked", len(jobs), "independent endpoints")


if __name__ == "__main__":
    synthetic()
    timing()
