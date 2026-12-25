"""Cold-start holdout in another area using the frozen estimator and existing HUD."""

from record import cv, D, src, np, sys, Path
from concurrent.futures import ThreadPoolExecutor
import windows, estimate, csv, gauge
from fit import axes

K = "N"
T = D / "tracks"
T.mkdir(exist_ok=True)


def path(k, t):
    return T / f"{k}{t:05d}.npz"


def jobs():
    return [(K, int(r["t"]), "?") for r in windows.read(D / "labels.csv")]


def capture():
    v = cv.VideoCapture(str(src), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 5])
    td = D / "gauge"
    td.mkdir(exist_ok=True)
    hist = {}
    with ThreadPoolExecutor(3) as pool:
        batch = []

        def work(t, frames):
            tr = windows.track(frames)
            np.savez_compressed(path(K, t), tr=tr, times=np.arange(t, t - 121, -6))

        for _, t, _ in jobs():
            if path(K, t).exists():
                continue
            if not hist or max(hist) < t - 121:
                v.set(1, t - 120)
                hist = {}
            for i in range(max(hist, default=t - 121) + 1, t + 1):
                ok, im = v.read()
                assert ok and int(v.get(1)) == i + 1
                hist[i] = cv.resize(
                    cv.cvtColor(im, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA
                )
                if i % 6 == 0:
                    patch = hist[i][292:434, 285:440]
                    assert cv.imwrite(str(td / f"N{i:05d}.png"), patch)
            batch.append(pool.submit(work, t, [hist[i] for i in range(t, t - 121, -1)]))
            hist = {f: g for f, g in hist.items() if f > t - 120}
            if len(batch) >= 4:
                batch.pop(0).result()
        for b in batch:
            b.result()
    v.release()
    for t in (1524, 4110, 4260):
        name = f"C{t:05d}.png"
        (td / name).write_bytes((windows.D / "gauge" / name).read_bytes())
    gauge.D = D
    gauge.measure()


def replay():
    sensors = np.loadtxt(D / "sensor.csv", delimiter=",", skiprows=1, usecols=range(6))
    db = {int(row[0]): row for row in sensors}
    estimate.sensors = lambda k: db
    estimate.D = D
    estimate.file = path
    estimate.samples = jobs
    estimate.extra = lambda: []
    estimate.run(21, True, True)


if __name__ == "__main__":
    if "--capture" in sys.argv:
        capture()
    replay()
