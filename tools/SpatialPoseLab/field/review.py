"""Offline inspection over the original frames. Requires no server or network."""

from score import *
import json


def build(tag):
    with (HERE / "references.csv").open() as fp:
        labels = list(csv.DictReader(fp))
    with (D / f"score-{tag}.csv").open() as fp:
        scores = list(csv.DictReader(fp))
    images = D / "inspect"
    images.mkdir(exist_ok=True)
    result = []
    for label, row in zip(labels, scores, strict=True):
        k = label["clip"]
        frame = int(label["frame"])
        assert (k, frame) == (row["clip"], int(row["frame"]))
        if k == "N":
            img = D / "snap" / f"{frame}.jpg"
        else:
            img = D.parent / "pose-20261225" / k / f"{frame}.png"
        if not img.exists():
            img = images / f"{k}{frame}.jpg"
            if not img.exists():
                from record import cv
                from lab import cap

                vid = cap(k)
                assert vid.set(1, frame)
                ok, pic = vid.read()
                assert ok and int(vid.get(1)) == frame + 1
                vid.release()
                assert cv.imwrite(str(img), cv.resize(pic, (1280, 720), interpolation=cv.INTER_AREA))

        def num(entry):
            return None if entry in ("", "nan") else round(float(entry), 1)

        result.append(
            dict(
                k=k,
                f=frame,
                g=row["group"],
                img=img.relative_to(D.parent).as_posix(),
                values=[
                    [num(label["x"]), num(label["y"]), None],
                    [num(label["liveX"]), num(label["liveY"]), num(row["old"])],
                    [num(row["x"]), num(row["y"]), num(row["error"])],
                ],
            )
        )
    html = (HERE / "review.html").read_text(encoding="utf-8")
    (D / "index.html").write_text(
        html.replace("/*references*/[]", json.dumps(result, allow_nan=False)), encoding="utf-8"
    )
    print(len(result), "frames", D / "index.html")


if __name__ == "__main__":
    build(sys.argv[1])
