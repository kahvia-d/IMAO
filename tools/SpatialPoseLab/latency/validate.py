"""Validate frozen observations, causality and display deadlines after the run."""

from grade import *
from pathlib import Path


def audit():
    total = 0
    for k in CLIPS:
        a = readout("matched", "base", k)
        ref = read("live-restore", k)
        total += len(a)
        for name in "t x y z age h eligible follow".split():
            np.testing.assert_allclose(a[name], ref[name], rtol=0, atol=0.00002, err_msg=k + name)
        for name in "ofov ooff sx sy sz dh".split():
            mask = a.follow != -999
            np.testing.assert_allclose(
                a[name][mask], ref[name][mask], rtol=0, atol=0.00002, err_msg=k + name
            )
        for mode, d in [
            ("one", 1),
            ("two", 2),
            ("four", 4),
            ("six", 6),
            ("eight", 8),
            ("hold4", 4),
        ]:
            x = readout("primary", mode, k)
            if not np.all(x.shortWait == d) or not np.all(x.turnWait == d):
                raise ValueError((mode, k, "latency changed"))
        first = readout("primary", "noaux", k)
        beyond = readout("primary", "eight", k)
        np.testing.assert_array_equal(first.follow, beyond.follow)
        for mode in policies:
            a = readout("primary", mode, k)
            if not np.isfinite(a.follow).all() or np.any(a.lag > 7) or np.any(a.replayed > 7):
                raise ValueError(("late delivery", k, mode))
            starts = np.flatnonzero(a.reset)
            for j in starts:
                np.testing.assert_array_equal(
                    a.follow[j : j + min(1, len(a) - j)], first.follow[j : j + 1]
                )
    if total != sum(CLIPS.values()):
        raise ValueError(total)
    for k in "NM":
        for label in ["clear", "wide", "arcs", "gap", "skip", "holes", "adapt"]:
            a = readout(label, "base", k)
            b = readout(label, "two", k)
            if np.any(b.shortWait != 2):
                raise ValueError((label, k, "unmatched delay"))
            if label in ["holes", "adapt"]:
                orig = "gap" if label == "holes" else "skip"
                np.testing.assert_array_equal(a.t, readout(orig, "base", k).t)
            for m in ["wait", "hold", "hold4", "two"]:
                u = readout(label, m, k)
                if np.any(u.lag > 7):
                    raise ValueError("old correction")
        x = readout("clear", "base", k)
        for key in ["real", "repeat", "black", "fast", "again", "shade", "after"]:
            w = np.load(LAB / f"{key}-wall-{k}.npy")
            y = readout(key, "hold", k)
            np.testing.assert_array_equal(w[:, 0], y.t)
            np.testing.assert_array_equal(y.t, x.t)
            jobs = np.load(LAB / f"{key}-jobs-{k}.npy")
            delay = jobs[:, 2] - jobs[:, 0]
            delivered = jobs[:, 4] == 1
            if np.any(((delay < 2) | (delay > 14)) & delivered):
                raise ValueError("causality")
            np.testing.assert_array_equal(y.x, x.x)
            if (w[:, 2] < 0).any() or (w[:, 3] < w[:, 2]).any():
                raise ValueError("timer")
    ref = np.asarray([r[-1] for r in evaluate("live-restore", "QCBNMA")])
    val = np.asarray([r[-1] for r in errors("matched", "base", "QCBNMA")])
    np.testing.assert_allclose(ref, val, rtol=0, atol=0.0001, equal_nan=True)
    print(
        total,
        "matched sensor states,",
        len(ref),
        "reference errors, queue bounds and timing verified",
    )


def prefix(label, k):
    x = readout(label, "base", k)
    for mode in policies:
        a = readout(label, mode, k)
        b = readout("cut-" + label, mode, k)
        for name in [
            "follow",
            "permitted",
            "t",
            "ray",
            "vertical",
            "sides",
            "halves",
            "decision",
            "lag",
        ]:
            if mode in (
                "split",
                "queue",
                "deadline",
                "hold",
                "holdLost",
                "holdBurst",
                "lost",
                "burst",
            ) and name not in ["t", "ray", "vertical", "sides", "halves"]:
                continue
            np.testing.assert_allclose(
                a[name][: len(b)], b[name], rtol=0, atol=1.0e-6, err_msg=mode + name
            )
    print("prefix", label, k, len(b))


if __name__ == "__main__":
    audit()
    prefix("wide", "M")
