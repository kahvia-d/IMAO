"""Generate only offline translation units. Stop on changes to the pinned hooks."""

from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = Path("out/pose-general-1225")


def replace(s, old, new):
    if s.count(old) != 1:
        raise ValueError(f"unexpected source for {old[:70]!r}")
    return s.replace(old, new)


def splice(s, left, right, change):
    start = s.index(left)
    end = s.index(right, start)
    return s[:start] + change + s[end:]


def assemble():
    s = Path("IMao-Core/tools/MouseCamera/WindowTracker.cpp").read_text(encoding="utf8")
    s = replace(s, '#include "SceneTracker.inc"', '')
    s = splice(s, "// Paired contours", "namespace {\nbool usable(", "} // namespace\n\n")
    s = s.replace("Instrument", "Optics")
    s = replace(
        s,
        "struct Frame {",
        """
struct Optics : Instrument {
    double angle=0;
    double Fov() const { return angle>0 ? angle : Instrument::Fov(); }
};
struct Frame {""",
    )
    s = replace(
        s, "struct Attitude {", (HERE / "motion.inc").read_text(encoding="utf8") + "\nstruct Attitude {"
    )
    s = replace(
        s, "{at, out.instrument, heading, w.flow.marks}", "{at, w.instrument, heading, w.flow.marks}"
    )
    s = replace(s, "    Attitude state;", "    Attitude state;\n    MotionLens motion;")
    s = replace(s, "w.flow = {};", "w.flow = {}; w.motion = {};")
    s = replace(s, "w.flow.advance(panel, key);", "traceFlow(w.flow, panel, key, at);")
    s = splice(
        s,
        "    if (key || w.instrument.depression",
        "    out.instrument = w.instrument;",
        """    w.instrument = w.motion.infer(w.flow.pairs, at, heading, vel, w.fixes.point(at).has_value());
""",
    )
    s = replace(
        s, "        if (!p.solve())", "        motion.observe(p, now.at);\n        if (!p.solve())"
    )
    s = replace(
        s,
        "    out.slope =",
        """    bridge(spin,at,w.instrument.Fov(),w.motion.previousTilt,out.speed,w.motion.initialCount);
    if (assist.tilt != -999) spin.tilt = assist.tilt;
    w.motion.previousTilt=spin.tilt;
    out.slope =""",
    )
    s = replace(s, "strength * a.yaw};", "strength * a.yaw + assist.yaw};")
    s = replace(
        s,
        "    state.track(at, spin, vel, w.instrument);",
        """    if(rays.translate && at-state.lastRay<800ms && at-state.headingAt<=140ms &&
        out.speed>3 && out.speed<16 && std::abs(vel[2])<2 && spin.count>=45 &&
        spin.spread>400 && std::abs(spin.tilt)<1.6 && std::abs(spin.turn)<1.2 &&
        state.pitch < -38 && state.confirmed!=Time{} && std::abs(w.instrument.Fov()-74)<1) {
        // Translation of the pivot adds a vertical image displacement.
        // Bound its subtraction and require expansion of the correct sign.
        const double imageTime=std::clamp(elapsed(at,state.last),0.,.05);
        const double az=rad*(state.heading+state.yaw), p=rad*state.pitch;
        const double travel=vel[0]*std::sin(az)+vel[1]*std::cos(az);
        const double radial=travel*std::cos(p)+vel[2]*std::sin(p);
        const double down=-travel*std::sin(p)+vel[2]*std::cos(p);
        if(spin.dilation*radial>0 && std::abs(radial)>1.5) {
            const double inv=std::min(imageTime/80.,spin.dilation/radial);
            spin.tilt-=std::clamp(inv*down/rad,-.24,.24);
        }
    }
    state.track(at, spin, vel, w.instrument);""",
    )
    s = replace(
        s,
        "    int lastSupport{};",
        """    int lastSupport{};
    Time lastRay{};
    double rayPitch{};
    V rayPivot{};""",
    )
    s = replace(
        s,
        "    if (state.lastSupport == 0 || at - state.confirmed > 7s || state.confirmed == Time{} ||",
        """    rays.advance(at);
    const bool fresh = at - state.manual > 2s && player && measured <= at &&
                       at - measured <= 200ms && at - state.lastFlow <= 140ms &&
                       at - state.headingAt <= 140ms && std::abs(w.instrument.Fov()-74)<1;
    if (fresh && rays.turn!=-999 && key && out.speed<16) {
        const V point{(*player)[0],(*player)[1],(*player)[2]};
        if(state.confirmed!=Time{} && at-state.confirmed<=7s && std::abs(state.pitch-rays.turn)<12) {
            state.accept(at,rays.turn,.85,5.);
        } else if(rays.reacquire && state.lastRay!=Time{} && at-state.lastRay<1300ms &&
                  std::abs(state.rayPitch-rays.turn)<3 && out.speed<2 && spin.count>=16 &&
                  cv::norm(vel)<3 && cv::norm(point-state.rayPivot)<1.1) {
            state.turns.clear();
            state.confirmed={};
            state.accept(at,rays.turn,1.,70.);
        }
        state.lastRay=at;
        state.rayPitch=rays.turn;
        state.rayPivot=point;
    }
    const bool vertical = fresh && rays.vertical!=-999 && out.speed<3 &&
                          spin.count>=16 && state.confirmed==Time{};
    if (state.lastSupport == 0 || (!vertical && (at - state.confirmed > 7s || state.confirmed == Time{})) ||""",
    )
    s = replace(
        s,
        "at - state.headingAt > 420ms || !(std::abs(state.pitch) < 70))",
        "at - state.headingAt > 420ms || (!vertical && !(std::abs(state.pitch) < 70)))",
    )
    s = replace(
        s,
        "r.view = Reading{state.pitch, state.lastSupport};",
        "r.view = Reading{vertical ? rays.vertical : state.pitch, state.lastSupport};",
    )
    # Supply a motion estimate independently of lens / shoulder-offset selection.
    # The original speed range, age, prior confirmation, coordinate agreement
    # and all other AnchorPositionGuard checks remain in force.
    s = replace(
        s,
        "if (w.instrument.Forward() && measured <= at",
        """const bool forwardEvidence = policy == "kinetic" && w.instrument.Fov() > 79 &&
        at - w.motion.seen < 160ms &&
        std::abs(std::remainder(std::atan2(vel[0],vel[1]) / rad - w.motion.az, 360.)) < 25;
    if ((w.instrument.Forward() || forwardEvidence) && measured <= at""",
    )
    s = (
        "#include <filesystem>\n#include <fstream>\n#include <stdexcept>\n#include <string>\n#include <cstdlib>\n"
        + s
    )
    if "ReadInstrument" in s or "gauge(" in s:
        raise ValueError("gauge path still present")
    runner = (HERE.parent / "field/replay.cpp").read_text(encoding="utf8")
    runner = replace(
        runner,
        "int main(",
        "namespace DirectionHud::Vision {void startLab(const char*,const char*,const char*);}\nint main(",
    )
    runner = replace(runner, "if (argc < 3)", "if (argc != 6)")
    runner = replace(
        runner, "cv::setNumThreads(1);", "cv::setNumThreads(1);\n    startLab(argv[3],argv[4],argv[5]);"
    )
    runner = splice(
        runner,
        "    const int period =",
        "    std::ifstream src",
        "    const int period=6, delay=2, stride=2;\n",
    )
    runner = splice(
        runner,
        "    const int low =",
        "    int i = 0,",
        "    constexpr int low=0, high=10000, restart=0;\n    int epoch=-1;\n",
    )
    runner = replace(
        runner,
        "!src.read((char*)panel.data, 384 * 890)",
        '(!std::string_view(argv[1]).ends_with(".obs") && !src.read((char*)panel.data, 384 * 890))',
    )
    s += """
namespace DirectionHud::Vision {
void startLab(const char* mode, const char* flow, const char* csv) {
    configure(mode, flow, csv);
}
}
"""
    OUT.mkdir(exist_ok=True, parents=True)
    for stem, code in [("vision", s), ("replay", runner)]:
        (OUT / f"{stem}.cpp").write_text(code, encoding="utf8")


if __name__ == "__main__":
    assemble()
