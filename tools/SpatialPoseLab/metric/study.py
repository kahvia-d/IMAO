"""Collect paired results, preserving every missing estimate."""

from frames import np, D, csv
from collections import defaultdict


def read(name, mode=None):
    with (D / (name + ".csv")).open() as fh:
        return [r for r in csv.DictReader(fh) if mode is None or r["mode"] == mode]


def predicted(tag, mode, field="pnp_error"):
    return {
        int(r["frame"]): float(r[field])
        for r in read("score-" + tag, mode)
        if (field != "pnp_error" or int(r["accepted"])) and np.isfinite(float(r[field]))
    }


def paired(a, b):
    common = sorted(a.keys() & b.keys())
    if not common:
        return [len(a), len(b), 0]
    x = np.array([(a[f], b[f]) for f in common])
    return [
        len(a),
        len(b),
        len(common),
        *np.percentile(x, [50, 90], axis=0).round(1).ravel().tolist(),
        int(np.sum(x[:, 0] > x[:, 1])),
    ]


def sweeps(tag, method):
    return {
        int(r["frame"]): float(r["error"])
        for r in read(tag + "sweep-score")
        if r["method"] == tag + method and np.isfinite(float(r["error"]))
    }


def run():
    result = {}
    for mode in "gf":
        raw = predicted("raw", mode)
        ba = predicted("ba", mode)
        live = predicted("raw", mode, "live_error")
        old = predicted("raw", mode, "prior_error")
        result[mode + "_raw_vs_ba"] = paired(raw, ba)
        for tag in ["ba", "reg"] if mode == "g" else ["raw", "ba"]:
            v = predicted(tag, mode)
            result[mode + "_" + tag + "_live"] = paired(live, v)
            result[mode + "_" + tag + "_prior"] = paired(old, v)
    for tag in ["", "ba-"]:
        if not (D / (tag + "sweep-score.csv")).exists():
            continue
        a, b = sweeps(tag, "single"), sweeps(tag, "chain")
        result[tag + "sweep"] = paired(a, b)
        for lo, hi in [(4722, 4773), (14844, 14874)]:
            for m, v in [("single", a), ("chain", b)]:
                x = [v[f] for f in v if lo <= f <= hi]
                result[tag + m + str(lo)] = (
                    [len(x), *np.percentile(x, [50, 90, 100]).round(1).tolist()] if x else [0]
                )
    for k, r in result.items():
        print(k, *r)
    return result


if __name__ == "__main__":
    run()
