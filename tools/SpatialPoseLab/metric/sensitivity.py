"""Post hoc stability and landmark depths on the same accepted blind poses.
Labels and target do not participate in pose refits. Full-fit seed makes this a local sensitivity check.
"""

from study import read, D, np, csv
from frames import cv, feats, frame_name
from world import enu
from lab import GOAL


def project(P, R, C, f):
    y = (P - C) @ R.T
    return y[..., :2] / y[..., 2:] * f + [640, 360]


def stability(X, uv, K, C, R):
    z = np.linalg.norm(X - C, axis=1)
    target = enu(GOAL)
    d = np.linalg.norm(target - C)
    cam = np.array([[K, 0, 640.0], [0, K, 360.0], [0, 0, 1.0]])
    rng = np.random.default_rng(57)
    pixel = []
    deviation = []
    pitch = []
    for _ in range(40):
        ind = rng.choice(len(X), size=max(7, int(len(X) * 0.75)), replace=False)
        rot, trans = cv.solvePnPRefineLM(
            X[ind], uv[ind], cam, None, cv.Rodrigues(R)[0], (-R @ C).reshape(3, 1)
        )
        B = cv.Rodrigues(rot)[0]
        c = -B.T @ trans[:, 0]
        deviation.append(np.linalg.norm(c - C))
        pitch.append(abs(np.degrees(np.arcsin(B[2, 2]) - np.arcsin(R[2, 2]))))
        pixel.append(2 * np.linalg.norm(project(target, B, c, K) - project(target, R, C, K)))
    return [
        *np.percentile(z, [10, 50, 90]),
        d,
        np.median(z) / d,
        np.percentile(deviation, 90),
        np.percentile(pixel, 90),
        np.percentile(pitch, 90),
    ]


def run(sequence=False):
    poses = {
        int(r["frame"]): r
        for r in read("ba-sequence" if sequence else "ba")
        if not sequence or r["method"] == "ba-chain"
    }
    out = []
    for row in read("ba-sweep-score" if sequence else "score-ba"):
        if sequence:
            if row["method"] != "ba-chain" or not int(row["n"]):
                continue
        elif int(row["accepted"]) == 0:
            continue
        t = int(row["frame"])
        r = poses[t]
        mode = "f" if sequence else r["mode"]
        idx = "0" if sequence else r["map"]
        K = float(r["focal"])
        C = np.array([float(r[k]) for k in ("cx", "cy", "cz")])
        R = np.array([float(r[f"r{i}{j}"]) for i in range(3) for j in range(3)]).reshape(3, 3)
        if sequence:
            b = np.load(D / "associations" / f"ba-chain-{t}-ids.npy")
            uv = np.load(D / "associations" / f"ba-chain-{t}-inliers.npy") + 0.5
        else:
            a, b = np.load(D / "associations" / f"ba{mode}{idx}_{t}.npy").T
            uv = feats(frame_name("Q", t, mode))[0][a] + 0.5
        with np.load(D / mode / "sfm" / idx / "adjusted.npz") as db:
            points = dict(zip(db["pid"], db["xyz"]))
        X = np.array([points[k] for k in b])
        keep = (np.linalg.norm(project(X, R, C, K) - uv, axis=1) < 3) & (((X - C) @ R[2]) > 0)
        X = X[keep]
        uv = uv[keep].astype(float)
        assert len(X) == int(row["n"])
        out.append([t, mode, len(X), *stability(X, uv, K, C, R)])
    with (D / ("sequence-sensitivity.csv" if sequence else "sensitivity.csv")).open(
        "w", newline=""
    ) as file:
        w = csv.writer(file)
        w.writerow(
            "frame mode n range10 range50 range90 target_range ratio position90 screen90 pitch90".split()
        )
        w.writerows(out)
    for mode in "f" if sequence else "gf":
        q = np.array([x[2:] for x in out if x[1] == mode])
        print(mode, "median,90", np.round(np.percentile(q, [50, 90], axis=0), 2))
    for r in out:
        if r[0] in (16560, 16680, 14862, 4728, 4620):
            print(r[0], np.round(r[2:], 2))


if __name__ == "__main__":
    import sys

    run("--sequence" in sys.argv)
