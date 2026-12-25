"""Candidate crops for independent manual annotation of glowing red seal."""

from record import cv, np, D
import csv


def candidates(a):
    b, g, r = cv.split(a.astype(np.float32))
    red = np.maximum(0, np.minimum(r - g, (r - b) * 1.4))
    score = np.zeros_like(r)
    for n in (3, 8, 14):
        f = cv.blur(red, (n, n))
        f -= cv.blur(red, (4 * n + 1, 4 * n + 1)) * 0.85
        score = np.maximum(score, f)
    score[:160] = score[597:] = 0
    score[:, :120] = score[:, 1070:] = 0
    score[550:, 876:] = 0
    score[196:245, 610:678] = 0
    score[160:, 587:693] *= 0.36
    y, x = np.nonzero((score == cv.dilate(score, np.ones((62, 62), np.uint8))) & (score > 8))
    return sorted(zip(score[y, x], x, y), reverse=True)[:4]


def run():
    nums = (
        list(range(32, 52))
        + list(range(57, 62))
        + list(range(68, 96))
        + list(range(115, 177))
        + list(range(187, 204))
        + list(range(216, 269, 2))
        + list(range(274, 307))
        + list(range(339, 387))
    )
    imgs = []
    with (D / "picks.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(["sec", "col", "x", "y"])
        for t in nums:
            a = cv.imread(str(D / "snap" / f"{t*60}.jpg"))
            combo = np.zeros((68, 472, 3), np.uint8)
            cv.putText(combo, str(t), (1, 39), 0, 0.46, (0, 255, 255), 1, cv.LINE_AA)
            for i, (_, x, y) in enumerate(candidates(a)):
                w.writerow([t, i + 1, x, y])
                combo[:, 32 + i * 110 : 140 + i * 110] = a[y - 34 : y + 34, x - 54 : x + 54]
            imgs.append(combo)
    for i in range(0, len(imgs), 54):
        block = imgs[i : i + 54]
        while len(block) < 54:
            block.append(np.zeros_like(block[0]))
        cv.imwrite(
            str(D / f"pick{i//54}.jpg"),
            np.hstack([np.vstack(block[k : k + 18]) for k in (0, 18, 36)]),
            [cv.IMWRITE_JPEG_QUALITY, 94],
        )


if __name__ == "__main__":
    run()
