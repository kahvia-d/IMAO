"""Compare --zoom-sweep logs at the same scene and pose. Diagnostic only.

The first run supplies a per-notch reference. Never infer missing observations
from adjacent positions or promote a rejected run to a usable calibration.
"""
import argparse
import csv
import math
from pathlib import Path
from statistics import mean, median


def read_run(root):
    with (root / "zoom.csv").open(encoding="ascii", newline="") as source:
        rows = list(csv.DictReader(source))
    if not rows or any(None in r or None in r.values() for r in rows):
        raise ValueError(f"{root}: missing or truncated row")
    status = (root / "diagnostic.log").read_text(encoding="utf-8").splitlines()[-1]
    pending = set()
    seen = set()
    samples = []
    for row in rows:
        key = row["phase"], int(row["sent"])
        event = row["event"]
        if event == "sent":
            if key in seen:
                raise ValueError(f"{root}: duplicate request {key}")
            pending.add(key)
            seen.add(key)
            continue
        if event != "initial":
            if event not in ("moved", "unchanged", "rejected") or key not in pending:
                raise ValueError(f"{root}: unexpected observation {key}")
            pending.remove(key)
        for col in ("x", "y", "heading"):
            row[col] = float(row[col])
            if not math.isfinite(row[col]):
                raise ValueError(f"{root}: invalid observation {key}")
        samples.append(row)
    if not samples:
        raise ValueError(f"{root}: no observations")
    return samples, status, sorted(pending)


def compare(roots):
    reference = {}
    report = []
    for index, root in enumerate(roots):
        samples, status, pending = read_run(root)
        print(root.name, status, "unobserved requests", pending)
        size = {(int(r["width"]), int(r["height"])) for r in samples}
        if len(size) != 1 or (index and size != reference_size):
            raise ValueError("need one common client resolution")
        reference_size = size
        center = next(iter(size))[0] / 2
        home = [r for r in samples if r["phase"] == "home"]
        inward = [r for r in samples if r["phase"] == "in"]
        # Only estimate fractional travel if both endpoint probes agreed.
        if any([r["event"] for r in seq[-2:]] != ["unchanged"] * 2 for seq in (home, inward)):
            raise ValueError(f"{root}: inward sweep missing an endpoint")
        a, b = home[-1]["x"] - center, inward[-1]["x"] - center
        if not 0 < abs(a) < abs(b) or a * b <= 0:
            raise ValueError(f"{root}: invalid zoom geometry")

        def progress(r):
            return 100 * (1 - a / (r["x"] - center)) / (1 - a / b)

        for phase, origin in (("in", home[-1]), ("out", inward[-1])):
            data = [r for r in samples if r["phase"] == phase]
            if not data:
                continue
            steps = []
            x_errors = []
            prev = origin
            for r in data:
                key = phase, int(r["sent"])
                moved = r["event"] == "moved"
                match = reference.get(key) if index and moved else None
                if not index and moved:
                    reference[key] = r
                if match:
                    x_errors.append(abs(r["x"] - match["x"]))
                delta = abs(progress(r) - progress(prev))
                if moved:
                    steps.append((key[1], delta))
                report.append(dict(run=root.name, status=status, phase=phase, sent=key[1],
                                   event=r["event"], x=r["x"], y=r["y"],
                                   dx=round(r["x"] - prev["x"], 4), dy=round(r["y"] - prev["y"], 4),
                                   progress_pct=round(progress(r), 4), step_pct=round(delta, 4),
                                   x_error_px=round(r["x"] - match["x"], 4) if match else "",
                                   y_error_px=round(r["y"] - match["y"], 4) if match else ""))
                prev = r
            large = []
            if len(steps) >= 5:
                typical = median(v for _, v in steps)
                large = [n for n, v in steps if v > 1.5 * typical]
            print(f"  {phase}: moved={len(steps)} large_steps={large}", end="")
            if x_errors:
                print(f" paired={len(x_errors)} mean_abs_x_px={mean(x_errors):.3f}", end="")
            print()
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--csv", type=Path, help="new diagnostic output file")
    args = parser.parse_args()
    results = compare(args.runs)
    if args.csv:
        with args.csv.open("x", encoding="utf-8-sig", newline="") as out:
            writer = csv.DictWriter(out, fieldnames=list(results[0]))
            writer.writeheader()
            writer.writerows(results)
