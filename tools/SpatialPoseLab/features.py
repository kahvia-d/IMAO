"""Feature extraction isolated from the score, OCR and previous pose history."""

from lab import OUT, cv, np, gray
import sys


def scene_mask(image):
    # Keep scenery only. Exclude minimap, controller, top bar, banners,
    # guide cue, player and nearby grass. Dilate white text/glowing UI.
    m = np.zeros_like(image)
    m[52:498, 163:1115] = 255
    m[104:194, :460] = 0
    m[104:194, 812:] = 0
    m[:82, 459:827] = 0
    m[162:, 569:710] = 0
    m[248:, 421:851] = 0
    m[274:439, 276:457] = 0
    m[274:439, 828:1003] = 0
    m[429:, :] = 0
    m[cv.dilate((image > 226).astype("uint8"), np.ones((25, 25), "uint8")) > 0] = 0
    return m


def extract(image):
    mask = scene_mask(image)
    k, d = cv.SIFT_create(0, 3, 0.006, 10, 1.35).detectAndCompute(image, mask)
    if d is None:
        return np.empty((0, 2)), np.empty((0, 128), np.float32)
    # Do not let large descriptor footprints straddle fixed HUD elements.
    dist = cv.distanceTransform(mask, cv.DIST_L2, 3)
    indices = [i for i, p in enumerate(k) if dist[round(p.pt[1]), round(p.pt[0])] >= max(6, 2 * p.size)]
    xy = np.array([k[i].pt for i in indices], np.float32).reshape(-1, 2)
    d = d[indices]
    return xy, np.sqrt(d / np.maximum(d.sum(axis=1, keepdims=True), 1))


def features(key, f):
    dst = OUT / key / f"{int(f)}.npz"
    if dst.exists():
        with np.load(dst) as a:
            return a["xy"], a["des"]
    xy, des = extract(gray(key, f))
    np.savez(dst, xy=xy, des=des)
    return xy, des


def match(A, B, ratio=0.79):
    if min(len(A), len(B)) < 2:
        return np.empty((0, 2), int)
    nn = cv.BFMatcher().knnMatch(A, B, 2)
    good = sorted(
        (a.distance / b.distance, a.queryIdx, a.trainIdx)
        for a, b in nn
        if a.distance < ratio * b.distance
    )
    seen = set()
    indices = []
    for _, i, j in good:
        if j not in seen:
            indices.append((i, j))
            seen.add(j)
    return np.asarray(indices, int).reshape(-1, 2)


if __name__ == "__main__":
    for key in sys.argv[1:] or "QCAB":
        counts = []
        for path in sorted((OUT / key).glob("*.png")):
            counts.append(len(features(key, int(path.stem))[0]))
        if counts:
            print(key, len(counts), np.percentile(counts, [10, 50, 90]), flush=True)
