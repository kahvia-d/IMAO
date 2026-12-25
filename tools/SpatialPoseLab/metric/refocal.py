"""On identical optical-flow inliers jointly refit pose and focal, without using labels.
The second part compares screen stability against a fixed diagnostic cutoff.
"""

from frames import D, cv, np, csv
from lab import GOAL
from study import read
from world import enu
from scipy.optimize import least_squares


def run():
    ar = np.load(D / "f/sfm/0/adjusted.npz")
    points = dict(zip(ar["pid"], ar["xyz"]))
    scored = {int(r["frame"]): r for r in read("ba-sweep-score") if r["method"] == "ba-chain"}
    out = []
    for r in read("ba-sequence"):
        if r["method"] != "ba-chain" or not int(r["count"]):
            continue
        t = int(r["frame"])
        ids = np.load(D / "associations" / f"ba-chain-{t}-ids.npy")
        uv = np.load(D / "associations" / f"ba-chain-{t}-inliers.npy") + 0.5
        X = np.array([points[k] for k in ids])
        K = float(r["focal"])
        C = np.array([float(r[k]) for k in ("cx", "cy", "cz")])
        R = np.array([float(r[f"r{i}{j}"]) for i in range(3) for j in range(3)]).reshape(3, 3)
        base = np.r_[cv.Rodrigues(R)[0].ravel(), C, K]

        def proj(q, Y):
            p = (Y - q[3:6]) @ cv.Rodrigues(q[:3])[0].T
            return [640, 360] + q[-1] * p[..., :2] / p[..., 2:]

        opt = least_squares(lambda q: (proj(q, X) - uv).ravel(), base, loss="soft_l1", f_scale=1).x
        ref = np.array([float(scored[t][k]) for k in ["bodyX", "bodyY"]])
        e0, e1 = [2 * proj(p, enu(GOAL)) - ref for p in (base, opt)]
        if not np.isfinite(opt).all():
            raise RuntimeError(t)
        out.append([t, K, opt[-1], *(e1 + ref), *[np.linalg.norm(z) for z in (e0, e1)]])
    for s in [0, 1]:
        a = np.array([r[-2:] for r in out if int(r[0] > 10000) == s])
        print(np.round(np.percentile(a, [50, 90, 100], axis=0), 1))
    with (D / "refocal.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("frame old_focal new_focal x y original refined".split())
        w.writerows(out)


def screen():
    for tag in ["single", "tracked"]:
        if tag == "single":
            err = {r["frame"]: float(r["pnp_error"]) for r in read("score-ba") if int(r["accepted"])}
        else:
            err = {
                r["frame"]: float(r["error"])
                for r in read("ba-sweep-score")
                if r["method"] == "ba-chain" and int(r["n"])
            }
        q = read("sensitivity" if tag == "single" else "sequence-sensitivity")
        assert set(err) == {r["frame"] for r in q}
        for group in ("near", "flight") if tag == "single" else ("approach", "turn"):
            part = [
                r
                for r in q
                if (r["mode"] == "g" if tag == "single" else int(r["frame"]) < 10000)
                == (group in ("near", "approach"))
            ]
            for cutoff in [5, 15, 30, 60, np.inf]:
                x = [err[r["frame"]] for r in part if float(r["screen90"]) <= cutoff]
                print(
                    group,
                    cutoff,
                    len(x),
                    "over 50",
                    sum(v > 50 for v in x),
                    "p50/90",
                    np.round(np.percentile(x, [50, 90]), 1) if x else "-",
                )


if __name__ == "__main__":
    run()
    screen()
