"""Known-pose controls. Use identical flow-cache records for all estimators."""

from pathlib import Path
import csv
import os
import struct
import subprocess
import sys
import numpy as np

OUT = Path("out/pose-general-1225")
CASES = ("pan74", "pan90", "steep", "straight74", "straight90", "zoom", "static")
N = 120


def axes(yaw, pitch):
    a, b = np.radians([yaw, pitch])
    sa, ca, sb, cb = np.sin(a), np.cos(a), np.sin(b), np.cos(b)
    return np.array([[ca, -sa, 0], [sa * sb, ca * sb, -cb], [sa * cb, ca * cb, sb]])


def camera(case, t):
    pan = case.startswith("pan") or case in ("zoom", "steep")
    angle = -58 if case == "steep" else -15
    pitch = angle + (3 * np.sin(t * 2.3) if pan else 0)
    yaw = 15 + (14 * np.sin(t * 1.7) if pan else 0)
    fov = 90 if case.endswith("90") else 74
    if case == "zoom":
        fov = 74 + 16 * np.clip((t - 1.5) * 2, 0, 1)
    R = axes(yaw, pitch)
    pivot = np.array([1000.0, 2000.0, 500.6])
    if case.startswith("straight"):
        pivot += 26 * t * R[2]
    return pivot, R, yaw, pitch, fov


def make():
    # Feature and observation streams are sufficient. No placeholder images.
    rng = np.random.default_rng(22)
    with (OUT / "S.obs").open("wb") as stream, (OUT / "S.lk").open("wb") as lk:
        for g, case in enumerate(CASES):
            pivot, R, *_ = camera(case, 0.0)
            uv = rng.uniform([-0.78, -0.45, 1], [0.78, 0.23, 1], (360, 3))
            xyz = pivot - 6.3 * R[2] + (uv * rng.uniform(45, 350, (360, 1))) @ R
            previous = {}
            for j in range(N):
                tick = (g + 1) * 300 + 2 * j
                pivot, R, yaw, pitch, fov = camera(case, j / 30)
                q = (xyz - pivot + 6.3 * R[2]) @ R.T
                p = q[:, :2] / np.maximum(0.01, q[:, 2:]) * (640 / np.tan(np.radians(fov * 0.5))) + [
                    429.5,
                    299.5,
                ]
                p += rng.normal(0, 0.08, p.shape)
                visible = np.all((p > [6, 6]) & (p < [884, 378]), axis=1) & (q[:, 2] > 0)
                curr = {int(i): p[i] for i in np.flatnonzero(visible)}
                pairs = np.array([(*previous[i], *v) for i, v in curr.items() if i in previous], dtype="<f4")
                key = int(tick % 6 == 0)
                lk.write(
                    struct.pack(
                        "<q3I", 20_000_000_000 + (tick * 1_000_000 // 60) * 1000, len(pairs), len(curr), key
                    )
                )
                lk.write(pairs.tobytes())
                for i, xy in curr.items():
                    lk.write(struct.pack("<I2f", i, *xy))
                previous = curr
                values = (pivot[0], -pivot[1], round(pivot[2] - 0.6), 1.0, yaw) if key else (0, 0, 0, 0, -1)
                stream.write(struct.pack("<i5d", tick, *values))


def test(tags):
    make()
    env = dict(os.environ)
    env["PATH"] = str(Path("x64/Release").resolve()) + os.pathsep + env["PATH"]
    results = []
    for tag in tags:
        dest = OUT / f"{tag}-S.csv"
        subprocess.run(
            [OUT / "lab.exe", OUT / "S.obs", dest, tag, OUT / "S.lk", OUT / f"{tag}-S.diag"],
            env=env,
            check=True,
        )
        a = np.genfromtxt(dest, names=True, delimiter=",").view(np.recarray)
        assert len(a) == N * len(CASES)
        print(tag, end=" ")
        for i, case in enumerate(CASES):
            b = a[i * N + 75 : (i + 1) * N]
            ok = b.follow != -999
            truth = np.array([camera(case, j / 30)[-2:] for j in range(75, N)])
            pe, fe = (
                np.median(np.abs(x[ok] - truth[ok, c])) if any(ok) else np.nan
                for c, x in enumerate([b.follow, b.ofov])
            )
            if case == "static" and any(ok):
                raise ValueError("static view claimed an absolute pose")
            results.append([tag, case, len(b), int(sum(ok)), pe, fe])
            print(f"{case} {sum(ok)}/{pe:.1f}/{fe:.1f}", end=" ")
        print()
    with (OUT / "synthetic.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow("tag case n valid pitchMAE50 fovMAE50".split())
        w.writerows(results)


if __name__ == "__main__":
    test(sys.argv[1:] or ["fixed", "travel", "geometry", "guarded", "visual"])
