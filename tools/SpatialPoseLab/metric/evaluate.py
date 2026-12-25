"""Holdout frame scoring. Body labels, target and query HUD first enter here."""

from frames import D, rows, np, csv, OUT
from world import enu
from lab import GOAL
from score import project
import sys


def labels():
    lookup = {}
    for name in ["paired-Q-ABC", "paired-flight"]:
        with (OUT / (name + ".csv")).open() as fp:
            for q in csv.DictReader(fp):
                if q.get("clip", "Q") != "Q":
                    continue

                def point(key):
                    return np.array([float(q[key + t]) for t in "XY"])

                lookup[int(float(q["frame"]))] = [point(s) for s in ("body", "live", "pred")]
    return lookup


def score(tag, verbose=False):
    ref = labels()
    hud = {int(x[0]): x for x in rows("Q")}
    result = []
    with (D / (tag + ".csv")).open() as fp:
        for r in csv.DictReader(fp):
            f = int(r["frame"])
            n = int(r["n"])
            mode = r["mode"]

            def vals(fields):
                return np.array([float(r[v]) for v in fields])

            C = vals(["cx", "cy", "cz"])
            R = vals([f"r{i}{j}" for i in range(3) for j in range(3)]).reshape(3, 3)
            w, h, focal = vals(["w", "h", "focal"])
            obs = hud[f]
            P = enu(obs[1:4])
            true, live, trial = ref[f]
            tilt = np.degrees(np.arcsin(R[2, 2]))
            yaw = np.degrees(np.arctan2(R[2, 0], R[2, 1])) % 360
            roll = np.degrees(np.arcsin(R[0, 2]))
            dyaw = abs((obs[5] - yaw + 180) % 360 - 180) if obs[5] >= 0 else np.nan
            right = 1.15 if mode == "f" and focal > 638 else 0
            delta = C + 6.3 * R[2] + right * R[0] - [0, 0, 0.6] - P
            dist = np.linalg.norm(delta)
            goal = R @ (enu(GOAL) - C)
            pred = [1280, 720] + 2 * focal * goal[:2] / goal[2] if goal[2] > 0 else np.full(2, np.nan)
            alt = (
                project(obs[1:4], obs[5], tilt, focal, right)
                if obs[4] >= 0.8 and obs[5] >= 0
                else np.full(2, np.nan)
            )
            ok = n >= 10 and w >= 180 and h >= 60 and abs(roll) < 4 and abs(tilt) < 50 and goal[2] > 0
            if n:
                pts = np.load(D / "associations" / f"{tag}-{f}-inliers.npy") * 2
                near = (np.linalg.norm(pts - true, axis=1) < 90).sum()
            else:
                near = 0
            diffs = [np.linalg.norm(v - true) for v in [live, trial, pred, alt]]
            if verbose and (n or mode == "f"):
                print(
                    "%5.1f %s%s %3s %3d %3.0f %4.1f %4.1f %4.1f %5.1f"
                    % (f / 60, mode, r["map"], r["pairs"], n, focal, dyaw, roll, tilt, dist),
                    np.round(diffs),
                    near,
                    "+" if ok else "",
                )
            result.append(
                [
                    f,
                    mode,
                    r["map"],
                    int(ok),
                    n,
                    near,
                    roll,
                    tilt,
                    yaw,
                    dyaw,
                    dist,
                    focal,
                    *true,
                    *live,
                    *trial,
                    *pred,
                    *alt,
                    *diffs,
                ]
            )
    with (D / f"score-{tag}.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(
            "frame mode model accepted n near roll pitch yaw yaw_diff player_delta focal bodyX bodyY liveX liveY priorX priorY pnpX pnpY hudX hudY live_error prior_error pnp_error hud_error".split()
        )
        w.writerows(result)
    for mode in "gf":
        a = np.array([r[2:] for r in result if r[1] == mode], float)
        if not len(a):
            continue
        sel = a[a[:, 1] > 0]
        print(tag, mode, len(sel), "/", len(a), "inliers near target", sel[:, 3].sum())
        if len(sel):
            print(
                "p50/90 for yaw, pos, live, prior, pnp, hud",
                np.round(np.nanpercentile(sel[:, [7, 8, -4, -3, -2, -1]], [50, 90], axis=0), 1),
            )


if __name__ == "__main__":
    for tag in sys.argv[1:] or ["raw", "raw_free"]:
        score(tag)
