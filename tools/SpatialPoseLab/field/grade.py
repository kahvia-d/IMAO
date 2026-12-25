"""Score an independent surveyed chest. Annotations and target are read here only."""

from record import D, cv, np, Path
from windows import read, csv
from fit import axes
import re, sys

line = next(
    r
    for r in Path("IMao-Core/src/Runtime/AnchorPositions.inc").read_text().splitlines()
    if r.startswith("{1584348456740012032ULL,")
)
target = np.array(list(map(float, line.split("{")[-1].split("}")[0].split(",")))) * [1, -1, 1]


def projection(p, h, a, f, off=0, arm=6.3):
    M = axes(np.radians(np.array([[h, a]])))[0][0]
    v = M @ (target - p) + [off, 0, arm]
    if v[2] <= 0:
        return np.full(2, np.nan)
    return [1280, 720] + 2 * f * v[:2] / v[2]


def grade(tag="auto-21", verbose=False):
    labels = {int(r["t"]): [int(r["x"]), int(r["y"])] for r in read(D / "labels.csv")}
    results = []
    for r in read(D / (tag + ".csv")):
        t = int(r["t"])
        sec = t // 60

        def v(names):
            return np.array([float(r[n]) for n in names.split()])

        if r["status"] != "fit":
            continue
        a = v("ax ay az")
        p = v("x y z")
        yaw, angle, foc, off, sd, n, w, h, turn, speed = v(
            "yaw pitch focal off sd n width height turn speed"
        )
        good = n >= 15 and w >= 190 and h >= 60 and abs(angle) < 50
        x, y = labels[t]
        variants = [
            (a, 0),
            (p, 0),
            (a, 0.5),
            (p, 0.5),
            (a, np.array([0.5, 0.5, 0])),
            (p, np.array([0.5, 0.5, 0])),
        ]
        g = projection(a, yaw, angle, foc, off)
        values = [
            np.linalg.norm(projection(pos + d, yaw, angle, foc, off) - [x, y]) for pos, d in variants
        ]
        errors = [*g - [x, y]]
        if verbose:
            print(
                "%3d %s%1d %3d %3d %3d %3d %5.1f %4.1f  %5d %5d"
                % (
                    sec,
                    r["mode"],
                    good,
                    n,
                    speed,
                    turn,
                    np.linalg.norm(a - target),
                    angle,
                    sd,
                    *np.nan_to_num(errors),
                )
            )
        results.append([sec, r["mode"], int(good), x, y, *g, *values])
    with (D / ("grade-" + tag + ".csv")).open("w", newline="") as fp:
        wr = csv.writer(fp)
        wr.writerow("sec mode valid bx by x y base hud center hud_center xy hud_xy".split())
        wr.writerows(results)
    for lo, hi in [
        (0, 390),
        (0, 95),
        (115, 138),
        (139, 159),
        (159, 176),
        (187, 194),
        (198, 205),
        (216, 275),
        (275, 306),
        (340, 350),
        (350, 374),
        (374, 390),
    ]:
        a = np.array([r[7:] for r in results if lo <= r[0] < hi and r[2]])
        if len(a):
            print(
                lo,
                hi,
                len(a),
                "/",
                sum(lo <= i / 60 < hi for i in labels),
                np.nanpercentile(a, [50, 90], axis=0).round().astype(int).tolist(),
            )


if __name__ == "__main__":
    grade(sys.argv[1] if len(sys.argv) > 1 else "auto-21", True)
