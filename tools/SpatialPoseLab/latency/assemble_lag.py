"""Compile a research copy with a central-only tracker and a bounded correction history."""

from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "online"))
import generate as lab
from assemble import replace, splice


def build():
    lab.OUT = Path("out/pose-lag-1225")
    lab.build()
    p = lab.OUT / "vision.cpp"
    s = p.read_text(encoding="utf8")
    propagation = s[s.index("    if(live.translate") : s.index("    if (!key && w.instrument")]
    propagation = (
        propagation.replace("live.translate && ", "")
        .replace("w.instrument", "optics")
        .replace("out.speed", "speed")
    )
    s = replace(
        s, "struct MotionLens {", (HERE / "capture.inc").read_text() + "\nstruct MotionLens {"
    )
    s = replace(
        s,
        "        if (quality > 0 && (state.confirmed",
        "        if(quality>0)sample.orbit=value;\n        if (quality > 0 && (state.confirmed",
    )
    s = replace(s, "    w.flow.advance(panel,key);", "    advance(w.flow,panel,key,at);")
    s = replace(
        s,
        "    if (w.fixes.add(at, player, measured)) {",
        "    if (w.fixes.add(at, player, measured)) {\n        sample.jump=true;",
    )
    s = replace(
        s,
        "    auto callbackStart=Clock::now();",
        """    sample.at=at;sample.measured=measured;sample.player=player;sample.key=key;
    sample.optics=w.instrument;sample.heading=heading.value_or(-1);sample.vel=vel;sample.raw=spin;
    auto callbackStart=Clock::now();""",
    )
    s = replace(
        s,
        "    timing.extra=milliseconds(callbackStart);",
        """    timing.extra=milliseconds(callbackStart);
    sample.tilt=spin.tilt;sample.turn=live.turn;sample.lift=live.vertical;
    if(!reference){spin.tilt=sample.raw.tilt;live.turn=live.vertical=-999;}""",
    )
    s = replace(
        s,
        "        state.correct(at, *heading, vel, w.instrument, out.fit);",
        """        sample.correct=true;
        sample.fit=out.fit;
        state.correct(at, *heading, vel, w.instrument, out.fit);""",
    )
    # All candidate filters compute their own validity; expose camera metadata
    # independently of the central-only tracker's decision to hide the marker.
    s = splice(s, "    if (state.lastSupport == 0 ||", "    auto& r = out.tracked;", "")
    s = replace(
        s,
        "        auto w=win.Push(image,at,heading,pos,measured,{});",
        """        sample.fix=player;
        auto w=win.Push(image,at,heading,pos,measured,{});""",
    )
    s = replace(
        s,
        "        if(t-past>15){win.Clear();",
        "        if(t-past>15){sample.cut=true;win.Clear();",
    )
    s = replace(
        s,
        "        auto accepted=guard.Update(player,at,camera);",
        """        sample.view=camera;
        auto accepted=guard.Update(player,at,camera);""",
    )
    s = replace(
        s, "timing.samples,live.turn,live.vertical", "timing.samples,sample.turn,sample.lift"
    )
    s = replace(
        s,
        "struct Attitude {",
        """struct Attitude {
    Time pendingAt{},pendingFix{};
    V pendingXYZ{};
    double candidate{},pendingPitch{},pendingHeading{};
    int stable=0;""",
    )
    extra = (HERE / "filter.inc").read_text(encoding="utf8")
    extra = replace(extra, "        // PROPAGATION", propagation)
    s = replace(s, "struct Stream {", extra + "\nstruct Stream {")
    p.write_text(s, encoding="utf8")


if __name__ == "__main__":
    build()
