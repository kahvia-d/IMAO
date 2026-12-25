"""The only stage that reads body labels and overlay positions."""

from lab import GOAL, np, OUT, rows, FOCAL
from rotation import basis
import sys


def project(pos, h, p, focal=FOCAL, right=0.0):
    r, u, d = basis(h, p) @ (GOAL - pos - [0, 0, 0.6])
    if d <= 0:
        return np.full(2, np.nan)
    return np.array([1280, 720]) + np.array([r + right, -u]) * 2 * focal / (d + 6.3)


def samples(name, query="Q"):
    q = {int(r[0]): r for r in rows(query)}
    overlays = {int(r[0]): r for r in rows("overlay" if query == "Q" else "live-" + query)}
    pred = {int(r[0]): r for r in rows("recover-" + name)}
    data = []
    for f, x, y in sorted(rows("body" if query == "Q" else "body-" + query).tolist()):
        _, X, Y, Z, confidence, h = q[f]
        _, score, a, b, *_ = overlays[f]
        if score < 0.51:
            a = b = np.nan
        _, d, p, n, m = pred[f]
        screen = project([X, Y, Z], h, p)
        data.append([f, x, y, a, b + 28, d, p, *screen, n, m])
    return np.array(data)


def summary(s):
    e0 = s[:, 3:5] - s[:, 1:3]
    e1 = s[:, 7:9] - s[:, 1:3]
    paired = np.isfinite(e0[:, 0] + e1[:, 0])

    def dist(e):
        return np.linalg.norm(e, axis=1)

    def stats(e):
        if not np.isfinite(e).any():
            return "-"
        return np.round([*np.nanmedian(abs(e), axis=0), *np.nanpercentile(dist(e), [50, 90, 100])], 1)

    return (
        len(s),
        sum(np.isfinite(e0[:, 0])),
        sum(np.isfinite(e1[:, 0])),
        sum(paired),
        stats(e0[paired]),
        stats(e1[paired]),
        stats(e1),
    )


if __name__ == "__main__":
    for name in sys.argv[1:] or ["Q", "ABC", "Q-ABC"]:
        sampleset = samples(name)
        print(name, "n,existing,trial,both | paired baseline,paired trial,all trial [mx,my,m2,p90,max]")
        for a, b in [(109, 134), (134, 161), (251, 265), (265, 281), (281, 292), (109, 292)]:
            s = sampleset[(sampleset[:, 0] >= 60 * a) & (sampleset[:, 0] < 60 * b)]
            print(a, b, *summary(s))
        np.savetxt(
            OUT / f"score-{name}.csv",
            sampleset,
            fmt="%.4f",
            delimiter=",",
            comments="",
            header="frame,bodyX,bodyY,liveX,liveY,direct,pitch,predX,predY,n_direct,n_registered",
        )
