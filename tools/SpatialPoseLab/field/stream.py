"""Cache gray replay crops with original frame numbers and contemporaneous sensors."""

from record import src, D, cv, np, Path, sys
from windows import rows, cap, read
import struct

ranges = {
    "N": [(22, 98), (108, 180), (181, 205), (206, 310), (330, 387)],
    "Q": [(56, 84), (101, 161), (228, 294)],
    "C": [(10, 28), (54, 112), (140, 156)],
    "B": [(33, 77), (80, 95)],
    "A": [(2, 88), (135, 153)],
}


def cache(k):
    dest = D / (k + ".frames")
    if dest.exists():
        raise FileExistsError(dest)
    if k == "N":
        stream = cv.VideoCapture(str(src), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
        sensors = np.loadtxt(D / "sensor.csv", delimiter=",", skiprows=1, usecols=range(6))
    else:
        stream = cap(k)
        sensors = rows(k)
    assert stream.isOpened()
    lut = {int(r[0]): r[1:] for r in sensors}
    with dest.open("wb") as fp:
        for low, hi in ranges[k]:
            stream.set(1, low * 60)
            for i in range(low * 60, min(hi * 60, int(stream.get(7)))):
                if not stream.grab():
                    raise IOError((k, i))
                if i % 2:
                    continue
                ok, im = stream.retrieve()
                assert ok and int(stream.get(1)) == i + 1
                gray = cv.cvtColor(im[120:888, 420:2200], cv.COLOR_BGR2GRAY)
                view = cv.resize(gray, (890, 384), interpolation=cv.INTER_AREA)
                fp.write(struct.pack("<i5d", i, *lut.get(i, [0, 0, 0, 0, -1])))
                fp.write(view.tobytes())
            print(k, hi, fp.tell() // 1024**2, flush=True)
    stream.release()


if __name__ == "__main__":
    for k in sys.argv[1:] or "NQCB":
        cache(k)
