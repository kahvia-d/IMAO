"""Manual centre readings in review montages; not imported by any pose solver."""

from world import enu
from lab import GOAL
from frames import D, np, csv


def readings():
    # Columns after the time index are body and visible dot in the 450px-wide crop.
    dive = [
        (85, 54, 85, 48),
        (98, 54, 83, 51),
        (111, 55, 83, 51),
        (126, 56, 92, 47),
        (146, 58, 117, 45),
        (174, 61, 139, 48),
        (205, 68, 159, 49),
        (231, 73, 174, 48),
        (263, 81, 189, 52),
        (292, 88, 202, 64),
        (304, 92, 240, 73),
        (313, 97, 268, 72),
        (317, 103, None, None),
        (321, 106, None, None),
        (324, 111, None, None),
        (329, 115, None, None),
    ]
    land = [
        (188, 89, None, None),
        (204, 93, 181, 72),
        (219, 96, 211, 81),
        (232, 99, 247, 88),
        (251, 103, 246, 88),
        (261, 106, 269, 95),
        (252, 104, 274, 94),
        (236, 102, 290, 91),
        (216, 98, 283, 88),
        (211, 97, 221, 80),
        (225, 101, 169, 75),
        (246, 106, 204, 68),
        (268, 111, 215, 68),
        (298, 117, None, None),
        (325, 124, None, None),
        (353, 129, 338, 86),
        (400, 138, 338, 86),
        (431, 148, None, None),
    ]
    gt = {}
    for tab, start, step, x, y, w in [
        (dive, 14844, 2, 840, 900, 1312),
        (land, 4722, 3, 1600, 675, 960),
    ]:
        for i, points in enumerate(tab):
            gt[start + step * i] = np.array(points, float).reshape(2, 2) * [w / 450, 528 / 181] + [x, y]
    return gt


def run(tag=""):
    truth = readings()
    data = []
    with (D / (tag + "sequence.csv")).open() as fp:
        for row in csv.DictReader(fp):
            f = int(row["frame"])
            body, live = truth[f]
            R = np.array([float(row[f"r{i}{j}"]) for i in range(3) for j in range(3)]).reshape(3, 3)
            C = np.array([float(row[k]) for k in ["cx", "cy", "cz"]])
            p = R @ (enu(GOAL) - C)
            pred = [1280, 720] + 2 * float(row["focal"]) * p[:2] / p[2]
            near = 0
            if int(row["count"]):
                uv = np.load(D / "associations" / f"{row['method']}-{f}-inliers.npy") * 2
                near = int((np.linalg.norm(uv - body, axis=1) < 90).sum())
            data.append(
                [
                    f,
                    row["method"],
                    row["count"],
                    near,
                    *body,
                    *live,
                    *pred,
                    np.linalg.norm(live - body),
                    np.linalg.norm(pred - body),
                ]
            )
    with (D / (tag + "sweep-score.csv")).open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("frame method n near bodyX bodyY liveX liveY x y live_error error".split())
        w.writerows(data)
    for start, end in [(14844, 14875), (4722, 4774)]:
        for method in ["single", "chain"]:
            a = np.array([r[2:] for r in data if r[1] == tag + method and start <= r[0] < end], float)
            v = a[np.isfinite(a[:, -1])]
            print(
                start,
                method,
                len(v),
                len(a),
                "near",
                v[:, 1].sum(),
                "p50/90/max",
                np.round(np.percentile(v[:, -1], [50, 90, 100]), 1) if len(v) else "-",
            )
            print(np.round(a[:, -1], 1))


if __name__ == "__main__":
    import sys

    run("ba-" if "--adjusted" in sys.argv else "")
