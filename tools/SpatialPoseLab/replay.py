"""Run at the repository root after entering the development environment.
Unpack the lab snapshot there to recover the CSV inputs. No network or client needed.
Use 'python -B tools/SpatialPoseLab/replay.py --full' to rebuild frame data.
Use '--rerun-reference' only with the December 25 standalone live.exe replay harness.
"""

import argparse
import os
import subprocess
import sys
from pathlib import Path

for var in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS"):
    os.environ[var] = "1"
from lab import OUT, np, rows


def run(script, *options):
    subprocess.run(
        [sys.executable, "-B", str(Path(__file__).with_name(script + ".py")), *options], check=True
    )


def verify():
    from rotation import rays, basis, consensus
    from lab import PRINCIPAL, FOCAL

    # Synthetic upright rotation must recover both signed angles in both turn directions.
    for h, p, H, P in [(32, -9, 47, -16), (355, 6, 340, -12)]:
        x = np.array([[i, j] for i in range(250, 1000, 50) for j in range(90, 260, 50)], float)
        y = rays(x) @ basis(h, p) @ basis(H, P).T
        uv = PRINCIPAL + FOCAL * y[:, :2] / y[:, 2, None] * [1, -1]
        sol = consensus(x, uv, H - h)
        assert sol is not None and np.allclose(sol[:2], [p, P], atol=1e-6)
        assert consensus(x, x, 0) is None
    import csv

    for pool in ["Q", "C"]:
        with (OUT / f"pairs-{pool}.csv").open() as inp:
            for row in csv.DictReader(inp):
                assert 12 <= int(row["frame"]) - int(row["ref"]) <= 840
    for file, n in [("paired-Q", 46), ("paired-Q-ABC", 46), ("score-C-AB", 24)]:
        a = rows(file)
        assert len(a) == n and len(set(a[:, 0])) == n and np.isfinite(a[:, :3]).all()
        assert np.array_equal(np.isfinite(a[:, 6]), np.isfinite(a[:, 7:9]).all(axis=1))
    with (OUT / "paired-flight.csv").open() as src:
        assert len({(v["clip"], v["frame"]) for v in csv.DictReader(src)}) == 37
    print("Checked signed rotations, observation order and all 107 annotations.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--full", action="store_true", help="Extract the cached images and recompute geometry."
    )
    parser.add_argument("--rerun-reference", action="store_true")
    parser.add_argument(
        "--report", action="store_true", help="Embed the saved grayscale crops in the HTML."
    )
    args = parser.parse_args()
    if args.full:
        run("lab")
        run("features")
        run("panels", "Q", "ABC")
        run("recover", "Q")
        run("recover", "ABC")
        run("recover", "Q", "ABC")
        run("holdout")
        run("flight_frames")
        run("flight")
        run("constrained")
    if args.rerun_reference:
        run("reference")
    run("score")
    run("flight_score")
    run("comparison")
    verify()
    if args.report or args.full:
        run("review")
