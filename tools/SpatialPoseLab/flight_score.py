from score import project
from lab import np, OUT, rows
from rotation import basis
import csv


def run():
    maps = {k: {int(r[0]): r for r in rows(k)} for k in "CBQ"}
    live = {k: {int(r[0]): r[:4] for r in rows("live-" + k if k != "Q" else "overlay")} for k in "CBQ"}
    data = []
    with (OUT / "flight-body.csv").open() as gt, (OUT / "epipolar.csv").open() as pred:
        for g, v in zip(csv.DictReader(gt), csv.DictReader(pred), strict=True):
            k, f = g["key"], int(g["frame"])
            assert v["key"] == k and int(v["frame"]) == f
            X = np.array([float(g["x"]), float(g["y"])])
            _, c, x, y = live[k][f]
            A = np.array([x, y + 28]) if c >= 0.51 else np.full(2, np.nan)
            p, h, angle, offset = map(float, [v["pitch"], v["yaw"], v["angle"], v["offset"]])
            U = V = np.full(2, np.nan)
            s = maps[k]
            if np.isfinite(h + offset):
                focal = 640 / np.tan(np.deg2rad(0.5 * angle))
                pos = s[f][1:4]
                U = project(pos, h, p, focal, offset)
                # Matched inputs, substituting only the estimated pitch.
                delta = pos - s[f - 48][1:4]
                slope = np.degrees(np.arctan2(delta[2], np.linalg.norm(delta[:2])))
                V = project(pos, h, slope, focal, offset)
            data.append((k, f, *X, *A, *V, *U))
    with (OUT / "flight-score.csv").open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow("key frame x y liveX liveY slopeX slopeY epipolarX epipolarY".split())
        writer.writerows(data)
    for keys in ["C", "B", "Q", "CBQ"]:
        s = np.array([r[1:] for r in data if r[0] in keys])
        d = np.linalg.norm(s[:, 3:].reshape(-1, 3, 2) - s[:, None, 1:3], axis=2)
        mask = np.isfinite(d).all(axis=1)
        print(
            keys,
            len(s),
            np.isfinite(d).sum(0),
            int(mask.sum()),
            np.percentile(d[mask], [50, 90, 100], axis=0).round(1) if mask.any() else "-",
        )
        if len(keys) == 1:
            for row, e in zip(s, d):
                if np.isfinite(e[2]):
                    print(int(row[0]), e.round(1))


if __name__ == "__main__":
    run()
