"""Check cache parity, cold starts, causality, and known-motion controls."""

import csv
from pathlib import Path
import tempfile
import numpy as np

from run import OUT, COUNT, SAMPLE, launch
from measure import read, pixel, references, GOALS, evaluate, FIELD
from synthetic import CASES
from patches import patches, solve
import cv2 as cv


def equal(left, right):
    assert left.dtype.names == right.dtype.names and left.shape == right.shape
    for c in left.dtype.names:
        if c != "cost":
            np.testing.assert_allclose(left[c], right[c], atol=1e-7, rtol=1e-7, err_msg=c)


def load(path):
    return np.genfromtxt(path, names=True, delimiter=",").view(np.recarray)


def cold(d):
    # Recompute tracks from raw pixels in the on-foot part of Q, not from the flight.
    clip = OUT / "walk.raw"
    if (OUT / "Q.frames").is_file():
        all_frames = np.memmap(OUT / "Q.frames", dtype="u1", mode="r").reshape(-1, SAMPLE)
        ticks = all_frames[:, :4].copy().view("<i4")[:, 0]
        all_frames[(ticks >= 136 * 60) & (ticks < 150 * 60)].tofile(clip)
    frames = np.memmap(clip, dtype="u1", mode="r").reshape(-1, SAMPLE)
    times = frames[:, :4].copy().view("<i4")[:, 0]
    out = []
    for stop in [150, 143]:
        b = frames[(times >= 136 * 60) & (times < stop * 60)]
        b.tofile(d / "walk.frames")
        b[:, :44].tofile(d / "walk.obs")
        launch(d / "walk.frames", d / "trace.csv", "masked", d / "walk.lk", d / "trace.diag")
        counts = load(d / "trace.diag").n
        with (d / "walk.patch").open("w") as fp:
            prev = None
            for row, n in zip(b, counts):
                curr = patches(row[44:].reshape(384, 890))
                data = solve(prev, curr) if prev is not None and n <= 42 else (0, 0, 0, 0)
                print(int(row[:4].view("<i4")[0]), *data, file=fp)
                prev = curr
        for tag in ["guarded", "visual", "bridge-visual", "bridge-guarded"]:
            launch(d / "walk.obs", d / "pose.csv", tag, d / "walk.lk", d / "pose.diag")
            a = load(d / "pose.csv")
            if stop == 143:
                equal(load(OUT / f"walk-{tag}.csv")[: len(a)], a)
                continue
            (OUT / f"walk-{tag}.csv").write_bytes((d / "pose.csv").read_bytes())
            ok = a.follow != -999
            assert len(a) == 420 and not ok[0] and ok.any() and not np.any(a.boost >= 0)
            errors = []
            for g, t, xy in references("Q"):
                if not 136 * 60 <= t < 150 * 60:
                    continue
                r = a[a.t == t][0]
                h = a[(a.t <= t) & (a.t >= t - 6) & (a.h >= 0)]
                p = pixel(r, GOALS[g], h.h[-1]) if len(h) > 0 else None
                errors.append(np.nan if p is None else np.linalg.norm(p - xy))
            out.append([tag, sum(ok), (a.t[ok][0] / 60 - 136), *errors])
    print("walk (valid updates, first pose seconds, errors at 136/138/142/144/146)", out)
    with (OUT / "walk.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow("mode valid first err136 err138 err142 err144 err146".split())
        w.writerows(out)


def prefix_test():
    # Stop the observation, feature, and registration streams inside the rainy sequence.
    import struct

    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        d = Path(folder)
        for prefix in ["", "mask-"]:
            tag = prefix + "bridge-guarded"
            a = read(tag, "N")
            limit = int((a.t < 227 * 60).sum())
            key = prefix + "N.lk"
            with (OUT / key).open("rb") as tape, (d / key).open("wb") as fp:
                for _ in range(limit):
                    header = tape.read(20)
                    stamp, pairs, marks, keyframe = struct.unpack("<q3I", header)
                    fp.write(header)
                    fp.write(tape.read(16 * pairs + 12 * marks))
            (d / "cut.obs").write_bytes((OUT / "N.obs").read_bytes()[: limit * 44])
            lines = (OUT / "N.patch").read_text().splitlines(keepends=True)
            (d / "N.patch").write_text("".join(lines[:limit]))
            launch(d / "cut.obs", d / "cut.csv", "bridge-guarded", d / key, d / "cut.diag")
            equal(a[:limit], load(d / "cut.csv"))
    print("PASS: rain prefix through 226 s", limit)


def checks():
    cv.setNumThreads(1)
    prefix_test()
    code = (OUT / "vision.cpp").read_text(encoding="utf8")
    assert "ReadInstrument" not in code and "gauge(" not in code and "LookupAnchor" not in code
    for k, n in COUNT.items():
        base = read("trace", k)
        assert len(base) == n
        equal(base, read("fixed", k))
        if k in "QCB":
            equal(base, load(OUT.parent / f"field-102935/no-instrument/none-{k}.csv"))
        for tag in [
            "visual",
            "guarded",
            "mask-visual",
            "mask-guarded",
            "travel",
            "geometry",
            "masked",
            "bridge-travel",
            "bridge-guarded",
            "bridge-visual",
            "mask-bridge-visual",
            "mask-bridge-guarded",
        ]:
            a = read(tag, k)
            np.testing.assert_array_equal(a.t, base.t)
            assert np.all(a.steep == 0)
            if tag.endswith("visual") or tag in ("geometry", "masked"):
                assert np.all(a.boost < 0)
            assert np.all(np.isfinite(a.follow)) and np.all(np.abs(a.follow[a.follow != -999]) < 70)
        for prefix, baseline in [("", "fixed"), ("mask-", "masked")]:
            with tempfile.TemporaryDirectory(dir=OUT) as folder:
                d = Path(folder)
                with (OUT / f"{k}.obs").open("rb") as inp:
                    (d / "first.obs").write_bytes(inp.read(44 * 90))
                launch(d / "first.obs", d / "first.csv", "fixed", OUT / f"{prefix}{k}.lk", d / "first.diag")
                equal(read(baseline, k)[:90], load(d / "first.csv"))
    # Verify independent reprojection using the frozen official field score.
    orig = list(csv.DictReader((FIELD / "score-candidate.csv").open()))
    lookup = {(r["clip"], int(r["frame"])): float(r["error"]) for r in orig}
    assert len(lookup) == 233
    rows = evaluate("hud", "QCBN")
    np.testing.assert_allclose(
        [r[-1] for r in rows], [lookup[r[1], r[3]] for r in rows], atol=0.01, equal_nan=True
    )

    # Report common projections separately to avoid rewarding missing points.
    def errors(tag):
        return np.array([r[-1] for r in evaluate(tag, "QCBNM")])

    for baseline, variant in [
        ("hud", "bridge-guarded"),
        ("fixed", "bridge-visual"),
        ("masked", "mask-bridge-guarded"),
    ]:
        x, y = errors(baseline), errors(variant)
        assert x.size == y.size == 249
        common = np.isfinite(x + y)
        print(
            baseline,
            variant,
            "paired",
            sum(common),
            "better/worse by >0.1 px",
            sum(y + 0.1 < x),
            sum(x + 0.1 < y),
            "P50/P90",
            np.round(np.percentile([x[common], y[common]], [50, 90], axis=1).T, 1),
        )
        print("first 233 without slope: hits <100", sum(x[:233] < 100), sum(y[:233] < 100))
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        cold(Path(folder))
    with (OUT / "synthetic.csv").open() as f:
        tests = {(r["tag"], r["case"]): r for r in csv.DictReader(f)}
    for tag in ["guarded", "visual"]:
        for c in CASES:
            r = tests[tag, c]
            if c == "static":
                assert int(r["valid"]) == 0
            elif c in ["pan74", "pan90", "steep", "zoom"]:
                assert int(r["valid"]) == 45 and float(r["pitchMAE50"]) < 1 and float(r["fovMAE50"]) < 3
        # These clips intentionally expose ambiguous straight-line focal lengths.
        assert max(float(tests[tag, c]["fovMAE50"]) for c in ["straight74", "straight90"]) >= 10
    print("PASS: trace parity, masked prefix, 233 reference scores, cold start, known-motion controls")


if __name__ == "__main__":
    checks()
