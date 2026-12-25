"""Reproduce the 15.22.40 HUD experiment from the repo root. No frames are distributed."""

import argparse
import csv
import json
import os
import subprocess
from collections import Counter
from pathlib import Path

LABELS = Path(__file__).with_name("field_labels.csv")
SIZES = [(1280, 720), (1600, 900), (1920, 1080), (2560, 1600), (3840, 2160)]
RANGES = [(38, 69, 30), (159, 196, 10), (216, 349, 6), (400, 449, 6),
          (474, 484, 12), (506, 609, 6)]


def extract(movie, output, labels):
    import cv2 as cv

    video = cv.VideoCapture(str(movie))
    if not video.isOpened() or abs(video.get(cv.CAP_PROP_FPS) - 60) > .1:
        raise ValueError("Expected the 60 Hz field capture")
    for folder in ("raw", "scale"):
        (output / folder).mkdir(parents=True, exist_ok=True)
    samples = {"field": [], "scales": []}

    def save(group, key, image, size):
        w, h = size
        path = output / ("raw" if group == "field" else "scale") / (key + ".png")
        if not cv.imwrite(str(path), image):
            raise OSError(path)
        samples[group].append(dict(id=key, image=path.as_posix(), contentSize=size,
                                   sourceRect=[0, h - image.shape[0], image.shape[1], image.shape[0]]))

    try:
        for lo, hi, step in RANGES:
            video.set(cv.CAP_PROP_POS_FRAMES, lo * 60)
            for tick in range(lo * 60, hi * 60):
                if not video.grab():
                    if tick < 36528:
                        raise EOFError(tick)
                    break
                if tick % step:
                    continue
                ok, frame = video.retrieve()
                if not ok or frame.shape[:2] != (1440, 2560):
                    raise ValueError(f"Unexpected frame at {tick}")
                hud = frame[1380:, :652]
                key = f"{tick:05}"
                save("field", key, hud, (2560, 1440))
                if labels.get(key, "?") == "?":
                    continue
                for w, h in SIZES:
                    scale = min(w / 2560, h / 1440)
                    method = cv.INTER_AREA if scale < 1 else cv.INTER_LINEAR
                    copy = cv.resize(hud[::-1], None, fx=scale, fy=scale, interpolation=method)[::-1]
                    save("scales", f"{w}x{h}-{key}", copy, (w, h))
    finally:
        video.release()
    for name, rows in samples.items():
        (output / f"{name}.json").write_text(json.dumps({"samples": rows}), encoding="utf-8")


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def samples(path):
    data = load(path)
    return data["samples"] if "samples" in data else data["frames"]


def historical_label(sample):
    if sample["state"] == "absent":
        return "absent"
    xyz = sample.get("expected") or {}
    if sample["state"] != "present" or any(xyz.get(k) is None for k in "xyz"):
        return "?"
    return ",".join(str(xyz[k]) for k in "xyz")


def evaluate(labels, predictions):
    counts = Counter()
    for key, value in labels.items():
        prediction = predictions[key]
        text = prediction["text"] if prediction else None
        if value == "?":
            continue
        if value == "absent":
            counts["false" if text else "absent"] += 1
        elif not text:
            counts["reject"] += 1
        elif value == text:
            counts["exact"] += 1
        else:
            counts["badZ" if value.split(",")[:2] == text.split(",")[:2] else "badXY"] += 1
    return dict(counts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=Path("out/field-research-1225"))
    parser.add_argument("--video", type=Path, help="extract field and resampled input manifests")
    parser.add_argument("--history", action="store_true", help="also require the local archive")
    parser.add_argument("--run", action="store_true", help="generate new reports with the native executable")
    parser.add_argument("--tag", default="candidate")
    args = parser.parse_args()
    output = args.output
    with LABELS.open(encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(f))
    labels = {r["tick60"]: r["xyz"] for r in rows}
    if len(labels) != 216:
        raise ValueError("Incomplete field annotations")
    if args.video:
        extract(args.video, output, labels)
    corpus = Path("Tests/CoordinateOffline/corpus.json")
    sets = {
        "other": (corpus, {r["id"]: historical_label(r) for r in samples(corpus)}, 17),
        "field": (output / "field.json", labels, 3183),
        "scales": (output / "scales.json",
                   {f"{w}x{h}-{k}": v for w, h in SIZES for k, v in labels.items() if v != "?"}, 900)
    }
    if args.history:
        archive = load(Path("out/coordinate-label-expansion-20261015/expanded-labels-v5.json"))
        sets["old"] = (Path("out/offline-tuning-20261213/ocr.json"),
                       {k: historical_label(v) for k, v in archive.items()}, 1160)

    for name, (manifest, truth, expected) in sets.items():
        ids = {r["id"] for r in samples(manifest)}
        if len(ids) != expected or not truth.keys() <= ids:
            raise ValueError(f"Wrong sample IDs in {manifest}")
        for profile in ("standard", "cloud"):
            results = []
            for mode in ("hud", "full"):
                path = output / f"{args.tag}-{name}-{profile}-{mode}.json"
                if args.run:
                    subprocess.run(["x64/Release/IMaoCoordinateRegression.exe", "--ctc-" + mode,
                                    ".", manifest, path], env=dict(os.environ, IMAO_OCR_PROFILE=profile),
                                   check=True)
                report = samples(path)
                selected = {r["id"]: r["selected"] for r in report}
                if len(report) != expected or selected.keys() != ids:
                    raise ValueError(f"Incomplete report {path}")
                results.append(selected)
            if results[0] != results[1]:
                raise ValueError(f"Full-frame and HUD results differ for {name}, {profile}")
            print(args.tag, name, profile, expected, evaluate(truth, results[0]))


if __name__ == "__main__":
    main()
