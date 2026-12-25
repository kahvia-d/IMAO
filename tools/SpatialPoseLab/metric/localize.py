"""Query an image against old 3D tracks. Never consult its HUD pose or the target."""

from frames import feats, frame_name, test_frames, D, np, cv
from world import pc, models
import csv
from concurrent.futures import ThreadPoolExecutor
from collections import defaultdict

cv.setNumThreads(1)


def database(root, constrained=False):
    for path, m in models(root):
        if constrained:
            file = path / "adjusted.npz"
            if not file.exists():
                continue
            arr = np.load(file)
            points = dict(zip(arr["pid"], arr["xyz"]))
        else:
            z = np.load(path / "metric.npz")
            if z["s"] < 1e-4:
                continue
            points = {
                j: z["s"] * (z["R"] @ x.xyz) + z["b"]
                for j, x in m.points3D.items()
                if x.track.length() >= 3 and x.error < 2
            }
        gallery = []
        for id in sorted(m.reg_image_ids()):
            im = m.images[id]
            assert im.name[1] != "Q"
            ids = [(t, q.point3D_id) for t, q in enumerate(im.points2D) if q.point3D_id in points]
            if len(ids) < 8:
                continue
            idx, pid = np.asarray(ids, dtype=int).T
            gallery.append((im.name, pid, feats(im.name)[1][idx]))
        yield int(path.name), points, gallery


def associate(query, gallery):
    candidates = []
    for name, pid, ref in gallery:
        raw = cv.BFMatcher().knnMatch(ref, query, k=2)
        good = [
            (a.distance / b.distance, a.trainIdx, int(pid[a.queryIdx]))
            for a, b in raw
            if a.distance < 0.79 * b.distance
        ]
        if len(good) >= 4:
            candidates.append((len(good), name, good))
    votes = defaultdict(list)
    for _, name, pairs in sorted(candidates, reverse=True)[:18]:
        for ratio, i, j in pairs:
            votes[i, j].append(ratio)
    ranked = sorted((min(v) - 0.06 * min(len(v), 4), i, j) for (i, j), v in votes.items())
    ii = set()
    jj = set()
    pairs = []
    for _, i, j in ranked:
        if i in ii or j in jj:
            continue
        ii.add(i)
        jj.add(j)
        pairs.append((i, j))
    return np.array(pairs, int).reshape(-1, 2)


def pnp(x, y, fov, free):
    focal = 640 / np.tan(np.deg2rad(fov * 0.5))
    cam = pc.Camera(model="SIMPLE_PINHOLE", width=1280, height=720, params=[focal, 640.0, 360.0])
    opts = pc.AbsolutePoseEstimationOptions()
    opts.ransac.random_seed = 17
    opts.ransac.max_error = 3.0
    opts.ransac.max_num_trials = 4000
    opts.ransac.min_num_trials = 100
    opt = pc.AbsolutePoseRefinementOptions()
    opt.refine_focal_length = free
    res = pc.estimate_and_refine_absolute_pose(x, y, cam, opts, opt)
    if res is None:
        return
    pose = res["cam_from_world"]
    mat = pose.rotation.matrix()
    C = -mat.T @ pose.translation
    xyz = (y - C) @ mat.T
    focal = cam.params[0]
    if not 490 < focal < 1050:
        return
    pred = xyz[:, :2] / np.maximum(xyz[:, 2:], 0.001) * focal + [640, 360]
    err = np.linalg.norm(pred - x, axis=1)
    mask = err < 3.0
    if mask.sum() < 5:
        return
    spread = np.ptp(x[mask], axis=0)
    return C, mat, focal, mask, np.median(err[mask]), spread


def solve(pairs, xy, points, mode, free):
    if len(pairs) < 7:
        return
    i, j = pairs.T
    x = xy[i] + 0.5
    y = np.array([points[t] for t in j])
    best = None
    for fov in [74] if mode == "g" else [86, 94]:
        pose = pnp(x, y, fov, free)
        if not pose:
            continue
        C, R, focal, good, e, spread = pose
        score = good.sum() / (1 + 0.15 * e)
        if best is None or score > best[0]:
            best = (score, C, R, focal, good, e, spread)
    return best


def run(tag="raw", free=False):
    records = []
    pairsdir = D / "associations"
    pairsdir.mkdir(exist_ok=True)
    for mode in "gf":
        maps = list(database(D / mode / "sfm", tag.startswith("ba")))

        def one(f):
            xy, d = feats(frame_name("Q", f, mode))
            best = None
            maxpairs = 0
            if len(d) > 1:
                for idx, points, gallery in maps:
                    cache = pairsdir / f'{tag.split("_")[0]}{mode}{idx}_{f}.npy'
                    if cache.exists():
                        pairs = np.load(cache)
                    else:
                        pairs = associate(d, gallery)
                        np.save(cache, pairs)
                    maxpairs = max(len(pairs), maxpairs)
                    pose = solve(pairs, xy, points, mode, free)
                    if pose and (best is None or pose[0] > best[0][0]):
                        best = pose, idx, pairs
            if not best:
                return [f, mode, -1, maxpairs, 0, *([np.nan] * 16)]
            (_, C, R, focal, mask, err, spread), idx, pairs = best
            np.save(pairsdir / f"{tag}-{f}-inliers.npy", xy[pairs[mask, 0]])
            return [f, mode, idx, len(pairs), mask.sum(), err, *spread, focal, *C, *R.ravel()]

        with ThreadPoolExecutor(4) as ex:
            records.extend(ex.map(one, [f for f, k in test_frames() if k == mode]))
        print(mode, len(maps), sum(v[1] == mode and v[4] >= 8 for v in records), flush=True)
    with (D / (tag + ".csv")).open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(
            "frame mode map pairs n err w h focal cx cy cz r00 r01 r02 r10 r11 r12 r20 r21 r22".split()
        )
        w.writerows(records)


if __name__ == "__main__":
    import sys

    for tag in sys.argv[1:] or ["raw", "raw_free"]:
        run(tag, tag.endswith("free"))
