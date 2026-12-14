#include "App/MapViewportFreshness.h"
#include "App/MapViewportPredictor.h"
#include <opencv2/opencv.hpp>
#include <iostream>
int main() {
    int failures=0;
    const auto check=[&](bool passed,const char* message){if(!passed){std::cerr<<"FAIL "<<message<<'\n';++failures;}};
    MapViewportFreshness gate;
    check(!gate.Due(false,5000,5000),"local tasks are never preempted by global freshness polling");
    check(!gate.Due(true,249,5000),"short global tasks can finish without extra frame work");
    check(gate.Due(true,250,5000),"long global tasks inspect fresh image evidence");
    check(!gate.Observe(false),"one bad capture does not cancel a task");
    check(!gate.Due(true,499,5249),"freshness checks are rate limited");
    check(gate.Due(true,500,5250),"second independent check is permitted after interval");
    check(gate.Observe(false),"two failed bridges retire stale work");
    gate.Reset();
    check(gate.Due(true,250,100),"new request resets its polling clock");
    check(!gate.Observe(false) && !gate.Observe(true) && !gate.Observe(false),"successful bridge clears prior failures");
    cv::Mat source(256,256,CV_8UC1);cv::RNG(73).fill(source,cv::RNG::UNIFORM,0,256);
    cv::GaussianBlur(source,source,{3,3},0);
    cv::Mat moved;const cv::Mat transform=(cv::Mat_<double>(2,3)<<1,0,8,0,1,4);
    cv::warpAffine(source,moved,transform,source.size());
    check(MapViewportPredictor::CanRetainRequestFrame(source,source),"stationary textured frames remain eligible");
    check(MapViewportPredictor::CanRetainRequestFrame(source,moved),"bridgeable pans are not cancelled merely for moving");
    const cv::Mat flat=cv::Mat::zeros(256,256,CV_8UC1);
    cv::Mat sparse=flat.clone();
    source(cv::Rect(80,80,40,40)).copyTo(sparse(cv::Rect(80,80,40,40)));
    check(MapViewportPredictor::CanRetainRequestFrame(flat,flat),"stationary flat frames do not starve global search");
    check(MapViewportPredictor::CanRetainRequestFrame(sparse,sparse),"stationary concentrated support does not require a motion fit");
    const cv::Mat nearStatic=sparse+1;
    check(MapViewportPredictor::CanRetainRequestFrame(sparse,nearStatic),"minor readback intensity variation does not retire stationary work");
    cv::Mat unrelated(source.size(),CV_8UC1);cv::RNG(313).fill(unrelated,cv::RNG::UNIFORM,0,256);
    check(!MapViewportPredictor::CanRetainRequestFrame(source,unrelated),"unrelated captured terrain cannot witness old results");
    check(!MapViewportPredictor::CanRetainRequestFrame(source,cv::Mat{}) &&
        !MapViewportPredictor::CanRetainRequestFrame(source,cv::Mat::zeros(100,100,CV_8UC1)),"empty and resized frames fail safely");

    // A failed opening preview can still have a perfectly trackable faded
    // retry. Only the first full request can yield to two clearer images.
    cv::Mat faint;
    source.convertTo(faint, CV_8U, .42, 34.);
    bool appeared = false;
    const bool related = MapViewportPredictor::CanRetainRequestFrame(faint, source, &appeared);
    check(related && appeared, "same geometry with widespread new detail is a fading-in map");
    gate.Reset(true);
    check(!gate.Observe(related, appeared) && gate.Observe(related, appeared),
        "opening retry yields after two clearer observations");
    gate.Reset();
    check(!gate.Observe(related, appeared) && !gate.Observe(related, appeared),
        "a replacement or normal search cannot be preempted again by the fade");
    gate.Reset(true);
    check(!gate.Observe(true, true) && !gate.Observe(true, false) && !gate.Observe(true, true),
        "a transient contrast change cannot cancel the opening search");
    check(!gate.Observe(false) && !gate.Observe(true, true),
        "one untrackable image must not count as a second clearer image");
    cv::Mat brighter = faint + 25;
    check(MapViewportPredictor::CanRetainRequestFrame(faint, brighter, &appeared) && !appeared,
        "brightness alone does not add terrain");
    check(MapViewportPredictor::CanRetainRequestFrame(source, moved, &appeared) && !appeared,
        "a normal pan does not trigger the opening refresh");
    cv::Mat partial = faint.clone();
    source(cv::Rect(0,0,64,256)).copyTo(partial(cv::Rect(0,0,64,256)));
    check(MapViewportPredictor::CanRetainRequestFrame(faint, partial, &appeared) && !appeared,
        "one changed side panel does not trigger an opening refresh");

    // Project a non-square BGRA crop through both paths. The exact thumbnail
    // observed by the predictor must outlive the capture and the predictor.
    const auto fullCrop = [](const cv::Mat& mono) {
        cv::Mat scaled, color;
        cv::resize(mono, scaled, cv::Size(2048, 1008));
        cv::cvtColor(scaled, color, cv::COLOR_GRAY2BGRA);
        return color;
    };
    auto a = fullCrop(source), b = fullCrop(moved);
    MapViewportPrediction pose, reference, actual;
    pose.sceneId = 1;
    pose.centerMapCoordinate = {1000, 2000};
    pose.captureCorners = {{872, 1872}, {1128, 1872}, {1128, 2128}, {872, 2128}};
    int oldSupport = 0, newSupport = 0;
    double oldScale = 0, newScale = 0;
    check(MapViewportPredictor::TryBridgePrediction(a, b, pose, reference, &oldSupport, &oldScale),
        "full-resolution control establishes a bridge");
    MapViewportPredictor predictor;
    MapViewportPrediction ignored;
    predictor.ObserveFrame(a, ignored);
    MapViewportFrame first{a.size(), predictor.TrackingFrame()};
    predictor.ObserveFrame(b, ignored);
    MapViewportFrame next{b.size(), predictor.TrackingFrame()};
    check(first.tracking.u != a.u && first.tracking.total() * first.tracking.elemSize() == 65536,
        "pending evidence holds a 64 KiB thumbnail without pinning the full crop");
    a.release(); b.release(); predictor.Reset();
    check(first.Compatible(next) && !first.Compatible({cv::Size(1280,630), next.tracking}) &&
        !first.Compatible({}), "equal thumbnail sizes do not conceal a client resize or a lost frame");
    check(MapViewportPredictor::TryBridgePrediction(first.tracking, next.tracking, pose, actual,
        &newSupport, &newScale) && oldSupport == newSupport && oldScale == newScale &&
        actual.centerMapCoordinate.x == reference.centerMapCoordinate.x &&
        actual.centerMapCoordinate.y == reference.centerMapCoordinate.y &&
        actual.captureCorners == reference.captureCorners, "shared thumbnails preserve exact motion and geometry");
    if(!failures)std::cout<<"All viewport freshness tests passed.\n";
    return failures?1:0;
}
