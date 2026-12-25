"""Scoring stage only. All target coordinates and pixel annotations enter here."""

from windows import D, OUT, np, csv, read, sys, Path
from fit import axes
from lab import GOAL
from estimate import sensors
from functools import lru_cache


def truth():
    ans = []
    for key, name in [("", "paired-flight"), ("Q", "paired-Q-ABC"), ("C", "score-C-AB")]:
        for r in read(OUT / (name + ".csv")):
            k = r.get("clip", key)
            t = int(float(r["frame"]))

            def pt(p):
                return [float(r[p + v]) for v in "XY"]

            ans.append((k, t, "g" if key else "f", *pt("body"), *pt("live"), *pt("pred")))
    for r in read(D / "sweep-labels.csv"):
        t = int(r["frame"])
        points = [float(r[f]) for f in ("bodyX", "bodyY", "liveX", "liveY")]
        ans.append(("Q", t, "turn" if t > 10000 else "approach", *points, np.nan, np.nan))
    return ans


def projection(P, yaw, pitch, focal, off):
    M = axes(np.radians(np.array([[yaw, pitch]])))[0][0]
    v = M @ (GOAL * [1, -1, 1] - P) + [off, 0, 6.3]
    if v[2] <= 0:
        return np.full(2, np.nan)
    return [1280, 720] + 2 * focal * v[:2] / v[2]


def load(tag):
    return {(r["key"], int(r["t"])): r for r in read(D / (tag + ".csv"))}


def ok(r):
    return (
        r["status"] == "fit"
        and float(r["n"]) >= 15
        and float(r["width"]) >= 190
        and float(r["height"]) >= 60
        and abs(float(r["pitch"])) < 50
    )


def score(tags):
    ans = []
    data = {tag: load(tag) for tag in tags}
    single = {(r["key"], int(r["t"]), r["kind"]): r for r in read(D / "single.csv")}
    for k, t, m, bx, by, lx, ly, px, py in truth():
        outputs = {"live": [lx, ly], "prior": [px, py]}
        obs = sensors(k)[t]
        if obs[4] >= 0.8 and obs[5] >= 0:
            P = obs[1:4] * [1, -1, 1] + [0, 0, 0.6]
            for kind in ("fixed", "free"):
                r = single.get((k, t, kind))
                if r is not None:
                    outputs["single-" + kind] = projection(
                        P, obs[5], float(r["pitch"]), float(r["focal"]), 1.15 if m == "f" else 0
                    )
        for tag, estimates in data.items():
            r = estimates.get((k, t))
            if not r or r["status"] != "fit":
                continue

            def val(name):
                return float(r[name])

            def v(*names):
                return np.array([val(s) for s in names])

            off = val("off")
            P = v("x", "y", "z")
            A = v("ax", "ay", "az")
            if tag == "joint-21":
                outputs["base"] = projection(P, val("h"), val("slope"), val("k"), off)
            if not ok(r):
                continue
            pitch = val("pitch")
            outputs[tag] = projection(A, val("yaw"), pitch, val("focal"), off)
            outputs[tag + "-center"] = projection(
                A + 0.5 * np.sign(A), val("yaw"), pitch, val("focal"), off
            )
            outputs[tag + "-reverse"] = projection(
                A - 0.5 * np.sign(A), val("yaw"), pitch, val("focal"), off
            )
            outputs[tag + "-xy"] = projection(
                A + 0.5 * np.sign(A) * [1, 1, 0], val("yaw"), pitch, val("focal"), off
            )
            outputs[tag + "-pitch"] = projection(P, val("h"), pitch, val("k"), off)
            outputs[tag + "-noarm"] = projection(P, val("h"), pitch, val("k"), 0)
            outputs[tag + "-yaw"] = projection(P, val("yaw"), pitch, val("focal"), off)
        for name, (x, y) in outputs.items():
            err = np.hypot(x - bx, y - by)
            if np.isfinite(err):
                ans.append([k, t, m, bx, by, name, x, y, err])
    with (D / "scores.csv").open("w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow("key t group bx by method x y err".split())
        w.writerows(ans)
    return ans


def summary(ans, methods):
    for k, m in [("Q", "f"), ("Q", "g"), ("Q", "turn"), ("Q", "approach"), ("BC", "f"), ("C", "g")]:
        sub = [r for r in ans if r[0] in k and r[2] == m]
        print(k, m, end=" ")
        for method in methods:
            e = [r[-1] for r in sub if r[5] == method]
            if e:
                print(method, len(e), *np.percentile(e, [50, 90]).round(1), end=" | ")
        print()


TAGS = [
    "joint-21",
    "joint-11",
    "joint-5",
    "fixed-21",
    "auto-5",
    "auto-11",
    "auto-21",
    "upper-21",
    "reduced",
]
if __name__ == "__main__":
    tags = sys.argv[1:] or TAGS
    summary(
        score(tags),
        [
            "live",
            "prior",
            "single-fixed",
            "base",
            "auto-5",
            "auto-11",
            "auto-21",
            "auto-21-center",
            "auto-21-xy",
        ],
    )
