#pragma once

#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

// 共用的坐标字符定位与分轴解码，弱证据由选定的 CPU CTC 档位复核。
class CtcCoordinateRecognizer {
public:
    explicit CtcCoordinateRecognizer(const std::filesystem::path& directory);
    ~CtcCoordinateRecognizer();

    CtcCoordinateRecognizer(const CtcCoordinateRecognizer&) = delete;
    CtcCoordinateRecognizer& operator=(const CtcCoordinateRecognizer&) = delete;

    static cv::Rect Region(cv::Size frame);

    struct Timing {
        double firstPassMs = 0, enhancementMs = 0, retryMs = 0, memorySampleMs = 0;
    };
    static void WarmupColorConversion();
    nlohmann::json Recognize(const cv::Mat& crop, bool calibrated, Timing* timing = nullptr,
                             nlohmann::json* detection = nullptr);
    nlohmann::json RuntimeInfo() const;

private:
    struct State;
    void Initialize();

    std::filesystem::path directory_;
    bool cloudEnhanced_ = false;
    std::unique_ptr<State> state_;
};
