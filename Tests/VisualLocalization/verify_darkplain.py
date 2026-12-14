"""Replay the 2026-12-14 18:48:31.95 full screenshot locally. No image is bundled."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[2]
# The observed readout projected onto the calibrated Darkplain plane. This
# checks consistency, not accuracy against independently surveyed coordinates.
REFERENCE = dict(sceneId=7, mapX=1753.04, mapY=925.785, tolerance=6)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--snapshot", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path, help="New directory for local reports")
    parser.add_argument("--native", type=Path, default=ROOT / "x64/Release/IMaoVisualRegression.exe")
    args = parser.parse_args()
    image = str(args.image.resolve(strict=True))
    snapshot = str(args.snapshot.resolve(strict=True))
    native = args.native.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True)
    local = output / "local"
    local.mkdir()
    env = dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(local),
               PATH=str(ROOT / "x64/Release") + os.pathsep + os.environ["PATH"])

    def replay(name, manifest):
        spec = output / f"{name}-spec.json"
        report = output / f"{name}.json"
        manifest["resourceSnapshot"] = snapshot
        spec.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        with (output / f"{name}.log").open("wb") as log:
            result = subprocess.run([native, ROOT, spec, report], cwd=ROOT, env=env,
                                    stdout=log, stderr=subprocess.STDOUT, timeout=90)
        if result.returncode:
            raise SystemExit(f"{name} failed with exit {result.returncode}. See {log.name}")
        return {s["id"]: s for s in json.loads(report.read_text(encoding="utf-8-sig"))["samples"]}

    cold = replay("cold", {
        "recoverySequence": True,
        "provenance": {"independentGroundTruth": False, "source": "single screenshot, no search hints"},
        "samples": [dict(id="cold", session="cold", image=image, fullSnapshot=True,
                         maxRecoveryFrames=24, maxSearchMilliseconds=500, maxRecoveryMilliseconds=12000,
                         mustRecover=True, mustDeferPublication=True, consistencyExpected=REFERENCE)],
    })["cold"]
    if not cold["supported"] or cold["published"] or not cold["consistencyMatched"]:
        raise SystemExit("Cold recovery should find the reference and wait for another capture")
    print(f"Cold recovery: {len(cold['attempts'])} attempts, {cold['consistencyDistance']:.2f} px from reference")

    # Keep the real two-capture publication control. The single Darkplain
    # image must never supply the second observation for any test.
    controls = Path(__file__).with_name("20261214-readout-windows.json")
    guided = json.loads(controls.read_text(encoding="utf-8"))
    cases = {"observed": (1455, 768), "wrong-x": (-1455, 768),
             "wrong-y": (1455, -768), "distant": (8000, 5000)}
    for name, (x, y) in cases.items():
        guided["samples"].append(dict(id=name, session=name, image=image, fullSnapshot=True,
                                      worldHint=dict(x=x, y=y), projectAllScenes=True, mustReject=True))
    # Same screenshot with the neighbouring readout seen at 20:04:14. It
    # belongs to a separate session and cannot confirm the first sample.
    guided["samples"].append(dict(id="adjacent", session="adjacent", image=image, fullSnapshot=True,
                                  worldHint=dict(x=1455, y=769), projectAllScenes=True, mustReject=True))
    samples = replay("guided", guided)
    for name in cases:
        sample = samples[name]
        if sample["published"] or sample.get("featureless") or sample["searchIncomplete"]:
            raise SystemExit(f"{name}: unexpected publication, unusable input or inconclusive search")
        if name != "observed" and (sample["requiresSecondFrame"] or sample["localTrackingAccepted"]):
            raise SystemExit(f"{name}: wrong readout survived revalidation")
    observed = samples["observed"]
    adjacent = samples["adjacent"]
    if not observed["usedReadoutWindow"] or not adjacent["usedReadoutWindow"]:
        raise SystemExit("Both nearby readouts should take the strict window path")
    adjacent_distance = math.hypot(adjacent["localTrackingMapX"] - REFERENCE["mapX"],
                                   adjacent["localTrackingMapY"] - REFERENCE["mapY"])
    if (adjacent["published"] or adjacent["searchIncomplete"] or not adjacent["requiresSecondFrame"]
            or adjacent["candidates"][0]["sceneId"] != REFERENCE["sceneId"]
            or not math.isfinite(adjacent_distance) or adjacent_distance > REFERENCE["tolerance"]):
        raise SystemExit("Adjacent readout should still need an independent Darkplain capture")
    if not observed["requiresSecondFrame"] or not observed["localTrackingAccepted"] or observed["coarseCandidateCount"]:
        raise SystemExit("Expected revalidated geometry in the small windows, pending confirmation")
    pose = observed["candidates"][0]
    distance = math.hypot(observed["localTrackingMapX"] - REFERENCE["mapX"],
                          observed["localTrackingMapY"] - REFERENCE["mapY"])
    if (pose["sceneId"] != REFERENCE["sceneId"] or not pose["ocrHintMatched"]
            or not math.isfinite(distance) or distance > REFERENCE["tolerance"]):
        raise SystemExit("Guided recovery disagrees with the projected reference")
    print(f"Guided recovery: scene {pose['sceneId']}, {pose['inliers']} inliers, {distance:.2f} px from reference")


if __name__ == "__main__":
    main()
