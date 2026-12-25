"""Replay the main result, and check coverage, temporal isolation and score tables."""

from checks import synthetic, timing
from windows import D, read, Path, np
from score_window import load, truth, score, TAGS, ok
from estimate import one, sensors
import json, sys


def run(replay=False):
    synthetic()
    timing()
    data = score(TAGS)
    obs = load("auto-21")
    assert len(obs) == 134
    assert len(truth()) == 141

    def errors(label, mode, method):
        return {(r[0], r[1]): r[-1] for r in data if r[0] in label and r[2] == mode and r[5] == method}

    for key, group, method, count, med, tail in [
        ("Q", "f", "auto-5", 13, 56.9, 104.8),
        ("Q", "f", "auto-11", 13, 41.9, 84.0),
        ("Q", "f", "auto-21", 13, 35.3, 53.7),
        ("Q", "f", "auto-21-center", 13, 18.2, 23.1),
        ("Q", "f", "upper-21", 13, 34.0, 57.0),
        ("Q", "f", "live", 13, 43.9, 190.9),
        ("Q", "g", "auto-21", 44, 63.2, 131.9),
        ("Q", "approach", "auto-21", 17, 52.1, 73.6),
        ("Q", "turn", "auto-21", 14, 32.8, 39.4),
        ("BC", "f", "auto-21", 17, 31.3, 53.4),
        ("BC", "f", "auto-21-center", 17, 21.5, 67.3),
    ]:
        a = errors(key, group, method)
        assert len(a) == count and np.allclose(
            np.percentile(list(a.values()), [50, 90]).round(1), [med, tail]
        )
    x, y = [errors("Q", "f", z) for z in ("live", "auto-21")]
    assert x.keys() == y.keys() and sum(x[f] > y[f] for f in x) == 11
    assert min(q[4] for q in truth() if q[2] != "g") > 640
    assert all(
        obs[k, t]["mode"] == group for k, t, group, *_ in truth() if k == "Q" and group in ("f", "g")
    )
    if replay:
        for k, t in x:
            # Remove all other HUD times, including every future reading. Invert the
            # label sent to the solver. The HUD-derived class must win unchanged.
            a = sensors(k)
            backup = a.copy()
            try:
                a.clear()
                a.update({i: backup[i] for i in range(t - 120, t + 1, 6)})
                rec = one((k, t, "g"), 21, True, True)
                before = list(obs[k, t].values())
                assert rec[2] == "f" and rec[3] == "fit"
                assert np.allclose(
                    [float(v) for v in before[4:-2]], rec[4:-2], rtol=1.0e-6, atol=1.0e-6
                )
            finally:
                a.clear()
                a.update(backup)
        print("Replayed 13 queries with opposite manual class and restricted HUD.")
    doc = (D / "index.html").read_text(encoding="utf8")
    sets = json.JSONDecoder().raw_decode(doc.split("const sets=", 1)[1])[0]
    assert list(map(len, sets)) == [13, 16, 18, 46, 24, 24]
    for sub in sets:
        for r in sub:
            assert r["good"] == ok(obs[r["k"], r["t"]])
            for point in r["p"].values():
                assert abs(np.linalg.norm(np.subtract(point[:2], r["ref"])) - point[-1]) < 0.002
    print("All score and data checks passed.")


if __name__ == "__main__":
    run("--replay" in sys.argv)
