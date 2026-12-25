"""Run deterministic controls after producing both passes on all six clips."""

import struct
import tempfile
from pathlib import Path

import numpy as np
from belief import CLIPS, OUT, collect, infer, read_bank, table
from burst import wanted
from run import launch
from verify import equal
from audit import PICK
from vertical import simulate
from settle import smooth
from belief import breaks
from orbit import simulation

VARIANT = PICK.removeprefix("pool-")


def cutoff(k, start, finish, mask):
    # Truncate *all* inputs. Begin at a segment reset so there is no state
    # carried over from a previous part of the recording.
    prefix = "mask-" if mask else ""
    a, d = collect(k, mask)
    use = (a.t >= start * 60) & (a.t < finish * 60)
    idx = np.flatnonzero(use)
    lo, hi = idx[0], idx[-1] + 1
    assert lo == 0 or a.t[lo] - a.t[lo - 1] > 15
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        tmp = Path(folder)
        obs = tmp / f"{k}.obs"
        obs.write_bytes((OUT / obs.name).read_bytes()[44 * lo : 44 * hi])
        tape = tmp / f"{prefix}{k}.lk"
        with (OUT / tape.name).open("rb") as fp, tape.open("wb") as dst:
            for i in range(hi):
                h = fp.read(20)
                _, n, m, _ = struct.unpack("<q3I", h)
                block = fp.read(16 * n + 12 * m)
                if i >= lo:
                    dst.write(h)
                    dst.write(block)
        rows = (OUT / f"{k}.patch").read_text().splitlines(keepends=True)
        (tmp / f"{k}.patch").write_text("".join(rows[lo:hi]))
        launch(obs, tmp / "one.csv", "bridge-visual", tape, tmp / "one.diag")
        first = table(tmp / "one.csv")
        diag = table(tmp / "one.diag")
        equal(a[use], first)
        equal(d[use], diag)
        bank = {tick: x for tick, x in read_bank(k).items() if start * 60 <= tick < finish * 60}
        signal, _ = infer(first, diag, VARIANT, bank)
        np.savetxt(tmp / "two.state", signal, fmt="%d %.8f %.8f %.8f %.8f")
        launch(obs, tmp / "two.csv", "bridge-kinetic", tape, tmp / "two.diag")
        equal(table(OUT / f"{prefix}{PICK}-{k}.csv")[use], table(tmp / "two.csv"))
        print("truncated replay passed", prefix + k, start, finish, len(signal), flush=True)


def controls():
    source = (OUT / "vision.cpp").read_text(encoding="utf8")
    assert "ReadInstrument" not in source and "gauge(" not in source and "forwardEvidence" in source
    total = 0
    for k in CLIPS:
        times, need = wanted(k)
        bank = read_bank(k)
        assert set(bank) == set(times[need]) and len(times) == CLIPS[k]
        for flag in [False, True]:
            prefix = "mask-" if flag else ""
            stem = OUT / f"{prefix}{PICK}-{k}"
            a, d = collect(k, flag)
            r = table(stem.with_suffix(".csv"))
            assert len(r) == len(a) == len(times)
            np.testing.assert_array_equal(times, r.t)
            assert (
                np.all(r.boost < 0) and np.all(r.steep == 0) and not np.any((r.source == 5) | (r.source == 7))
            )
            assert np.all(np.abs(r.follow[r.follow != -999]) < 70)
            saved = np.loadtxt(stem.with_suffix(".state"))
            assert np.all(saved[:, 2] == -1) and np.all(saved[a.h >= 0, 4] == 0)
            assert np.all((saved[:, 1] >= 55) & (saved[:, 1] <= 112))
            assert np.all(np.abs(np.diff(saved[:, 1]))[np.diff(times) == 2] <= 2.500001)
            # Retain only this run's own weak frames. Different masks must
            # never decide whether the other run can use an extra update.
            use = ((d.n <= 54) | (np.abs(d.tilt) > 0.65)) & (d.speed <= 17)
            own = {int(t): bank[t] for t in times[use] if t in bank}
            recomputed, _ = infer(a, d, VARIANT, own)
            np.testing.assert_allclose(recomputed, saved, rtol=0, atol=1e-7)
            for frac in [0.31, 0.76]:
                n = int(frac * len(times))
                limited, _ = infer(a[:n], d[:n], VARIANT, {t: v for t, v in own.items() if t <= times[n - 1]})
                np.testing.assert_allclose(limited, saved[:n], atol=1e-7, rtol=0)
            if not flag:
                # Extra display correction can only change the render copy.
                f = smooth(r, "pivot-compass")
                for c in r.dtype.names:
                    if c not in ("sx", "sy", "sz", "dh"):
                        np.testing.assert_array_equal(f[c], r[c])
                invalid = (r.eligible == 0) | (r.follow == -999) | (r.age > 0.2)
                for c in ("sx", "sy", "sz", "dh"):
                    np.testing.assert_array_equal(f[c][invalid], r[c][invalid])
                short = len(r) // 2
                equal(f[:short], smooth(r[:short], "pivot-compass"))
                # A discontinuous input must never retain a previous lens vote.
                j = int(np.flatnonzero((a.x != 0) & (a.age < 0.2) & (a.t > a.t[0] + 120))[0])
                while j + 1 < len(a) and a.t[j] / 60 - a.age[j] <= a.t[j - 1] / 60 - a.age[j - 1]:
                    j += 1
                alt = a.copy().view(np.recarray)
                alt.x[j] += 10000
                assert breaks(alt)[j]
                one, _ = infer(alt[j : j + 1], d[j : j + 1], VARIANT, {})
                full, _ = infer(alt[: j + 1], d[: j + 1], VARIANT, own)
                np.testing.assert_allclose(one[0], full[-1])
            total += len(a)
        print(k, len(times), len(bank), "two masks passed", flush=True)
    print("causal guidance observations", total, flush=True)
    cutoff("N", 206, 227, False)
    cutoff("Q", 228, 248, True)
    cutoff("A", 2, 23, False)
    simulation()
    simulate()
    print("PASS")


if __name__ == "__main__":
    controls()
