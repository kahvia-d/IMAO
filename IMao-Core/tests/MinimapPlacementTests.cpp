#include "Runtime/MinimapPlacement.h"
#include <opencv2/imgproc.hpp>
#include <iostream>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

int main() {
    int failures = 0;
    auto check = [&](bool value, const char* why) {
        if (!value) { std::cerr << "FAIL " << why << '\n'; ++failures; }
    };
    const auto t = Clock::time_point{} + 10s;
    const RECT rect{0,0,3840,2160};
    const double scale = 370.0 / 184.0 / 1.868765;
    const auto geometry = GetMinimapProjectionGeometry(rect, scale);
    const cv::Rect roi{geometry.left,geometry.top,geometry.width,geometry.height};
    const cv::Mat flat(roi.size(), CV_8UC4, cv::Scalar(90,90,90,255));
    auto capture = [&](std::uint64_t id, auto at, const cv::Mat& pixels) {
        return CapturedFrame{id, CapturePixels::Packed(pixels.reshape(4,1), {3840,2160}, {roi}), rect, at, 500ms, 3};
    };
    auto f = std::make_shared<OverlayFrame>();
    f->frameId = f->positionFrameId = 2549;
    f->geometryRevision = 3;
    f->playerScene = 7;
    f->focused = f->minimapVisible = true;
    f->clientRect = rect;
    f->capturedAt = t;
    f->motionImage = ScreenMotionTracker::FreezeSource(flat);
    f->motionRegion = roi;
    f->motionSourceSize = roi.size();
    f->minimapMotion = {{999,1214},geometry.center,geometry.pixelsPerMapUnit,7,30,2549,t,true};
    f->minimapVisual = {true,7,30,2549,t,scale,2549,t};
    const auto first = capture(2549,t,flat);
    const auto next = capture(2552,t+135ms,flat);
    MinimapPlacement display;
    auto result = display.Update(f, first, 2540, t+59ms);
    check(result.Projected() && result.Visible() && !result.Attached() && !result.Interactive(),
        "2549: a rejected reference still displays an accepted same-frame fix, without automation");
    check(result.motion.scale==1 && result.motion.offset.x==0 && result.motion.offset.y==0,
        "direct coordinates have no additional correction");
    const auto flatCounts = display.Tracker().LastAnchorCounts();
    check(flatCounts.pixels>=400 && flatCounts.corners==0 && flatCounts.patches==-1,
        "diagnostics distinguish missing corners from a rejected mask");
    cv::Mat blue(roi.size(),CV_8UC4,cv::Scalar(205,90,90,255));
    auto masked = std::make_shared<OverlayFrame>(*f);
    masked->motionImage = ScreenMotionTracker::FreezeSource(blue);
    check(display.Update(masked,capture(2549,t,blue),2540,t+70ms).Projected() &&
        display.Tracker().LastAnchorCounts().pixels==0 && display.Tracker().LastAnchorCounts().corners==-1,
        "masked terrain can display from proof while recording the rejected mask");
    check(display.Update(f,next,2540,t+188ms).Projected(), "cross-frame fallback");
    auto contour = std::make_shared<OverlayFrame>(*f);
    contour->minimapVisual.referenceFrame = 2544;
    contour->minimapVisual.referenceAt = t-540ms;
    check(display.Update(contour,next,2540,t+188ms).Projected(), "contour measured against a recent absolute reference");
    check(!display.Update(contour,next,2546,t+188ms).Visible(), "contour from a previous UI epoch");
    contour->minimapVisual.referenceAt = t-1900ms;
    check(!display.Update(contour,next,2540,t+188ms).Visible(), "contour must never extend its original reference");
    contour->minimapVisual.referenceFrame = 0;
    check(!display.Update(contour,next,2540,t+188ms).Visible(), "contour without an independent reference");
    check(!display.Update(f,next,2550,t+188ms).Visible(), "old UI epoch");
    auto newer = capture(2560,t+510ms,flat);
    auto republished = std::make_shared<OverlayFrame>(*f);
    republished->frameId = republished->minimapMotion.frameId = 2560;
    republished->capturedAt = republished->minimapMotion.capturedAt = t+510ms;
    check(!display.Update(republished,newer,2540,t+520ms).Visible(), "republishing cannot renew a stale fix");
    auto reject = [&](auto edit,const char* reason) {
        auto changed = std::make_shared<OverlayFrame>(*f);
        auto c = next;
        edit(*changed,c);
        MinimapPlacement clean;
        check(!clean.Update(changed,c,2540,t+188ms).Visible(), reason);
    };
    reject([](auto& s,auto&){ s.minimapVisual = {}; }, "relative or unconfirmed pose");
    reject([](auto& s,auto&){ s.positionFrameId++; }, "different position");
    reject([](auto& s,auto&){ s.minimapVisual.scene++; }, "different scene");
    reject([](auto& s,auto&){ s.minimapVisual.generation++; }, "different UI generation");
    reject([](auto& s,auto&){ s.minimapVisual.capturedAt+=1ms; }, "future fix");
    reject([](auto& s,auto&){ s.minimapMotion.reliable=false; }, "revoked tracking");
    reject([](auto& s,auto&){ s.minimapMotion.pixelsPerUnit*=2; }, "wrong scale");
    reject([](auto& s,auto&){ s.focused=false; }, "focus loss");
    reject([](auto& s,auto&){ s.mapVisible=true; }, "map conflict");
    reject([](auto& s,auto&){ s.minimapVisible=false; }, "hidden minimap");
    reject([](auto& s,auto&){ s.motionRegion.x++; }, "wrong region");
    reject([](auto& s,auto&){ s.motionImage=cv::Mat::zeros(1,1,CV_8UC4); }, "malformed stored source");
    reject([](auto&,auto& c){ c.image=CapturePixels::Packed(cv::Mat(1,100,CV_8UC4),{3840,2160},{{0,0,10,10}}); },
        "packed capture does not include the minimap");
    reject([](auto& s,auto&){ s.minimapReadout.active=true; }, "invalid OCR cannot use SURF");
    reject([](auto&,auto& c){ c.geometryRevision++; }, "viewport changed");
    reject([](auto&,auto& c){ c.image={}; }, "missing capture");
    reject([](auto&,auto& c){ c.maximumAge=30ms; }, "expired capture");

    cv::Mat gray(roi.size(), CV_8U), texture, shifted;
    cv::RNG rng(14);
    rng.fill(gray,cv::RNG::UNIFORM,30,160);
    cv::GaussianBlur(gray,gray,{5,5},0.85);
    cv::cvtColor(gray,texture,cv::COLOR_GRAY2BGRA);
    cv::warpAffine(texture,shifted,cv::Matx23d(1,0,6,0,1,-4),roi.size(),cv::INTER_LINEAR,cv::BORDER_REFLECT101);
    auto good = std::make_shared<OverlayFrame>(*f);
    good->motionImage = ScreenMotionTracker::FreezeSource(texture);
    display.Reset();
    check(display.Update(good,capture(2549,t,texture),2540,t+5ms).Attached(), "normal reference");
    result = display.Update(good,capture(2550,t+40ms,shifted),2540,t+50ms);
    check(result.Attached() && result.Interactive() && std::hypot(result.motion.offset.x-6,result.motion.offset.y+4)<0.6,
        "measured displacement takes priority exactly once");
    result = display.Update(good,next,2540,t+188ms);
    check(result.Projected() && !result.Interactive() && result.motion.offset.x==0 && result.motion.offset.y==0,
        "lost terrain uses the independent fix, never an old displacement");
    check(display.Update(good,next,2540,t+195ms).Projected(), "retry suppression is not a display veto");
    check(display.Update(good,capture(2553,t+219ms,shifted),2540,t+225ms).Attached(),
        "the next reliable measurement resumes tracking");
    auto other = std::make_shared<OverlayFrame>(*f);
    other->minimapVisual = {};
    other->minimapMotion.generation++;
    check(!display.Update(other,next,2540,t+230ms).Visible(), "hold cannot leak to another UI generation");
    auto ocr = std::make_shared<OverlayFrame>(*f);
    ocr->minimapReadout = ocr->minimapVisual;
    ocr->minimapVisual = {};
    result = display.Update(ocr,next,2540,t+240ms);
    check(result.Attached() && !result.Projected() && result.Interactive(), "existing OCR placement");
    check(display.Update(f,next,2540,t+245ms).Projected(), "OCR to SURF without a blank");
    auto relative = std::make_shared<OverlayFrame>(*good);
    relative->minimapVisual = {};
    display.Reset();
    check(display.Update(relative,capture(2549,t,texture),2540,t+20ms).Attached(), "relative with pixels");
    check(display.Update(relative,next,2540,t+140ms).mode==MinimapPlacement::Mode::Held,
        "the existing same-image measured hold is available");
    check(!display.Update(relative,next,2540,t+175ms).Visible(), "a hold cannot refresh itself");
    std::cout << "Minimap placement failures=" << failures << '\n';
    return failures ? 1 : 0;
}
