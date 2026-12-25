"""Ablation with identical landmark evidence. Keep HUD position, replace orientation."""

from frames import rows, D, np, csv
from study import read, paired
from lab import GOAL
from world import enu


def run():
    sensors = {int(r[0]): r for r in rows("Q")}
    recs = {int(r["frame"]): r for r in read("ba")}
    data = []
    for r in read("score-ba"):
        f = int(r["frame"])
        if not int(r["accepted"]):
            continue
        src = recs[f]
        obs = sensors[f]
        mat = np.array([float(src[f"r{i}{j}"]) for i in range(3) for j in range(3)]).reshape(3, 3)
        c = np.array([float(src[k]) for k in ["cx", "cy", "cz"]])
        focal = float(src["focal"])
        pos = enu(obs[1:4]) + [0, 0, 0.6]
        off = 1.15 if r["mode"] == "f" and focal > 638 else 0.0
        truth = np.array([float(r["bodyX"]), float(r["bodyY"])])
        # Unreliable OCR stays missing in this branch; the blind pose still counts.
        if obs[4] < 0.8 or not 200 < obs[3] < 550:
            continue
        C = pos - 6.3 * mat[2] - off * mat[0]
        v = mat @ (enu(GOAL) - C)
        screen = [1280, 720] + 2 * focal * v[:2] / v[2]
        data.append(
            [
                f,
                r["mode"],
                *screen,
                float(r["pnp_error"]),
                float(r["hud_error"]),
                np.linalg.norm(screen - truth),
                float(r["prior_error"]),
            ]
        )
    with (D / "orientation.csv").open("w", newline="") as file:
        w = csv.writer(file)
        w.writerow("frame mode x y full_pose pitch_only orientation prior".split())
        w.writerows(data)
    for m in "gf":
        a = np.array([r[-4:] for r in data if r[1] == m])
        print(m, len(a), np.round(np.nanpercentile(a, [50, 90], axis=0), 1))
        if m == "g":
            for r in data:
                if r[0] in [16560, 16680, 6840, 15960, 16200]:
                    print(r[0], np.round(r[2:], 1))


if __name__ == "__main__":
    run()
