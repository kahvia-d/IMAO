"""Separate ground-only ablation with soft observations at query time."""

from bundle import rotations
from frames import np, rows, D, frame_name, feats, csv
from world import enu
from scipy.optimize import least_squares
import sys


def fit(r, q):
    f = int(r[0])
    if r[4] < 8 or q[4] < 0.8 or q[5] < 0:
        return
    R = r[12:21].reshape(3, 3)
    C = r[9:12]
    h = np.arctan2(R[2, 0], R[2, 1])
    p = np.arcsin(R[2, 2])
    dh = (h - np.deg2rad(q[5]) + np.pi) % (2 * np.pi) - np.pi
    if abs(dh) > 0.13 or abs(R[0, 2]) > 0.06 or abs(p) > 1.1:
        return
    focal = r[8]
    mid = enu(q[1:4]) + [0, 0, 0.6]
    m = int(r[2])
    with np.load(D / "g" / "sfm" / str(m) / "adjusted.npz") as a:
        points = dict(zip(a["pid"], a["xyz"]))
    pairs = np.load(D / "associations" / f"bag{m}_{f}.npy")
    xy = feats(frame_name("Q", f, "g"))[0][pairs[:, 0]] + 0.5
    X = np.array([points[j] for j in pairs[:, 1]])

    def err(C, R):
        v = (X - C) @ R.T
        return v[:, :2] / np.maximum(v[:, 2:], 0.1) * focal + [640, 360] - xy

    mask = np.linalg.norm(err(C, R), axis=1) < 3.0
    if mask.sum() < 8 or np.ptp(xy[mask], axis=0).max() < 100:
        return

    # Unknown displacement of the pivot has a tight isotropic prior.
    def decode(z):
        mat = rotations(z[None])[0][0]
        centre = mid + z[2:] - 6.3 * mat[2]
        return centre, mat

    def objective(z):
        pred = err(*decode(z))[mask]
        return np.r_[pred.ravel(), (z[0] - (h - dh)) / 0.012, (z[1] - p) / 0.06, z[2:] / 0.45]

    fit = least_squares(
        objective, np.array([h, p, 0.0, 0.0, 0.0]), loss="soft_l1", f_scale=1.5, max_nfev=32
    )
    pos, mat = decode(fit.x)
    e = np.linalg.norm(err(pos, mat), axis=1)
    good = mask & (e < 3.0)
    if good.sum() < 8 or good.sum() < mask.sum() * 0.65 or np.linalg.norm(fit.x[2:]) > 2.5:
        return
    uv = xy[good] - 0.5
    np.save(D / "associations" / f"reg-{f}-inliers.npy", uv)
    return [
        f,
        "g",
        m,
        len(pairs),
        good.sum(),
        np.median(e[good]),
        *np.ptp(uv, axis=0),
        focal,
        *pos,
        *mat.ravel(),
    ]


def run():
    hud = {int(q[0]): q for q in rows("Q")}
    modes = {
        int(r["frame"]): r["mode"] for r in csv.DictReader((D / "ba.csv").read_text().splitlines())
    }
    with (D / "reg.csv").open("w", newline="") as fp:
        wr = csv.writer(fp)
        wr.writerow((D / "ba.csv").read_text().splitlines()[0].split(","))
        for r in np.genfromtxt(D / "ba.csv", delimiter=",", skip_header=1):
            f = int(r[0])
            if modes[f] != "g":
                continue
            z = fit(r, hud[f])
            wr.writerow(z or [f, "g", -1, 0, 0, *([np.nan] * 16)])
    from evaluate import score

    score("reg")


if __name__ == "__main__":
    run()
