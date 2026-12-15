#pragma once
#include "App/MinimapFix.h"

template<class Check>
void TestMinimapFix(Check check) {
    using Source = MinimapFix::Source;
    using namespace std::chrono_literals;
    const auto t = MinimapFix::Clock::time_point{} + 8s;
    const MinimapFix readout{Source::Readout, t, 5};
    const MinimapFix tracked{Source::Local, t, 6};
    const MinimapFix contour{Source::Relative, t, 7};
    const MinimapFix global{Source::Global, t, 8};
    const MinimapFix terrain{Source::ResumeTerrain, t, 9};

    check(!readout.Visual() && !readout.Recognition() && readout.Independent() &&
          !readout.UpdatesReference(), "OCR refreshes the fix but never seeds a visual reference");
    check(tracked.Visual() && !tracked.Recognition() && tracked.UpdatesReference() &&
          tracked.Independent(), "local SURF writes an independent visual reference");
    check(contour.Visual() && contour.Relative() && !contour.Independent() &&
          !contour.UpdatesReference(), "relative tracking cannot refresh an absolute anchor");
    check(global.Recognition() && global.Independent() && global.UpdatesReference(),
          "global reacquisition seeds the visual reference");
    check(terrain.Recognition() && terrain.Relative() && terrain.Independent() &&
          !terrain.UpdatesReference(), "confirmed terrain resume counts as recovery without replacing the image");
    check(!readout.CanReplace(t + 1ms) && !global.CanReplace(t + 1ms) && tracked.CanReplace(t) &&
          contour.CanReplace(t + 1ms), "older absolute fixes cannot overwrite newer captures");

    const Coordinate origin{0, 0};
    check(tracked.CheckJump({144.6, 0}, origin, t).Allowed() &&
          !readout.CheckJump({144.7, 0}, origin, t + 1ms).Allowed(),
          "visual and OCR use the same minimum jump allowance in world units");
    check(global.CheckJump({0, 300}, origin, t - 3s).Allowed() &&
          !terrain.CheckJump({0, 300}, origin, t - 100ms).Allowed(),
          "the jump budget uses capture time and both axes");
}
