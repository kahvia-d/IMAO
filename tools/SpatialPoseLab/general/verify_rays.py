"""Independent algebra tests and time-truncated controls for optical observers."""

import tempfile
from drift import read_drift
from rays import adjusted
from peripheral import needed
from pathlib import Path
import struct
from rays import signal, sweep, read_turns, read_lift
from elevation import pairs
from peripheral import triggers, enhance
from belief import table, collect, OUT, CLIPS, breaks
from settle import SOURCE
from verify import equal
from run import launch
import numpy as np
from synthetic import axes
from elevation import recover, F
from peripheral import solve, p0, center


def test_elevation():
    rng = np.random.default_rng(9477)
    errors = []
    for pitch in (-45, -30, -20, -12, -6, 4, 15):
        for change in [-3, -1, 0, 2, 4]:
            for dz in [-5, 5]:
                p = rng.uniform([-340, -220], [340, 195], (520, 2))
                p = p[abs(p[:, 0]) > 85]
                a = axes(0, pitch - change)
                b = axes(0, pitch)
                z = rng.uniform(32, 145, (len(p), 1))
                local = np.column_stack([p / F, np.ones(len(p))]) * z
                world = local @ a - 6.3 * a[2]
                vec = (world - np.array([0, 0, dz]) + 6.3 * b[2]) @ b.T
                q = vec[:, :2] * F / vec[:, 2:]
                exact = recover(p, q, dz)
                noisy = q + rng.normal(0, 0.36, q.shape)
                noisy[::9] += rng.normal(0, 8, noisy[::9].shape)
                obs = recover(p, noisy, dz)
                errors.append([abs(exact[0] - pitch), abs(obs[0] - pitch), abs(obs[1] - change)])
    print("vertical 70", np.percentile(errors, [50, 90, 100], axis=0))
    assert len(errors) == 70 and np.max(errors, axis=0)[0] < 0.01 and np.max(errors, axis=0)[1] < 0.6


def test_sweep():
    rng = np.random.default_rng(9651)
    errors = []
    n = 0
    for initial in [-62, -52, -40, -20, 8]:
        for change in [-6, -2, 0, 2]:
            for turn in [-13, -6, 7, 15]:
                for right in [-8, 0, 8]:
                    n += 1
                    data = []
                    for j in range(6):
                        a = axes(0, initial + change * j / 6)
                        b = axes(turn / 6, initial + change * (j + 1) / 6)
                        p = p0[::2] - center
                        z = rng.uniform(68, 145, (len(p), 1))
                        local = np.column_stack([p / F, np.ones(len(p))]) * z
                        world = local @ a - 6.3 * a[2]
                        vec = (world - right / 60 * axes(turn / 12, 0)[0] + 6.3 * b[2]) @ b.T
                        q = vec[:, :2] * F / vec[:, 2:]
                        q += rng.normal(0, 0.26, q.shape)
                        q[::6] += rng.normal(0, 8, q[::6].shape)
                        data.append(solve(p, q))
                    v = sweep(np.asarray(data), turn, right, 100)
                    raw = sweep(np.asarray(data), turn, 0, 1.0e8)
                    if v is not None and raw is not None:
                        errors.append([abs(v - initial - change), abs(raw - initial - change)])
    print("orbit", len(errors), n, np.percentile(errors, [50, 90, 100], axis=0))
    assert (
        len(errors) > 210
        and np.percentile(errors, 90, axis=0)[0] < 1.0
        and np.argmax(np.median(errors, axis=0)) == 1
    )


def mask_control():
    rng = np.random.default_rng(3765)
    image = rng.integers(0, 256, (540, 960), dtype=np.uint8)
    altered = image.copy()
    altered[116:333, 210:341] = 255
    altered[116:333, 615:750] = 0
    np.testing.assert_array_equal(enhance(image), enhance(altered))


def check(k, mask):
    pref = "mask-" if mask else ""
    a, _ = collect(k, mask)
    normal = table(OUT / f"{pref}{SOURCE}-{k}.csv")
    if not mask:
        equal(normal, table(OUT / f"ray-control-{k}.csv"))
    bank = read_turns(k)
    outer, center = read_lift(k), read_lift(pref + k, ".inner")
    assert set(triggers(a)) == set(bank)
    allowed = {tuple(r) for r in pairs(a)}
    assert set(map(tuple, outer[:, :3])) == allowed
    assert set(map(tuple, center[:, :3])) <= allowed
    assert np.all(np.isfinite(outer)) and np.all(np.isfinite(center))
    assert np.all(outer[:, 1] < outer[:, 0]) and np.all(center[:, 1] < center[:, 0])
    v = signal(a, bank, outer, center, "parallax")
    drift = read_drift(k)
    reduced = {t: bank[t] for t in needed(a)}
    np.testing.assert_array_equal(signal(a, reduced, outer, center, "parallax"), v)
    combined = adjusted(a, bank, outer, center, drift)
    np.testing.assert_allclose(
        combined, np.loadtxt(OUT / f"{pref}ray-shear-{k}.rays"), atol=1e-7, rtol=0
    )
    np.testing.assert_array_equal(combined[:, 2], v[:, 2])
    assert np.max(abs(combined[:, 1] - v[:, 1])) < 10
    print("kept", pref + k, len(reduced), "of", len(bank), "turns")
    np.testing.assert_allclose(v, np.loadtxt(OUT / f"{pref}ray-parallax-{k}.rays"), atol=1.0e-7, rtol=0)
    assert not np.any((v[:, 1] != -999) & (v[:, 2] != -999))
    assert (v[breaks(a), 1:] == -999).all()
    for fraction in (0.27, 0.56, 0.88):
        n = int(len(a) * fraction)
        end = a.t[n - 1]
        partial = signal(
            a[:n],
            {t: x for t, x in bank.items() if t <= end},
            outer[outer[:, 0] <= end],
            center[center[:, 0] <= end],
            "parallax",
        )
        np.testing.assert_array_equal(partial, v[:n])
        trimmed = adjusted(
            a[:n],
            {t: y for t, y in bank.items() if t <= end},
            outer[outer[:, 0] <= end],
            center[center[:, 0] <= end],
            {t: y for t, y in drift.items() if t <= end},
        )
        np.testing.assert_array_equal(trimmed, combined[:n])
    for mode in ["parallax", "chain", "shear"]:
        r = table(OUT / f"{pref}ray-{mode}-{k}.csv")
        assert len(r) == len(a) == CLIPS[k]
        for c in ["x", "y", "z", "age", "h", "t", "ofov", "eligible"]:
            np.testing.assert_array_equal(normal[c], r[c])
        assert np.all(r.boost < 0) and np.all(r.steep == 0)
        assert (abs(r.follow[r.follow != -999]) < 70).all()
        lift = (r.follow != -999) & (normal.follow == -999) & (v[:, 2] != -999)
        assert np.all((r.age[lift] <= 0.200001) & (r.speed[lift] < 3) & (r.inliers[lift] >= 16))
    print("checked", pref + k, len(a), len(bank), len(outer), len(center), flush=True)
    return len(a)


def truncate(k, flag, start, finish):
    pref = "mask-" if flag else ""
    a, _ = collect(k, flag)
    use = (a.t >= start * 60) & (a.t < finish * 60)
    ii = np.flatnonzero(use)
    lo, hi = ii[0], ii[-1] + 1
    assert not lo or a.t[lo] - a.t[lo - 1] > 14
    bank = {t: q for t, q in read_turns(k).items() if start * 60 <= t <= a.t[hi - 1]}

    def restrict(data):
        return data[(data[:, 0] <= a.t[hi - 1]) & (data[:, 1] >= a.t[lo])]

    v = signal(
        a[use], bank, restrict(read_lift(k)), restrict(read_lift(pref + k, ".inner")), "parallax"
    )
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        work = Path(temp)
        obs = work / f"{k}.obs"
        obs.write_bytes((OUT / obs.name).read_bytes()[44 * lo : 44 * hi])
        tape = work / f"{pref}{k}.lk"
        with (OUT / tape.name).open("rb") as fp, tape.open("wb") as dst:
            for i in range(hi):
                h = fp.read(20)
                _, n, m, _ = struct.unpack("<q3I", h)
                block = fp.read(16 * n + 12 * m)
                if i >= lo:
                    dst.write(h + block)
        rows = (OUT / f"{k}.patch").read_text().splitlines(keepends=True)
        (work / f"{k}.patch").write_text("".join(rows[lo:hi]))
        np.savetxt(work / "focus.rays", v, fmt="%d %.8f %.8f")
        rows = (OUT / f"{pref}{SOURCE}-{k}.state").read_text().splitlines(keepends=True)
        (work / "focus.state").write_text("".join(rows[lo:hi]))
        for mode, op in [("parallax", "parallax"), ("chain", "consensus")]:
            launch(obs, work / "focus.csv", "bridge-" + op, tape, work / "focus.diag")
            equal(table(OUT / f"{pref}ray-{mode}-{k}.csv")[use], table(work / "focus.csv"))
        drift = {t: z for t, z in read_drift(k).items() if start * 60 <= t - 6 and t <= a.t[hi - 1]}
        latest = adjusted(
            a[use], bank, restrict(read_lift(k)), restrict(read_lift(pref + k, ".inner")), drift
        )
        np.savetxt(work / "focus.rays", latest, fmt="%d %.8f %.8f")
        launch(obs, work / "focus.csv", "bridge-parallax", tape, work / "focus.diag")
        equal(table(OUT / f"{pref}ray-shear-{k}.csv")[use], table(work / "focus.csv"))
        print("native cutoff", pref + k, start, finish, len(v), flush=True)


if __name__ == "__main__":
    test_elevation()
    test_sweep()
    mask_control()
    total = sum(check(k, mask) for k in CLIPS for mask in [False, True])
    truncate("N", False, 22, 38.2)
    truncate("N", True, 108, 144)
    truncate("N", False, 206, 226.1)
    truncate("A", False, 2, 20)
    truncate("M", False, 238, 288.2)
    print("PASS", total)
