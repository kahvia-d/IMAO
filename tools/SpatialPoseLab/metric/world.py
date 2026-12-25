"""Metric registration using character coordinates and image-right vectors.
The fit does not use any point of interest. Work in a local east/north/up frame.
"""

from scipy.optimize import least_squares
from scipy.spatial.transform import Rotation
import numpy as np
from build import D, obs, pc
import csv

ORIGIN = np.array([11700.0, -5100.0, 350.0])


def enu(pos):
    return (pos - ORIGIN) * [1, -1, 1]


def sample(model):
    names = []
    centres = []
    axes = []
    for id in sorted(model.reg_image_ids()):
        im = model.images[id]
        assert im.name[1] in "ABC"
        names.append(im.name)
        centres.append(im.projection_center())
        axes.append(im.cam_from_world().rotation.matrix())
    return names, np.array(centres), np.array(axes)


def estimate(names, C, U):
    data = np.stack([obs(n) for n in names])
    h = np.deg2rad(data[:, 5])
    good = (
        (data[:, 4] > 0.80)
        & (abs(data[:, 1] - 11700) < 850)
        & (abs(data[:, 2] + 5100) < 900)
        & (abs(data[:, 3] - 350) < 150)
    )
    ok = good & (data[:, 5] >= 0)
    if good.sum() < 5 or ok.sum() < 4:
        raise ValueError("insufficient position / pan support")
    X = enu(data[:, 1:4]) + [0, 0, 0.6]
    T = np.stack([np.cos(h), -np.sin(h), np.zeros_like(h)], axis=1)
    # Recover the upright frame from the ensemble of horizontal image axes.
    x, _, y = np.linalg.svd(T[ok].T @ U[ok, 0])
    M = x @ np.diag([1, 1, np.linalg.det(x @ y)]) @ y
    fly = names[0][0] == "f"
    off = 1.15 if fly else 0.0
    arm = 6.3 * U[:, 2] + off * U[:, 0]
    Y = X - arm @ M.T
    a, b = np.triu_indices(len(C), 1)
    length = np.linalg.norm(C[a] - C[b], axis=1)
    use = good[a] & good[b] & (length > np.percentile(length, 45))
    scale = np.median(np.linalg.norm(Y[a[use]] - Y[b[use]], axis=1) / length[use])
    trans = np.median((Y - scale * C @ M.T)[good], axis=0)
    theta = np.r_[Rotation.from_matrix(M).as_rotvec(), np.log(scale), trans]

    def unpack(t):
        return Rotation.from_rotvec(t[:3]).as_matrix(), np.exp(t[3]), t[4:]

    def residual(t):
        R, s, b = unpack(t)
        pos = (s * C + arm) @ R.T + b - X
        axes = U[:, 0] @ R.T - T
        return np.r_[pos[good].ravel() / (1.8 if fly else 0.75), axes[ok].ravel() / 0.017]

    for loss in ["soft_l1", "cauchy"]:
        theta = least_squares(residual, theta, loss=loss, f_scale=1.5, max_nfev=120).x
    R, s, b = unpack(theta)
    errors = np.linalg.norm((s * C + arm) @ R.T + b - X, axis=1)
    right = U[:, 0] @ R.T
    dh = np.abs((np.degrees(np.arctan2(-right[:, 1], right[:, 0])) - data[:, 5] + 180) % 360 - 180)
    errors[~good] = np.nan
    dh[~ok] = np.nan
    return R, s, b, errors, dh


def models(root):
    for path in sorted(root.iterdir()):
        if (path / "images.bin").is_file():
            yield path, pc.Reconstruction(path)


def calibrate(root):
    for path, model in models(root):
        names, C, U = sample(model)
        R, s, b, errors, dh = estimate(names, C, U)
        print(
            path,
            round(s, 3),
            len(C),
            "pos/angle p50 p90",
            np.nanpercentile(errors, [50, 90]).round(2),
            np.nanpercentile(dh, [50, 90]).round(2),
        )
        np.savez(path / "metric.npz", R=R, s=s, b=b)
        with (path / "alignment.csv").open("w", newline="") as f:
            w = csv.writer(f)
            w.writerow("name cx cy cz yaw pitch offset_m yaw_error_deg".split())
            for n, c, u, e, t in zip(names, C, U, errors, dh):
                v = R @ u[2]
                w.writerow(
                    [
                        n,
                        *(s * R @ c + b),
                        np.degrees(np.arctan2(v[0], v[1])) % 360,
                        np.degrees(np.arcsin(v[2])),
                        e,
                        t,
                    ]
                )


if __name__ == "__main__":
    for mode in "gf":
        calibrate(D / mode / "sfm")
