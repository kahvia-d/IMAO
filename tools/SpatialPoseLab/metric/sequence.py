"""Consecutive held-out flight sweeps. Estimation only sees scenery, no HUD priors."""

import sys
from frames import D, FEAT, cv, np, cap, encode, frame_name, feats, mask
from localize import database, associate, pnp
import csv

# start, stride, samples, warm-up frame
SEGMENTS = [(14844, 2, 16, 14820), (4722, 3, 18, 4680)]


def advance(last, now, xy, ids):
    if not len(xy):
        return xy, ids

    def flow(a, b, x):
        return cv.calcOpticalFlowPyrLK(
            a, b, x.astype(np.float32), None, winSize=(23, 23), maxLevel=4, criteria=(3, 25, 0.015)
        )

    y, ok, e = flow(last, now, xy)
    back, rev, _ = flow(now, last, y)
    keep = (ok[:, 0] > 0) & (rev[:, 0] > 0) & (e[:, 0] < 24) & (np.linalg.norm(back - xy, axis=1) < 1.5)
    i, j = np.rint(y).astype(int).T
    keep &= (i > 2) & (j > 2) & (i < 1277) & (j < 717)
    # Do not require original descriptors at both ends of each short track.
    return y[keep], ids[keep]


def fit(xy, ids, X):
    if len(ids) < 7:
        return None
    y = np.array([X[v] for v in ids])
    h = []
    for angle in [86, 94]:
        obj = pnp(xy + 0.5, y, angle, False)
        if obj is None:
            continue
        C, R, f, g, e, sz = obj
        if g.sum() < 10 or sz[0] < 180 or sz[1] < 60 or abs(R[0, 2]) > 0.07:
            continue
        h.append((g.sum() / (1 + 0.15 * e), C, R, f, g, e))
    return max(h, key=lambda r: r[0]) if h else None


def write(w, f, method, x, ids, ans):
    values = [0, *([np.nan] * 14)]
    if ans is not None:
        _, C, R, fc, good, e = ans
        values = [int(good.sum()), e, fc, *C, *R.ravel()]
        np.save(D / "associations" / f"{method}-{f}-inliers.npy", x[good])
        np.save(D / "associations" / f"{method}-{f}-ids.npy", ids[good])
    w.writerow([f, method, len(ids), *values])


def run(adjusted=False):
    tag = "ba-" if adjusted else ""
    _, X, refs = next(database(D / "f" / "sfm", adjusted))
    v = cap("Q")
    with (D / (tag + "sequence.csv")).open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(
            "frame method pairs count error focal cx cy cz r00 r01 r02 r10 r11 r12 r20 r21 r22".split()
        )
        for start, stride, n, warm in SEGMENTS:
            v.set(1, warm)
            track = np.empty((0, 2), np.float32)
            ids = np.empty(0, int)
            for f in range(warm, start + stride * (n - 1) + 1):
                ok, im = v.read()
                assert ok and round(v.get(1)) == f + 1
                scene = cv.resize(
                    cv.cvtColor(im, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA
                )
                if len(ids):
                    track, ids = advance(last, scene, track, ids)
                last = scene
                if (f - start) % stride:
                    continue
                name = frame_name("Q", f, "f")
                encode(name, scene)
                xy, d = feats(name)
                cache = D / "associations" / f'{"ba" if adjusted else "raw"}f0_{f}.npy'
                if not cache.exists():
                    np.save(cache, associate(d, refs) if len(d) > 1 else np.empty((0, 2), int))
                pairs = np.load(cache)
                ix, pid = pairs.T
                direct = fit(xy[ix], pid, X)
                if f >= start:
                    write(w, f, tag + "single", xy[ix], pid, direct)
                if direct is not None:
                    use = direct[4]
                    fresh = pid[use]
                    old = ~np.isin(ids, fresh)
                    track = np.vstack((xy[ix[use]], track[old]))
                    ids = np.r_[fresh, ids[old]]
                combined = fit(track, ids, X)
                if f >= start:
                    write(w, f, tag + "chain", track, ids, combined)
                if combined is not None:
                    good = combined[4]
                    track, ids = track[good], ids[good]
                else:
                    track, ids = track[:0], ids[:0]
    v.release()


if __name__ == "__main__":
    run("--adjusted" in sys.argv)
