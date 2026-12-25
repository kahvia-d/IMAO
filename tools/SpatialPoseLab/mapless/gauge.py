"""Read the left flight gauge from the image, not the flight annotations.
Only a small HUD crop is used to estimate screen state. Frame times are independent.
"""

from windows import D, cv, np, cap, csv, read, samples, extra


def extract():
    target = D / "gauge"
    target.mkdir(exist_ok=True)
    for key in "BCQ":
        times = sorted(
            set(i for k, t, _ in samples() + extra() if k == key for i in range(t - 120, t + 1, 6))
        )
        if all((target / f"{key}{t:05d}.png").is_file() for t in times):
            continue
        v = cap(key)
        for t in times:
            path = target / f"{key}{t:05d}.png"
            if path.is_file():
                continue
            if t > int(v.get(1)) + 90:
                v.set(1, t)
            while v.get(1) < t:
                assert v.grab()
            ok, im = v.read()
            assert ok and int(v.get(1)) == t + 1
            patch = cv.cvtColor(im[584:868, 570:880], cv.COLOR_BGR2GRAY)
            if not cv.imwrite(str(path), cv.resize(patch, (155, 142), interpolation=cv.INTER_AREA)):
                raise IOError(path)
        v.release()
        print(key, len(times), flush=True)


def edge(a):
    a = a.astype(np.float32)
    return a - cv.GaussianBlur(a, (0, 0), 1.85)


def measure():
    target = D / "gauge"
    # Single crop of flight gauge from the C calibration clip. No scene matching.
    refs = []
    for t in (1524, 4110, 4260):
        a = edge(cv.imread(str(target / f"C{t:05d}.png"), 0))
        refs.append(a[27:107, 106:136])
    templ = np.median(refs, axis=0)
    with (D / "hud.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow("key t response x y indicator boost".split())
        for path in sorted(target.glob("*.png")):
            q = edge(cv.imread(str(path), 0))
            c = cv.matchTemplate(q[24:110], templ, cv.TM_CCOEFF_NORMED)
            _, peak, _, (x, y) = cv.minMaxLoc(c)
            arrow = q[63:81, x + 10 : x + 30]
            indicator = cv.matchTemplate(arrow, templ[36:54, 10:30], cv.TM_CCOEFF_NORMED)[0, 0]
            flight = peak >= 0.34 and indicator >= 0.70
            boost = np.clip((106 - x) / 85, 0, 1) if flight else -1
            if 0 <= boost < 0.12:
                boost = 0
            if boost > 0.88:
                boost = 1
            w.writerow([path.stem[0], int(path.stem[1:]), peak, x, y, float(indicator), boost])


if __name__ == "__main__":
    extract()
    measure()
    hud = {(r["key"], int(r["t"])): r for r in read(D / "hud.csv")}
    for k in "QCB":
        for group in "fg":
            rs = [hud[key, t] for key, t, m in samples() if k == key and m == group]
            if not rs:
                continue
            print(
                k,
                group,
                np.percentile(
                    [[float(r["response"]), int(r["x"])] for r in rs], [0, 10, 50, 90, 100], axis=0
                ).round(2),
            )
            if group == "f":
                print([(r["t"], round(float(r["response"]), 2), r["x"]) for r in rs])
