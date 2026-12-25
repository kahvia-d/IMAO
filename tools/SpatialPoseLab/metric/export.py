"""Export the local comparison and registered point clouds. No network needed."""

from frames import D, cv, np, Path, csv
from lab import GOAL, gray, OUT
from study import read
import json, base64
from world import enu


def vec(r, base):
    if not r:
        return None
    p = [float(r[base + t]) for t in ("X", "Y")]
    return [round(x, 3) for x in p] if np.isfinite(p).all() else None


def single_frame(f, x, y):
    # Cache just the crop for re-exporting the offline archive.
    path = D / "crops" / f"{f}.jpg"
    if (OUT / "Q" / f"{f}.png").is_file():
        region = gray("Q", f)[y : y + 312, x : x + 480]
        path.parent.mkdir(exist_ok=True)
        ok, buffer = cv.imencode(".jpg", region, [cv.IMWRITE_JPEG_QUALITY, 93])
        if not ok:
            raise RuntimeError(f)
        path.write_bytes(buffer.tobytes())
    return base64.b64encode(path.read_bytes()).decode()


def key(t):
    return {int(r["frame"]): r for r in read(t)}


def datasets():
    sens = key("sensitivity")
    tracking = key("sequence-sensitivity")
    reg = key("score-reg")
    ori = key("orientation")
    result = [[], [], [], []]
    for r in read("score-ba"):
        f = int(r["frame"])
        ok = int(r["accepted"])
        ref = vec(r, "body")
        x = int(np.clip(round(ref[0] / 2) - 240, 0, 800))
        y = int(np.clip(round(ref[1] / 2) - 156, 0, 408))
        why = sens.get(f, {})
        orientation = [float(ori[f][v]) for v in ("x", "y")] if f in ori else None
        touch = reg.get(f)
        pred = vec(r, "pnp") if ok else None
        softened = vec(touch, "pnp") if touch and int(touch["accepted"]) else None
        result[int(r["mode"] == "g")].append(
            dict(
                f=f,
                p=[ref, vec(r, "live"), vec(r, "prior"), pred, orientation, softened],
                o=[2 * x, 2 * y],
                wh=[960, 624],
                img=single_frame(f, x, y),
                n=int(r["n"]),
                note=(
                    f"地标距离中位数 {float(why['range50']):.0f} m　目标约 {float(why['target_range']):.0f} m　"
                    f"重采样落点变化 P90 为 {float(why['screen90']):.1f} px"
                    if ok
                    else "未通过三维定位检查。未显示被拒绝的候选。"
                ),
            )
        )
    for tag in ("", "ba-"):
        for r in read(tag + "sweep-score"):
            if not r["method"].endswith("chain"):
                continue
            f = int(r["frame"])

            def pos(record):
                return [float(record["x"]), float(record["y"])] if int(record["n"]) else None

            if not tag:
                k = 2 if f > 10000 else 3
                start = [840, 900] if k == 2 else [1600, 675]
                im = (D / f"q{f}.jpg").read_bytes()
                result[k].append(
                    dict(
                        f=f,
                        p=[vec(r, "body"), vec(r, "live"), pos(r)],
                        o=start,
                        wh=[1312 if k == 2 else 960, 528],
                        img=base64.b64encode(im).decode(),
                    )
                )
            else:
                item = next(v for sub in result[2:] for v in sub if v["f"] == f)
                item["p"].append(pos(r))
                item["n"] = int(r["n"])
                item["note"] = (
                    f"目标约 {float(tracking[f]['target_range']):.0f} m　"
                    f"重采样落点变化 P90 为 {float(tracking[f]['screen90']):.1f} px。连续帧采用单独标注的箱体中心。"
                    if f in tracking
                    else "短时跟踪失去定位。连续帧采用单独标注的箱体中心。"
                )
    singles = {int(r["frame"]): r for r in read("ba-sweep-score") if r["method"] == "ba-single"}
    for item in result[2] + result[3]:
        item["p"].append(pos(singles[item["f"]]))
    shifted = {(r["group"], int(r["frame"])): r for r in read("anchor-check")}
    for group, rows in zip(["single", "transfer", "turn", "approach"], result):
        for item in rows:
            r = shifted.get((group, item["f"]))
            if group in ("turn", "approach"):
                item["p"].append(None)
            item["p"].append([float(r["x"]), float(r["y"])] if r else None)
    return result


def clouds():
    output = []
    for mode, count in [("f", 1), ("g", 3)]:
        pts = []
        poses = []
        for i in range(count):
            file = D / mode / "sfm" / str(i) / "adjusted.npz"
            with np.load(file) as ar:
                pts.extend(ar["xyz"])
                poses.extend(ar["cam"][:, 2:5])
        P = np.asarray(pts)
        with (D / f"{mode}-cloud.ply").open("w", encoding="ascii") as fp:
            fp.write("ply\nformat ascii 1.0\ncomment local ENU at game 11700 -5100 350\n")
            fp.write(
                f"element vertex {len(P)}\nproperty float x\nproperty float y\nproperty float z\nend_header\n"
            )
            np.savetxt(fp, P, fmt="%.5f")
        P = P - enu(GOAL)
        C = np.array(poses) - enu(GOAL)
        output.append(dict(x=P.round(2).tolist(), c=C.round(2).tolist()))
    return output


def run():
    data = datasets()
    assert [len(g) for g in data] == [13, 46, 16, 18]
    doc = (Path(__file__).parent / "view.html").read_text(encoding="utf8")
    doc = doc.replace("/*REPLAY*/", json.dumps(data, ensure_ascii=False, allow_nan=False))
    doc = doc.replace("/*CLOUD*/", json.dumps(clouds(), allow_nan=False))
    (D / "index.html").write_text(doc, encoding="utf8")
    print("HTML bytes", len(doc.encode("utf8")))


if __name__ == "__main__":
    run()
