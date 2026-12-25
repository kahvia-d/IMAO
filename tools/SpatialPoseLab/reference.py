"""Replay the prior standalone live.cpp harness, never the client.
Simulate a 30 Hz tracker and 5 Hz heading; 10 Hz XYZ observed without delay.
Read only the estimated pitch; project all trials with the identical HUD sample.
"""

import os
import struct
import subprocess
import tempfile
from pathlib import Path
from lab import OUT, rows, cv, load_video


def run():
    sensor = {int(r[0]): r for r in rows("Q")}
    program = Path("out/flight-233552/live.exe")
    assert program.is_file()
    env = dict(os.environ)
    env["PATH"] = str(Path("x64/Release").resolve()) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(dir=OUT) as directory:
        binary = Path(directory) / "ref.bin"
        with binary.open("wb") as fp:
            for f, img in load_video("Q", [(58, 161, 2), (228, 292, 2)]):
                _, x, y, z, score, h = sensor[f - f % 6]
                crop = cv.cvtColor(img[120:500, 420:2200], cv.COLOR_BGR2GRAY)
                fp.write(struct.pack("<iiiidd", f, int(x), int(y), int(z), score, h))
                fp.write(cv.resize(crop, (890, 190), interpolation=cv.INTER_AREA).tobytes())
        print("replay captured", flush=True)
        subprocess.run(
            [str(program), str(binary), str(OUT / "baseline-Q.csv"), "0", "3", "0"], check=True, env=env
        )


if __name__ == "__main__":
    run()
