"""Self-contained local comparison with source crops and missing samples preserved."""

from score_window import D, Path, np, read, load, truth, ok
from lab import gray, cv, cap, OUT
import json, base64
from collections import defaultdict


def crop(k, t, bx, by):
    path = D / "crops" / f"{k}{t}.jpg"
    path.parent.mkdir(exist_ok=True)
    x = int(np.clip(round(bx / 2) - 275, 0, 730))
    y = int(np.clip(round(by / 2) - 166, 0, 388))
    if not path.exists():
        if (OUT / k / f"{t}.png").exists():
            img = gray(k, t)
        else:
            v = cap(k)
            v.set(1, t)
            success, frame = v.read()
            assert success and int(v.get(1)) == t + 1
            v.release()
            img = cv.resize(
                cv.cvtColor(frame, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA
            )
        im = img[y : y + 332, x : x + 550]
        if not cv.imwrite(str(path), im, [cv.IMWRITE_JPEG_QUALITY, 94]):
            raise IOError(path)
    return [2 * x, 2 * y], base64.b64encode(path.read_bytes()).decode()


def data():
    groups = [[] for _ in range(6)]
    scores = defaultdict(dict)
    for r in read(D / "scores.csv"):
        scores[r["key"], int(r["t"]), r["group"]][r["method"]] = [
            round(float(r[axis]), 3) for axis in ["x", "y", "err"]
        ]
    full = load("auto-21")

    def val(r, n):
        return round(float(r[n]), 3) if np.isfinite(float(r[n])) else None

    for k, t, m, bx, by, *_ in truth():
        group = {"f": 0, "turn": 1, "approach": 2, "g": 3}[m] if k == "Q" else 4 + int(m == "g")
        r = full[k, t]
        obs = {
            s: val(r, s)
            for s in ["n", "turn", "sd", "h", "yaw", "pitch", "slope", "focal", "speed", "fresh"]
        }
        if obs["focal"] is not None:
            obs["fov"] = round(float(np.degrees(2 * np.arctan(640 / obs["focal"]))), 1)
        origin, im = crop(k, t, bx, by)
        groups[group].append(
            dict(
                k=k,
                t=t,
                group=m,
                ref=[bx, by],
                obs=obs,
                mode=r["mode"],
                good=bool(ok(r)),
                im=im,
                o=origin,
                p=scores[k, t, m],
            )
        )
    assert list(map(len, groups)) == [13, 16, 18, 46, 24, 24]
    return groups


def run():
    groups = data()
    doc = (Path(__file__).parent / "dashboard.html").read_text(encoding="utf8")
    doc = doc.replace(
        "/*RECORDS*/", json.dumps(groups, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    )
    (D / "index.html").write_text(doc, encoding="utf8")
    print("bytes", len(doc.encode("utf8")))


if __name__ == "__main__":
    run()
