"""Run with python -m unittest discover -s IMao-Core/tools/MouseCamera after the native build."""
import contextlib
import io
from pathlib import Path
from statistics import median
import subprocess
import tempfile
import unittest

from analyze import analyze, heading, rotation, stable, visual_only


class CameraTests(unittest.TestCase):
    def test_north(self):
        def sweep(direction):
            frames = [{"us": i * 30000, "yaw": str((350 + direction*min(22, max(i, 0))*20) % 360)}
                      for i in range(-6, 32)]
            return heading(frames, 0, 900000)
        self.assertAlmostEqual(sweep(1), 440)
        self.assertAlmostEqual(sweep(-1), -440)
        self.assertEqual(stable([359, 0, 1]), 0)

    def test_discontinuous(self):
        self.assertIsNone(stable([30, 70, 90]))
        self.assertIsNone(heading([{"us": t, "yaw": 45} for t in
                                  (-80000, -40000, 0, 960000, 980000, 1000000)], 0, 1000000))
        self.assertIsNone(rotation([], 1600, 900))
        self.assertIsNone(rotation([[1, 1, 2, 2]] * 200, 1600, 900))

    def test_visual_only(self):
        frames = [{"us": i * 50000, "yaw": "351" if i < 32 else "13"} for i in range(60)]
        self.assertEqual(visual_only(frames), 22)
        self.assertIsNone(visual_only(frames[:23]))
        self.assertIsNone(visual_only([]))

    def test_replay(self):
        exe = Path(__file__).resolve().parents[3] / "out/build/mouse-camera/IMaoMouseCamera.exe"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "replay"
            subprocess.run([exe, "--simulate", root], check=True, stdout=subprocess.PIPE)
            with contextlib.redirect_stdout(io.StringIO()):
                results = analyze(root)
            self.assertEqual(len(results), 8)
            for axis, expected, tol in [("horizontal", .06, .003), ("vertical", .045, .001)]:
                gains = [r[3] for r in results if r[1] == axis]
                self.assertEqual(len(gains), 4)
                self.assertAlmostEqual(median(gains), expected, delta=tol)
            # Never convert a lost map into a measurement, even when features still match.
            frames = root / "frames.csv"
            rows = frames.read_text().splitlines()
            for i in range(1, len(rows)):
                row = rows[i].split(",")
                row[4] = ""
                rows[i] = ",".join(row)
            frames.write_text("\n".join(rows))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(analyze(root), [])


if __name__ == "__main__":
    unittest.main()
