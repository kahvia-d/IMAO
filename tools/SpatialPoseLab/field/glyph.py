"""Read the dot of the captured overlay from its distinctive diamond outline."""

from record import D, np, cv
from windows import read, csv


def template():
    a = np.zeros((37, 29), np.uint8)
    cv.polylines(a, [np.array([[14, 5], [22, 14], [14, 23], [6, 14]])], True, 255, 1, cv.LINE_AA)
    cv.fillConvexPoly(a, np.array([[11, 18], [17, 18], [14, 23]]), 200, cv.LINE_AA)
    cv.circle(a, (14, 29), 1, 255, -1, cv.LINE_AA)
    return a


def run():
    ref = template()
    out = []
    tiles = []
    for row in read(D / "labels.csv"):
        t = int(row["t"])
        im = cv.imread(str(D / "snap" / f"{t}.jpg"))
        g = cv.cvtColor(im, cv.COLOR_BGR2GRAY)
        result = cv.matchTemplate(g, ref, cv.TM_CCOEFF_NORMED)
        _, peak, _, (x, y) = cv.minMaxLoc(result)
        block = im[y : y + 37, x : x + 29]
        tiles.append((peak, t, block))
        out.append([t, peak, (x + 14) * 2, (y + 29) * 2])
    tiles.sort(key=lambda a: -a[0])
    cells = []
    for peak, t, a in tiles:
        b = np.zeros((40, 80, 3), np.uint8)
        b[:37, 50:79] = a
        cv.putText(b, str(t // 60), (1, 14), 0, 0.44, (90, 240, 255), 1)
        cv.putText(b, "%.2f" % peak, (1, 34), 0, 0.43, (180, 180, 180), 1)
        cells.append(b)
    cv.imwrite(
        str(D / "glyph.jpg"), np.vstack([np.hstack(cells[i : i + 9]) for i in range(0, len(cells), 9)])
    )
    with (D / "glyph.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("t score x y".split())
        w.writerows(out)


if __name__ == "__main__":
    run()
