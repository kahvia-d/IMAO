#pragma once
#include "App/MapViewportMatch.h"
#include "Feature/Match/StreamingSurf.h"
#include "Feature/Match/ViewportWorkerPool.h"
#include <chrono>
#include <nlohmann/json.hpp>

// Controlled feature study. Each accepted terrain frame supplies both a
// reference and resampled queries with known geometry. The transforms are
// independent of the localizer's estimated position and scale.
class ViewportFeatures {
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    ViewportWorkerPool pool_;
    struct Detector {
        const char* name;
        cv::Ptr<cv::Feature2D> algorithm;
        ImageFeatureData previous;
    };
    std::array<Detector, 3> detectors_{{
        {"SURF", {}}, {"ORB", cv::ORB::create(2400)}, {"AKAZE", cv::AKAZE::create()}
    }};
    int previousScene_ = 0;

    static double Ms(Clock::time_point t) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    }
    ImageFeatureData Extract(Detector& method, const cv::Mat& input) {
        ImageFeatureData data;
        if (!method.algorithm)
            ExtractViewportSurf(input, data.imgKeypoints, data.imgDescriptors, {}, nullptr, 0, &pool_);
        else method.algorithm->detectAndCompute(input, cv::noArray(), data.imgKeypoints, data.imgDescriptors);
        return data;
    }
    static MapViewportLocalizationResult Fit(const cv::Mat& image, const ImageFeatureData& query,
                                              const ImageFeatureData& map) {
        MapViewportLocalizationResult r;
        if (query.imgDescriptors.empty() || map.imgDescriptors.rows < 2) return r;
        const bool binary = map.imgDescriptors.type() == CV_8UC1;
        cv::BFMatcher matcher(binary ? cv::NORM_HAMMING : cv::NORM_L2);
        std::vector<std::vector<cv::DMatch>> pairs;
        matcher.knnMatch(query.imgDescriptors, map.imgDescriptors, pairs, 2);
        std::vector<cv::DMatch> good;
        for (auto& pair : pairs) {
            if (pair.size() != 2 || pair[0].distance >= pair[1].distance * (binary ? .78f : .62f) ||
                (!binary && pair[0].distance > .50f)) continue;
            good.push_back(pair.front());
        }
        r.accepted = MapViewportMatch::TryMatch(query, image, map, good, r);
        return r;
    }
public:
    Json Compare(const cv::Mat& crop, int scene) {
        cv::Mat color, gray;
        cv::resize(crop, color, {1024,504}, 0, 0, cv::INTER_AREA);
        cv::cvtColor(color, gray, cv::COLOR_BGR2GRAY);
        Json report = Json::array();
        for (auto& detector : detectors_) {
            const auto refStart = Clock::now();
            auto ref = Extract(detector, gray);
            const auto refMs = Ms(refStart);
            // A different accepted scene is a useful negative control;
            // report it separately because its identity is model-derived.
            const bool other = previousScene_ != 0 && previousScene_ != scene;
            for (int width : {720, 480, 320, 240}) {
                const cv::Rect source(527-width/2, 242-width/4, width, width/2);
                cv::Mat query;
                cv::resize(gray(source), query, {480,240}, 0, 0, width > 480 ? cv::INTER_AREA : cv::INTER_CUBIC);
                query.convertTo(query, CV_8U, .92, 7);
                const auto start = Clock::now();
                const auto data = Extract(detector, query);
                const double extractMs = Ms(start);
                const auto search = Clock::now();
                const auto positive = Fit(query, data, ref);
                const auto matchMs = Ms(search);
                const double error = positive.accepted ? std::hypot(positive.centerMapCoordinate.x - 527,
                    positive.centerMapCoordinate.y - 242) : -1.;
                const double spanError = positive.accepted ?
                    std::abs(cv::norm(positive.captureCorners[1] - positive.captureCorners[0]) - width) : -1.;
                Json record = {{"method", detector.name}, {"factor", 480./width},
                    {"referenceMs", refMs}, {"extractMs", extractMs}, {"matchMs", matchMs},
                    {"referenceBytes", ref.imgDescriptors.total()*ref.imgDescriptors.elemSize()},
                    {"bytes", data.imgDescriptors.total()*data.imgDescriptors.elemSize()},
                    {"points", data.imgDescriptors.rows}, {"inliers", positive.inlierCount},
                    {"accepted", positive.accepted}, {"centerError", error}, {"spanError", spanError},
                    {"accurate", positive.accepted && error <= 2 && spanError <= 3}};
                if (other) record["crossSceneAccepted"] = Fit(query, data, detector.previous).accepted;
                report.push_back(std::move(record));
            }
            detector.previous = std::move(ref);
        }
        previousScene_ = scene;
        return report;
    }
};
