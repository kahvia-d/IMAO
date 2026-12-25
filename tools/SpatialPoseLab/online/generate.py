"""Assemble a standalone DLL in out/. The estimator has no file input API."""

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = Path("out/pose-online-1225")
sys.path.insert(0, str(HERE.parent / "general"))
import assemble as lab
from assemble import replace, splice


def build():
    lab.OUT = OUT
    lab.assemble()
    p = OUT / "vision.cpp"
    s = p.read_text(encoding="utf8")
    s = '#include "Runtime/SpatialAnchor.h"\n' + s
    s = replace(s, ", boom = 6.3;", ";\nthread_local double boom = 6.3;")
    s = splice(
        s,
        "std::ifstream registration;",
        "struct MotionLens {",
        (HERE / "online.inc").read_text(encoding="utf8") + '\nconst std::string policy="visual";\n',
    )
    s = splice(
        s,
        '        if(policy=="fusion"',
        "        return result;",
        """
        result.angle=pool.update(at,speed,estimate,{best,gain,span,curve});
""",
    )
    s = replace(s, "struct MotionLens {", "struct MotionLens {\n    VotePool pool;")
    s = replace(
        s,
        "    traceFlow(w.flow, panel, key, at);",
        """    auto flowStarted=Clock::now();
    w.flow.advance(panel,key);
    timing.flow=milliseconds(flowStarted);""",
    )
    s = replace(
        s,
        "        motion.observe(p, now.at);",
        """        if(speed>12 || cv::norm(velocity)<1.5) {
            auto started=Clock::now();
            motion.observe(p, now.at);
            timing.calibration=milliseconds(started);
        }""",
    )
    s = replace(
        s,
        "        if (!p.solve())",
        """        std::optional<Problem> seed;
        if (testArm(p)) seed.emplace(p);
        if (!p.solve())""",
    )
    s = replace(
        s,
        "        auto r = p.read(now.at);",
        """        depthSummary(p);
        if(seed)profileArm(*seed,p);
        auto r=p.read(now.at);""",
    )
    s = replace(
        s,
        "        out.fit = w.estimate();",
        """        auto solveStarted=Clock::now();
        out.fit=w.estimate();
        timing.solve=milliseconds(solveStarted)-timing.calibration-timing.profile;""",
    )
    s = splice(
        s,
        "    bridge(spin,at,",
        "    out.slope =",
        """
    auto callbackStart=Clock::now();
    auto loc=player.value_or(Location{});
    double feedback[]={elapsed(at,Time{}+20s)*60.,loc[0],loc[1],loc[2],elapsed(at,measured),heading.value_or(-1.),
        spin.tilt,spin.turn,spin.angle,spin.spread,double(spin.count),out.speed,
        state.confirmed==Time{}?-999.:state.pitch,w.instrument.Fov(),double(w.motion.initialCount),
        spin.dilation,vel[0],vel[1],vel[2],0.,-999.,-999.};
    if(!live.callback||live.callback(feedback,w.flow.marks.data(),int(w.flow.marks.size())))
        throw std::runtime_error("optical callback failed");
    if(!(std::abs(feedback[6])<25 && std::abs(feedback[19])<=24 &&
        (feedback[20]==-999||std::abs(feedback[20])<70) && (feedback[21]==-999||std::abs(feedback[21])<70)))
        throw std::runtime_error("invalid optical increment");
    spin.tilt=feedback[6];live.yaw=feedback[19];live.turn=feedback[20];live.vertical=feedback[21];
    timing.extra=milliseconds(callbackStart);
""",
    )
    s = replace(s, "    rays.advance(at);", "")
    s = s.replace("rays.", "live.").replace("assist.yaw", "live.yaw")
    s = replace(s, 'policy == "kinetic" && w.instrument.Fov()', "w.instrument.Fov()")
    s = s[: s.index("void startLab(")] + (HERE / "abi.inc").read_text(encoding="utf8") + "\n}\n"
    s = s.replace("} live;", "};\nthread_local Sensors live;").replace(
        "} timing;", "};\nthread_local Timing timing;"
    )
    for token in [
        '.state"',
        '.rays"',
        "ifstream",
        "startLab(",
        "traceFlow(",
        "ReadInstrument",
        "gauge(",
        "assist.",
    ]:
        if token in s:
            raise ValueError(token)
    p.write_text(s, encoding="utf8")


if __name__ == "__main__":
    build()
