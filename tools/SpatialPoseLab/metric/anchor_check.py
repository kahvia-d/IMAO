"""Diagnostic only. With poses frozen, triangulate the target in the flight submap
from older B/C labels, then score on Q. Never used for mapping or pose recovery.
"""

from frames import D, OUT, gray, np, csv, encode, frame_name, feats
from study import read
from lab import GOAL
from localize import database, associate, solve
from world import enu
from scipy.optimize import least_squares


def old_rays():
    _, X, refs = next(database(D / "f" / "sfm", True))
    records = []
    with (OUT / "flight-body.csv").open() as fd:
        for r in csv.DictReader(fd):
            k = r["key"]
            if k == "Q":
                continue
            assert k in "BC"
            t = int(r["frame"])
            name = frame_name(k, t, "f")
            encode(name, gray(k, t))
            xy, desc = feats(name)
            pairs = associate(desc, refs)
            pose = solve(pairs, xy, X, "f", False)
            if not pose:
                continue
            _, C, R, f, m, e, spread = pose
            if m.sum() < 10 or spread[0] < 180 or spread[1] < 60 or abs(R[0, 2]) > 0.07:
                continue
            records.append([k, t, m.sum(), float(r["x"]), float(r["y"]), f, *C, *R.ravel()])
    with (D / "old-rays.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("key frame n x y focal cx cy cz r00 r01 r02 r10 r11 r12 r20 r21 r22".split())
        w.writerows(records)


def project(p, row):
    K = float(row["focal"])
    C = np.array([float(row[k]) for k in ("cx", "cy", "cz")])
    R = np.array([float(row[f"r{i}{j}"]) for i in range(3) for j in range(3)]).reshape(3, 3)
    h = R @ (p - C)
    if h[2] <= 0:
        raise ValueError("target behind camera")
    return [1280, 720] + 2 * K * h[:2] / h[2]


def fit(keys="BC"):
    rays = [r for r in read("old-rays") if r["key"] in keys]
    assert all(r["key"] in "BC" for r in rays)
    assert len(rays) >= 3

    def err(p):
        return np.array([project(p, r) - [float(r["x"]), float(r["y"])] for r in rays])

    start = enu(GOAL)
    sol = least_squares(lambda p: err(p).ravel(), start, loss="soft_l1", f_scale=10.0)
    if not sol.success:
        raise RuntimeError(sol.message)
    end = sol.x
    print(
        "old rays",
        len(rays),
        "from",
        set(r["key"] for r in rays),
        "delta",
        np.round(end - start, 3),
        "jac cond",
        round(np.linalg.cond(sol.jac), 1),
    )
    print(
        "old P50,90",
        np.round([np.percentile(np.linalg.norm(err(x), axis=1), [50, 90]) for x in (start, end)], 1),
    )
    return start, end


def run():
    a, b = fit()
    _, c = fit("C")
    data = []
    for seq in (False, True):
        key = "ba-sequence" if seq else "ba"
        truth = (
            {r["frame"]: r for r in read("ba-sweep-score") if r["method"] == "ba-chain" and int(r["n"])}
            if seq
            else {r["frame"]: r for r in read("score-ba") if int(r["accepted"])}
        )
        for row in read(key):
            t = row["frame"]
            if t not in truth or (seq and row["method"] != "ba-chain"):
                continue
            r = truth[t]
            tag = (
                ("turn" if int(t) > 10000 else "approach")
                if seq
                else ("single" if row["mode"] == "f" else "transfer")
            )
            body = [float(r["bodyX"]), float(r["bodyY"])]
            before, after = [project(p, row) for p in [a, b]]
            data.append(
                [
                    tag,
                    int(t),
                    *after,
                    np.linalg.norm(before - body),
                    np.linalg.norm(after - body),
                    np.linalg.norm(project(c, row) - body),
                ]
            )
    for tag in ("turn", "approach", "single", "transfer"):
        v = [r[-3:] for r in data if r[0] == tag]
        print(tag, len(v), np.round(np.percentile(v, [50, 90, 100], axis=0), 1))
    with (D / "anchor-check.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("group frame x y original shifted only_C".split())
        w.writerows(data)


if __name__ == "__main__":
    import sys

    if "--refit-rays" in sys.argv:
        old_rays()
    run()
