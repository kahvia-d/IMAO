"""End-to-end comparisons vs identical-time, pitch-only replacements."""

from lab import rows, np, OUT
from score import project
import csv


def summarize(a, b, gt):
    e = np.linalg.norm(np.stack((a, b), axis=1) - gt[:, None, :], axis=2)
    j = np.isfinite(e).all(1)
    v = e[j]
    return (
        [
            len(e),
            *np.isfinite(e).sum(0).tolist(),
            int(j.sum()),
            *np.percentile(v, [50, 90], axis=0).round(1).ravel().tolist(),
            int(sum(v[:, 1] < v[:, 0])),
        ]
        if j.any()
        else [len(e), 0]
    )


def run():
    sensor = {int(r[0]): r for r in rows("Q")}
    base = {int(r[0]): r for r in np.loadtxt(OUT / "baseline-Q.csv", delimiter=",")}

    def ref(f, focal=None, right=0.0):
        nan = np.full(2, np.nan)
        if f not in base:
            return nan
        p = base[f][2]
        _, x, y, z, c, h = sensor[f]
        if p < -90 or h < 0 or c < 0.8 or base[f][4] == 0:
            return nan
        return project([x, y, z], h, p) if focal is None else project([x, y, z], h, p, focal, right)

    for model in ["Q", "Q-ABC"]:
        s = rows(f"score-{model}")
        a = np.array([ref(f) for f in s[:, 0]])
        print("onscreen", model, summarize(s[:, 3:5], s[:, 7:9], s[:, 1:3]))
        print("same-time", model, summarize(a, s[:, 7:9], s[:, 1:3]))
        joined = np.c_[s, a]
        np.savetxt(
            OUT / f"paired-{model}.csv",
            joined,
            delimiter=",",
            fmt="%.4f",
            comments="",
            header="frame,bodyX,bodyY,liveX,liveY,direct,pitch,predX,predY,n_direct,n_registered,refX,refY",
        )

    def tab(n):
        return np.genfromtxt(OUT / (n + ".csv"), delimiter=",", skip_header=1)

    d, t = tab("constrained"), tab("flight-score")
    assert np.array_equal(d[:, 1], t[:, 1])
    with (OUT / "flight-body.csv").open() as src:
        keys = [r["key"] for r in csv.DictReader(src)]
    mask = np.array(keys) == "Q"
    print("epipolar / accepted", np.isfinite(t[:, 8]).sum(), len(t))
    print("slope vs constrained", summarize(d[:, 5:7], d[:, 7:9], t[:, 2:4]))
    a = np.array(
        [
            (
                ref(f, 640 / np.tan(np.deg2rad(angle * 0.5)), 0 if angle == 94 else 1.15)
                if k == "Q" and np.isfinite(angle)
                else np.full(2, np.nan)
            )
            for k, f, angle in zip(keys, t[:, 1], d[:, 2])
        ]
    )
    print("flight same-time Q", summarize(a[mask], d[mask, 7:9], t[mask, 2:4]))
    print("flight live Q", summarize(t[mask, 4:6], d[mask, 7:9], t[mask, 2:4]))
    with (OUT / "paired-flight.csv").open("w", newline="") as file:
        wr = csv.writer(file)
        wr.writerow("clip frame bodyX bodyY liveX liveY slopeX slopeY predX predY refX refY".split())
        for key, r, c, b in zip(keys, t, d, a):
            wr.writerow([key, int(r[1]), *r[2:6], *c[5:9], *b])


if __name__ == "__main__":
    run()
