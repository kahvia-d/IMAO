"""Export a review file with local, unmodified image crops and separate SVG overlays."""

import base64
import csv
import json
from pathlib import Path
from lab import OUT, cv, np, gray


def rows(name):
    with (OUT / (name + ".csv")).open() as fp:
        return list(csv.DictReader(fp))


def make_record(key, r):
    f = int(float(r["frame"]))

    def point(prefix):
        x, y = [float(r.get(prefix + axis, "nan")) for axis in "XY"]
        return [round(x, 5), round(y, 5)] if np.isfinite(x + y) else None

    gt = point("body")
    x = int(np.clip(round(gt[0] / 2) - 258, 0, 768))
    y = int(np.clip(round(gt[1] / 2) - 176, 0, 336))
    # Keep HUD on the recorded image. Markers are separate, removable SVG elements.
    roi = gray(key, f)[y : y + 342, x : x + 512]
    ok, buf = cv.imencode(".jpg", roi, [cv.IMWRITE_JPEG_QUALITY, 94])
    assert ok
    return dict(
        key=key,
        f=f,
        origin=[x * 2, y * 2],
        points=[gt, point("live"), point("ref"), point("pred"), point("slope")],
        jpg=base64.b64encode(buf).decode(),
    )


def run():
    series = []
    for key, group in [
        ("Q", "paired-Q-ABC"),
        ("Q", "paired-Q"),
        ("C", "score-C-AB"),
        ("", "paired-flight"),
    ]:
        series.append([make_record(key or r["clip"], r) for r in rows(group)])
    template = Path(__file__).with_name("review.html").read_text(encoding="utf8")
    (OUT / "review.html").write_text(template.replace("/*DATA*/", json.dumps(series)), encoding="utf8")


if __name__ == "__main__":
    run()
