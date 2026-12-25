"""Sparse map of older recordings only. No query images or marker coordinates."""

from frames import D, IMG, feats, np, cv, rows
import pycolmap as pc
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import itertools, sys
import time

pc.logging.minloglevel = pc.logging.ERROR
cv.setNumThreads(1)
sensor = {k: {int(r[0]): r for r in rows(k)} for k in "ABC"}


def obs(name):
    return sensor[name[1]][int(name[2:7])]


def links(names):
    # Retrieval uses forward sector, distance and temporal neighbors of old frames.
    out = set()
    for i, n in enumerate(names):
        r = obs(n)
        ranked = []
        for j, m in enumerate(names):
            if i == j:
                continue
            v = obs(m)
            same = n[1] == m[1]
            if same and abs(v[0] - r[0]) <= 120:
                out.add(tuple(sorted((n, m))))
                continue
            if r[5] < 0 or v[5] < 0:
                continue
            a = abs((r[5] - v[5] + 180) % 360 - 180)
            d = np.linalg.norm(r[1:4] - v[1:4])
            if a < 38 and d < (42 if n[0] == "g" else 225):
                ranked.append((a + (d if n[0] == "g" else 0.22 * d) + 10 * same, m))
        for _, m in sorted(ranked)[:10]:
            out.add(tuple(sorted((n, m))))
    return sorted(out)


def match(desc1, desc2, ratio=0.78):
    if min(len(desc1), len(desc2)) < 2:
        return np.empty((0, 2), np.uint32)
    raw = cv.BFMatcher().knnMatch(desc1, desc2, k=2)
    pairs = sorted(
        (a.distance / b.distance, a.queryIdx, a.trainIdx)
        for a, b in raw
        if a.distance < ratio * b.distance
    )
    seen = set()
    ids = []
    for _, i, j in pairs:
        if j not in seen:
            ids.append([i, j])
            seen.add(j)
    return np.array(ids, np.uint32).reshape(-1, 2)


def create(folder, mode, angle):
    dbpath = folder / "map.db"
    pc.Database.open(dbpath).close()
    op = pc.ImageReaderOptions(
        camera_model="SIMPLE_PINHOLE", camera_params=f"{640/np.tan(np.radians(angle/2))},640,360"
    )
    names = [p.name for p in sorted(IMG.glob(mode + "[ABC]*.png"))]
    assert not any("Q" in n for n in names)
    if mode == "g":
        names = [n for i, n in enumerate(names) if i % 2 == 0]
    pc.import_images(dbpath, IMG, pc.CameraMode.SINGLE, names, op)
    db = pc.Database.open(dbpath)
    images = {im.name: im.image_id for im in db.read_all_images()}
    assert set(images) == set(names)
    descriptors = {}
    for n in names:
        xy, d = feats(n)
        db.write_keypoints(images[n], xy + 0.5)
        descriptors[n] = d[:950]
    pairs = links(names)
    print(mode, "images", len(names), "candidate pairs", len(pairs), flush=True)

    def run(pair):
        a, b = pair
        return match(descriptors[a], descriptors[b])

    with ThreadPoolExecutor(5) as ex, (folder / "pairs.txt").open("w") as fp:
        for (n, m), res in zip(pairs, ex.map(run, pairs)):
            if len(res) < 17:
                continue
            db.write_matches(images[n], images[m], res)
            fp.write(f"{n} {m}\n")
    print(
        "matched pairs",
        db.num_matched_image_pairs() if hasattr(db, "num_matched_image_pairs") else db.num_matches(),
        flush=True,
    )
    db.close()
    opts = pc.TwoViewGeometryOptions()
    opts.ransac.max_error = 2.2
    opts.ransac.max_num_trials = 1800
    opts.ransac.min_num_trials = 60
    opts.filter_stationary_matches = True
    opts.stationary_matches_max_error = 1.5
    pc.verify_matches(dbpath, folder / "pairs.txt", opts)
    print("verified", mode, flush=True)


def reconstruct(folder, tag="sfm"):
    opts = pc.IncrementalPipelineOptions()
    opts.multiple_models = True
    opts.max_num_models = 12
    opts.random_seed = 33
    opts.num_threads = 5
    opts.min_model_size = 6
    opts.init_num_trials = 100
    opts.extract_colors = False
    opts.ba_refine_focal_length = True
    opts.min_focal_length_ratio = 0.39
    opts.max_focal_length_ratio = 1.0
    opts.ba_global_max_num_iterations = 27
    opts.ba_global_max_refinements = 2
    opts.ba_global_points_ratio = 1.38
    opts.ba_global_frames_ratio = 1.38
    opts.ba_global_function_tolerance = 1e-5
    opts.ba_local_max_num_iterations = 15
    opts.ba_local_max_refinements = 1
    opts.mapper.init_min_num_inliers = 36
    opts.mapper.init_min_tri_angle = 4.0
    opts.mapper.init_max_forward_motion = 0.995
    opts.mapper.abs_pose_min_num_inliers = 16
    opts.mapper.abs_pose_min_inlier_ratio = 0.18
    opts.mapper.abs_pose_max_error = 5
    opts.mapper.filter_min_tri_angle = 0.8
    opts.mapper.filter_max_reproj_error = 2.6
    opts.triangulation.min_angle = 0.8
    output = folder / tag
    output.mkdir(exist_ok=False)
    models = pc.incremental_mapping(folder / "map.db", IMG, output, options=opts)
    for idx, r in models.items():
        print(
            folder,
            idx,
            r.num_reg_images(),
            r.num_points3D(),
            r.compute_mean_reprojection_error(),
            r.cameras[1].params,
            flush=True,
        )


if __name__ == "__main__":
    for mode in sys.argv[1:] or ["g", "f"]:
        folder = D / mode
        folder.mkdir(exist_ok=True)
        if not (folder / "map.db").exists():
            create(folder, mode, 74 if mode == "g" else 86)
        reconstruct(folder)
