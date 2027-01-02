#pragma once
#include "Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.h"
#include "Coordinate/HudLayout.h"
#include "Runtime/CapturePixels.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

// Replay the CTC input from a recorded client rectangle (e.g. a lossless
// bottom-left strip), without reconstructing a full frame or changing labels.
inline int ReplayCtc(const std::filesystem::path& root, const std::filesystem::path& manifestPath,
                     const std::filesystem::path& output, bool partial) {
    using json = nlohmann::json;
    try {
        std::ifstream input(manifestPath);
        const auto manifest = json::parse(input);
        CtcCoordinateRecognizer ctc(root / "Assets" / "models" / "coordinate-ctc");
        const bool trace = manifest.value("includeDetections", false);
        json results = json::array();
        std::vector<double> times;
        size_t accepted = 0;
        // The checked-in CoordinateOffline corpus calls these "frames".
        const auto& samples = manifest.at(manifest.contains("samples") ? "samples" : "frames");
        for (const auto& sample : samples) {
            const auto path = root / sample.at("image").get<std::string>();
            auto stored = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
            if (stored.empty()) throw std::runtime_error("Cannot read CTC replay frame");
            cv::Size size = stored.size();
            cv::Rect source({}, size);
            if (sample.contains("sourceRect")) {
                const auto xywh = sample.at("sourceRect").get<std::array<int,4>>();
                const auto client = sample.at("contentSize").get<std::array<int,2>>();
                size = {client[0], client[1]};
                source = {xywh[0], xywh[1], xywh[2], xywh[3]};
            }
            const auto request = CtcCoordinateRecognizer::Region(size);
            const auto box = partial ? hud::CaptureRegions(hud::Layout::For(size)).back() : request;
            if (source.size() != stored.size() || request.empty() || (box & source) != box)
                throw std::runtime_error("CTC replay missing source pixels");
            auto region = stored(box - source.tl());
            cv::Mat bgra;
            if (region.channels() == 4) bgra = region.clone();
            else cv::cvtColor(region, bgra, region.channels() == 1 ? cv::COLOR_GRAY2BGRA : cv::COLOR_BGR2BGRA);
            const auto frame = CapturePixels::Packed(bgra.reshape(4, 1), size, {box});
            const auto crop = frame(request);
            if (crop.size() != request.size()) throw std::runtime_error("Invalid CTC crop geometry");
            json detection;
            const auto start = std::chrono::steady_clock::now();
            auto selected = ctc.Recognize(crop, size == cv::Size(2560, 1440), nullptr,
                                          trace ? &detection : nullptr);
            const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            times.push_back(ms);
            if (!selected.is_null()) ++accepted;
            results.push_back({{"id", sample.at("id")}, {"selected", std::move(selected)}, {"ms", ms}});
            if (trace) results.back()["detection"] = std::move(detection);
        }
        if (times.empty()) throw std::runtime_error("No CTC replay frames");
        std::sort(times.begin(), times.end());
        json summary = {{"hud",partial},{"count",times.size()},{"accepted",accepted},{"p50",times[times.size()/2]},
            {"p95",times[(times.size()-1)*95/100]}, {"runtime",ctc.RuntimeInfo()}};
        std::cout << summary.dump() << std::endl;
        std::ofstream report(output);
        report << json{{"summary",summary},{"samples",std::move(results)}} << std::endl;
        if (!report) throw std::runtime_error("Cannot save CTC replay");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
