"""Independent two-second histories. Only IDs and times are selected from score files."""

import sys, csv
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import cv2 as cv
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from lab import cap, OUT, rows

cv.setNumThreads(1)
D = Path("out/mapless-20261225")
D.mkdir(exist_ok=True, parents=True)
T = D / "tracks"
T.mkdir(exist_ok=True)


def read(p):
    with p.open() as fp:
        return list(csv.DictReader(fp))


def samples():
    result = [(r["key"], int(r["frame"]), "f") for r in read(OUT / "flight-body.csv")]
    for key, file in [("C", "score-C-AB"), ("Q", "paired-Q-ABC")]:
        result.extend((key, int(float(r["frame"])), "g") for r in read(OUT / (file + ".csv")))
    return result


def extra():
    return [("Q", i, "f") for i in [*range(4722, 4774, 3), *range(14844, 14875, 2)]]


def file(k, t):
    return T / f"{k}{t:05d}.npz"


def mask_frame():
    m = np.zeros((720, 1280), np.uint8)
    m[62:520, 65:1180] = 255
    for x, y, X, Y in [
        (0, 0, 217, 240),
        (1052, 0, 1280, 400),
        (450, 0, 849, 90),
        (0, 115, 419, 182),
        (820, 115, 1280, 192),
        (520, 245, 766, 720),
        (0, 306, 468, 415),
        (815, 306, 1280, 421),
        (830, 469, 1280, 720),
        (287, 235, 342, 463),
        (936, 223, 994, 480),
        (511, 420, 820, 720),
    ]:
        m[y:Y, x:X] = 0
    return m


M = mask_frame()


def track(frames):
    # Work backwards from the endpoint. Replenish earlier tracks to span rapid turns.
    xy = np.empty((0, 2), np.float32)
    ids = np.empty(0, int)
    total = 0
    hist = []

    def lk(a, b, x):
        return cv.calcOpticalFlowPyrLK(
            a, b, x, None, winSize=(19, 19), maxLevel=4, criteria=(3, 18, 0.02)
        )

    for j, im in enumerate(frames):
        if len(xy):
            y, s, e = lk(last, im, xy)
            z, t, _ = lk(im, last, y)
            good = (
                (s[:, 0] > 0) & (t[:, 0] > 0) & (e[:, 0] < 21) & (np.linalg.norm(z - xy, axis=1) < 1.0)
            )
            good &= (y[:, 0] > 16) & (y[:, 0] < 1264) & (y[:, 1] > 12) & (y[:, 1] < 650)
            xy = y[good]
            ids = ids[good]
        last = im
        if j % 6:
            continue
        if len(ids) < 270 and j <= 108:
            mask = M.copy()
            mask[cv.dilate((im > 228).astype(np.uint8), np.ones((25, 25), np.uint8)) > 0] = 0
            for a, b in np.rint(xy).astype(int):
                cv.circle(mask, (a, b), 14, 0, -1)
            new = cv.goodFeaturesToTrack(im, 400 - len(ids), 0.003, 14, mask=mask, blockSize=7)
            if new is not None:
                new = new[:, 0]
                xy = np.vstack([xy, new])
                ids = np.r_[ids, np.arange(total, total + len(new))]
                total += len(new)
        hist.append((ids, xy))
    arr = np.full((len(hist), total, 2), np.nan, np.float32)
    for i, (idx, pt) in enumerate(hist):
        arr[i, idx] = pt
    return arr


def sequence(key, jobs):
    pending = sorted(set(t for k, t, m in jobs if k == key and not file(k, t).exists()))
    if not pending:
        return
    v = cap(key)
    buf = {}
    for stop in pending:
        start = stop - 120
        if not buf or max(buf) < start - 1:
            v.set(1, start)
            buf = {}
        for f in range(max(buf, default=start - 1) + 1, stop + 1):
            ok, img = v.read()
            if not ok or int(v.get(1)) != f + 1:
                raise RuntimeError((f, key))
            a = cv.resize(cv.cvtColor(img, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA)
            buf[f] = a
        tr = track([buf[i] for i in range(stop, start - 1, -1)])
        np.savez_compressed(file(key, stop), tr=tr, times=np.arange(stop, start - 1, -6))
        buf = {i: im for i, im in buf.items() if i >= start}
    v.release()
    print("tracked", key, len(pending), flush=True)


if __name__ == "__main__":
    jobs = samples() + extra()
    with ThreadPoolExecutor(3) as ex:
        list(ex.map(lambda k: sequence(k, jobs), "QCB"))
