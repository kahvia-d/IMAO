"""Run isolated guide processes serially. Never attach to a live IMao instance."""
import argparse
import csv
import ctypes
import hashlib
import json
import math
from pathlib import Path
import shutil
from statistics import median
import subprocess
import time

import psutil

MIB = 1024 ** 2


def qpc():
    tick, rate = ctypes.c_longlong(), ctypes.c_longlong()
    if not (ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(tick)) and
            ctypes.windll.kernel32.QueryPerformanceFrequency(ctypes.byref(rate))):
        raise ctypes.WinError()
    return tick.value * 1000.0 / rate.value


def percentile(values, p):
    return sorted(values)[math.ceil(p * len(values)) - 1]


def verify(trace, data, name):
    expected = [(0, -1, "ready")]
    for cycle in (1, 2):
        for i, row in enumerate(data):
            expected.append((cycle, i, "photo" if row["Pictures"] else "text"))
            if not i:
                if len(row["Pictures"]) > 1:
                    expected.append((cycle, i, "page"))
                expected += [(cycle, i, stage) for stage in ("large", "return")]
        expected += [(cycle, -1, stage) for stage in ("hidden", "idle")]
    expected.append((2, -1, "closed"))
    if expected != [(int(row["cycle"]), int(row["index"]), row["stage"]) for row in trace]:
        raise RuntimeError("Incomplete trace: " + name)
    if any(float(row["working"]) <= 0 or float(row["commit"]) <= 0 for row in trace):
        raise RuntimeError("Missing memory measurement: " + name)
    if name == "native":
        for row in trace:
            blank = row["stage"] in ("text", "hidden", "idle", "closed", "ready")
            if (int(row["pixels"]) == 0) != blank:
                raise RuntimeError("Unexpected pixel lifetime")


def run(exe, name, pair, folder, out, data):
    prefix = f"{pair}-{name}"
    info = subprocess.STARTUPINFO()
    info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    info.wShowWindow = subprocess.SW_HIDE
    samples = []
    start = qpc()
    with subprocess.Popen([exe, "--guide-benchmark", folder], startupinfo=info) as proc:
        try:
            child = psutil.Process(proc.pid)
            while proc.poll() is None:
                if qpc() - start > 120000:
                    raise TimeoutError(prefix)
                try:
                    m = child.memory_info()
                    cpu = child.cpu_times()
                    if m.rss:
                        samples.append((qpc(), m.rss, m.private, m.peak_wset, cpu.user + cpu.system))
                except psutil.NoSuchProcess:
                    if proc.wait(timeout=1):
                        raise
                    break
                time.sleep(.01)
            if proc.returncode or not samples:
                raise RuntimeError(f"{prefix} exit={proc.returncode}, check harness error log")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    raw = out / f"{prefix}.csv"
    shutil.copyfile(folder / f"{name}.csv", raw)
    with (out / f"{prefix}-samples.csv").open("w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["tick_ms", "working", "commit", "peak_working", "cpu_seconds"])
        writer.writerows(samples)
    with raw.open(encoding="utf-8-sig") as f:
        trace = list(csv.DictReader(f))
    verify(trace, data, name)
    if not (start < float(trace[0]["tick_ms"]) < float(trace[-1]["tick_ms"]) <= qpc()):
        raise RuntimeError("stale timestamp")
    photos = [r for r in trace if r["stage"] == "photo"]
    large = [r for r in trace if r["stage"] == "large"]
    idle = [r for r in trace if r["stage"] == "idle"]
    stable = [float(r["ms"]) for r in photos[1:]]
    result = dict(pair=pair, ui=name, start_tick=start,
                  launch_to_first_ms=float(photos[0]["tick_ms"]) - start,
                  first_ms=float(photos[0]["ms"]), next_median_ms=median(stable),
                  next_p95_ms=percentile(stable, .95), cpu_sec=max(row[4] for row in samples),
                  peak_working=max(row[3] for row in samples)/MIB,
                  sampled_peak_commit=max(row[2] for row in samples)/MIB,
                  large_ms=median(float(r["ms"]) for r in large))
    for col in ("working", "commit"):
        result["photos_avg_"+col] = sum(float(r[col]) for r in photos)/len(photos)/MIB
        for label, row in (("ready", trace[0]), ("first", photos[0]), ("large", large[0]),
                           ("after_large", trace[trace.index(large[0])+1]), ("idle1", idle[0]),
                           ("idle2", idle[1]), ("closed", trace[-1])):
            result[label+"_"+col] = int(row[col])/MIB
    for col in ("gdi", "handles", "user"):
        result[col+"_idle_delta"] = int(idle[1][col])-int(idle[0][col])
    return {k: round(v, 3) if isinstance(v, float) else v for k, v in result.items()}


def main():
    args = argparse.ArgumentParser()
    args.add_argument("lab", type=Path)
    args.add_argument("--pairs", type=int, default=3)
    args.add_argument("--output", default="pairs")
    args.add_argument("--first-only", action="store_true",
                      help="Keep the first two-page guide, strip pictures from all other selections")
    args.add_argument("--winui-exe", type=Path, default=None,
                      help="Optional legacy WinUI guide executable for side-by-side comparison")
    opts = args.parse_args()
    lab = opts.lab.resolve()
    folder = lab / "fixture"
    out = lab / opts.output
    out.mkdir(parents=True, exist_ok=False)
    executables = {"native": lab / "build/Release/NativeGuide.exe"}
    if opts.winui_exe is not None:
        executables["winui"] = opts.winui_exe.resolve()
    manifest = folder / "guides.json"
    data = json.loads(manifest.read_bytes())
    if len(data) != 100 or not data[0]["Pictures"] or opts.pairs < 1:
        raise ValueError("expected a complete 100-selection fixture")
    if opts.first_only:
        folder = out / "control"
        folder.mkdir()
        for row in data[1:]:
            row["Pictures"] = []
        for key in data[0]["Pictures"]:
            if Path(key).name != key:
                raise ValueError("invalid image key")
            shutil.copyfile(manifest.parent / key, folder / key)
        manifest = folder / "guides.json"
        manifest.write_text(json.dumps(data, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    for image in {key for r in data for key in r["Pictures"]}:
        if Path(image).name != image or hashlib.sha256((folder/image).read_bytes()).hexdigest() != Path(image).stem:
            raise ValueError("fixture image digest mismatch")
    digests = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in [*executables.values(), manifest]}
    (out / "digests.json").write_text(json.dumps(digests, indent=2))
    results = []
    for pair in range(1, opts.pairs+1):
        order = (["native", "winui"] if pair % 2 else ["winui", "native"]) if "winui" in executables else ["native"]
        for name in order:
            result = run(executables[name], name, pair, folder, out, data)
            results.append(result)
            print(pair, name, result["launch_to_first_ms"], result["peak_working"], flush=True)
            with (out / "summary.csv").open("w", newline="") as f:
                writer = csv.DictWriter(f, fieldnames=result.keys())
                writer.writeheader()
                writer.writerows(results)


if __name__ == "__main__":
    main()
