"""Check the frozen splits, report data, absence of target inliers and paired statistics."""

from frames import D, np, cv
from study import run, read
import json
import base64


def verify():
    for m, count, total in [("f", 1, 12051), ("g", 3, 1521)]:
        size = 0
        for i in range(count):
            with np.load(D / m / "sfm" / str(i) / "adjusted.npz") as ar:
                assert all(n[0] == m and n[1] in "ABC" for n in ar["names"])
                assert np.isfinite(ar["xyz"]).all() and np.isfinite(ar["cam"]).all()
                size += len(ar["xyz"])
        assert size == total
    assert {r["key"] for r in read("old-rays")} == set("BC") and len(read("old-rays")) == 16
    assert len(read("score-ba")) == 59
    assert sum(int(r["near"]) for r in read("score-ba") if int(r["accepted"])) == 0
    assert sum(int(r["near"]) for r in read("ba-sweep-score")) == 0
    pairs = run()
    assert pairs["f_ba_live"] == [13, 9, 9, 35.4, 14.7, 89.9, 34.5, 7]
    assert pairs["g_ba_prior"] == [38, 22, 21, 27.8, 35.2, 76.0, 50.4, 11]
    assert pairs["ba-sweep"][:3] == [15, 29, 15]
    for group, metrics in [
        ("turn", [13, 12.5, 8.6, 21.9, 12.6]),
        ("approach", [16, 71.3, 21.7, 108.4, 32.6]),
        ("single", [9, 14.7, 3.2, 34.5, 12.1]),
        ("transfer", [22, 35.2, 50.7, 50.1, 75.5]),
    ]:
        z = [
            [float(r["original"]), float(r["shifted"])]
            for r in read("anchor-check")
            if r["group"] == group
        ]
        assert [len(z), *np.percentile(z, [50, 90], axis=0).round(1).ravel()] == metrics
    doc = (D / "index.html").read_text(encoding="utf8")
    data = json.JSONDecoder().raw_decode(doc.split("const sets=", 1)[1])[0]
    assert [len(x) for x in data] == [13, 46, 16, 18]
    for rows, tag in zip(data, ["single", "transfer", "turn", "approach"]):
        expected = {int(r["frame"]): r for r in read("anchor-check") if r["group"] == tag}
        observed = set()
        for row in rows:
            image = cv.imdecode(np.frombuffer(base64.b64decode(row["img"]), np.uint8), 0)
            scale = 2 if tag in ("single", "transfer") else 1
            assert list(np.array(image.shape[::-1]) * scale) == row["wh"]
            p = row["p"]
            assert len(p) == 7 and bool(p[3]) == bool(p[6])
            if p[3] is None:
                continue
            observed.add(row["f"])
            for col, i in [("original", 3), ("shifted", 6)]:
                value = np.linalg.norm(np.subtract(p[0], p[i]))
                assert abs(value - float(expected[row["f"]][col])) < 0.002
        assert observed == set(expected)
    print("Verified 4 registered maps, 59 single-frame samples and 34 sweep samples.")


if __name__ == "__main__":
    verify()
