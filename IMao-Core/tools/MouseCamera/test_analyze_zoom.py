import contextlib
import csv
import io
import tempfile
import unittest
from pathlib import Path

from analyze_zoom import compare, read_run


def fixture(root, missed=False):
    root.mkdir()
    (root / "diagnostic.log").write_text("aborted: mismatch\n", encoding="ascii")
    with (root / "zoom.csv").open("w", encoding="ascii", newline="") as f:
        w = csv.writer(f)
        w.writerow("us,phase,sent,event,x,y,heading,width,height".split(","))
        t = 0

        def notch(phase, n, event, x=0):
            nonlocal t
            t += 1
            if n:
                w.writerow([t, phase, n, "sent", "", "", "", "", ""])
            if event:
                t += 1
                w.writerow([t, phase, n, event, x, 601, 73, 2560, 1440])
        notch("home", 0, "initial", 1620)
        for i in (1, 2):
            notch("home", i, "unchanged", 1620)
        for i in range(1, 7):
            notch("in", i, "unchanged" if missed and i == 2 else "moved",
                  1620 + 3 * (i - int(missed and i >= 2)))
        for i in (7, 8):
            notch("in", i, "unchanged", 1635 if missed else 1638)
        notch("out", 1, "moved", 1632)
        notch("out", 2, None)


class ZoomTests(unittest.TestCase):
    def test_compare_by_request(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp) / "a", Path(tmp) / "b"
            fixture(a)
            fixture(b, missed=True)
            with contextlib.redirect_stdout(io.StringIO()):
                data = compare([a, b])
            positions = [x for x in data if x["run"] == "b" and x["phase"] == "in"]
            self.assertEqual(positions[1]["x_error_px"], "")
            self.assertEqual(positions[2]["x_error_px"], -3)
            self.assertEqual(positions[-1]["progress_pct"], 100)
            self.assertTrue(all(r["status"] == "aborted: mismatch" for r in data))
            self.assertEqual(read_run(b)[2], [("out", 2)])

    def test_duplicate_send(self):
        with tempfile.TemporaryDirectory() as tmp:
            a = Path(tmp) / "a"
            fixture(a)
            with (a / "zoom.csv").open("a", encoding="ascii") as out:
                out.write("42,out,2,sent,,,,,\n")
            with self.assertRaisesRegex(ValueError, "duplicate request"):
                read_run(a)
