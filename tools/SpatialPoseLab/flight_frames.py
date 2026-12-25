import csv
from lab import OUT, cap, cv
from features import features

OFFSETS = (12, 24, 36, 48, 60)


def flight_queries():
    with (OUT / "flight-body.csv").open() as src:
        for row in csv.DictReader(src):
            yield row["key"], int(row["frame"])


if __name__ == "__main__":
    for k in "CBQ":
        frames = {i - df for key, i in flight_queries() if key == k for df in (0, *OFFSETS)}
        v = cap(k)
        for t in sorted(frames):
            if not (OUT / k / f"{t}.png").exists():
                if not v.get(1) <= t < v.get(1) + 61:
                    v.set(1, t)
                else:
                    while v.get(1) < t:
                        assert v.grab()
                ok, img = v.read()
                assert ok and round(v.get(1)) == t + 1
                im = cv.resize(
                    cv.cvtColor(img, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA
                )
                assert cv.imwrite(str(OUT / k / f"{t}.png"), im)
            features(k, t)
        v.release()
        print(k, len(frames), flush=True)
