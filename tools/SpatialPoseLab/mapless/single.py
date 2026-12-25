"""Zero-history control. One RGB frame at a time, known flight/ground class only."""

from windows import D, Path, cv, np, cap, sys, samples, csv

root = Path("out/anchor-final")
sys.path.insert(0, str(root))
import torch
from geocalib import GeoCalib


def run():
    torch.set_num_threads(2)
    dev = "cuda" if torch.cuda.is_available() else "cpu"
    print(dev, flush=True)
    model = GeoCalib(weights=str(root / "geocalib-pinhole.tar")).to(dev).eval()

    def infer(im, mode):
        # Symmetric crop retains principal point, no scaling of focal in pixels.
        rgb = (
            torch.from_numpy(im[90:630, 160:1120, ::-1].copy()).to(dev).permute(2, 0, 1)[None].float()
            / 255
        )
        for kind in ["fixed", "free"]:
            px = 640 / np.tan(np.radians(43 if mode == "f" else 37))
            prior = {"focal": torch.full((1,), float(px), device=dev)} if kind == "fixed" else None
            with torch.inference_mode():
                a = model.calibrate(rgb, priors=prior)
            k = float(a["camera"].f.flatten()[0])
            yield [
                kind,
                float(torch.rad2deg(a["gravity"].pitch.flatten()[0])),
                k,
                float(torch.rad2deg(a["pitch_uncertainty"].flatten()[0])),
            ]

    with (D / "single.csv").open("w", newline="") as fp:
        wr = csv.writer(fp)
        wr.writerow("key t mode kind pitch focal uncertainty".split())
        for key in "QCB":
            v = cap(key)
            for k, t, mode in sorted(samples()):
                if k != key:
                    continue
                if t > int(v.get(1)) + 90:
                    v.set(1, t)
                while v.get(1) < t:
                    assert v.grab()
                ok, im = v.read()
                assert ok and int(v.get(1)) == t + 1
                for record in infer(cv.resize(im, (1280, 720), interpolation=cv.INTER_AREA), mode):
                    wr.writerow([key, t, mode, *record])
                fp.flush()
            v.release()
            print(key, "ok", flush=True)


if __name__ == "__main__":
    run()
