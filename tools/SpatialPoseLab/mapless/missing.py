"""Fill unsampled HUD times via standalone heading tool and the installed OCR model."""

from windows import cap, OUT, D, samples, extra, rows, csv, cv, np
from pathlib import Path
import re, struct, os, subprocess, tempfile
from itertools import groupby
import onnxruntime as ort


def load():
    opt = ort.SessionOptions()
    opt.intra_op_num_threads = 1
    return ort.InferenceSession(
        "out/map-test/Assets/models/coordinate-ctc/coord_ctc_v1.onnx",
        sess_options=opt,
        providers=["CPUExecutionProvider"],
    )


def decode(session, strip):
    x = cv.resize(strip, (320, 32))[:, :, ::-1].astype(np.float32) / 255.0
    y = session.run(None, {"input": x.transpose(2, 0, 1)[None]})[0].squeeze()
    if y.shape[-1] != 13:
        y = y.T
    prob = 1 / np.exp(y - y.max(axis=1, keepdims=True)).sum(1)
    tokens = [
        (" 0123456789-,"[k], max(p[1] for p in grp))
        for k, grp in groupby(zip(y.argmax(axis=1), prob), key=lambda v: v[0])
        if k
    ]
    st = "".join(t[0] for t in tokens)
    if not re.fullmatch(r"-?\d{1,5},-?\d{1,5},-?\d{1,4}", st):
        return [0, 0, 0, 0]
    return [*map(int, st.split(",")), min(t[1] for t in tokens)]


def run():
    session = load()
    for key in "QC":
        requested = {i for k, t, _ in samples() + extra() if k == key for i in range(t - 120, t + 1, 6)}
        wanted = sorted(requested - set(rows(key)[:, 0]))
        env = dict(os.environ)
        env["PATH"] = str(Path("x64/Release").resolve()) + os.pathsep + env["PATH"]
        with tempfile.TemporaryFile(dir=D) as out:
            v = cap(key)
            with subprocess.Popen(
                ["out/pan-root/flight.exe"], env=env, stdin=subprocess.PIPE, stdout=out
            ) as p:
                for t in wanted:
                    if t > int(v.get(1)) + 50:
                        v.set(1, t)
                    while v.get(1) < t:
                        assert v.grab()
                    ok, im = v.read()
                    assert ok and int(v.get(1)) == t + 1
                    values = decode(session, im[1405:1438, 32:362])
                    p.stdin.write(struct.pack("<iiiid", t, *values))
                    p.stdin.write(im[37:283, 48:294].tobytes())
                    p.stdin.write(bytes(890 * 190))
                p.stdin.close()
                if p.wait():
                    raise RuntimeError("heading replay failure")
            v.release()
            out.seek(0)
            records = list(csv.reader(out.read().decode().splitlines()))[1:]
            assert [int(r[0]) for r in records] == wanted
            with (D / f"fill-{key}.csv").open("w", newline="") as fp:
                w = csv.writer(fp)
                w.writerow("frame x y z score yaw".split())
                w.writerows([r[:6] for r in records])
            print(key, len(records))


if __name__ == "__main__":
    run()
