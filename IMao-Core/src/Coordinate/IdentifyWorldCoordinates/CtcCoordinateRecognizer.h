#pragma once

#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

// 纯 CPU 轻量单行 CTC 坐标识别器：支持「默认通用（原生高清 v1）」与「云游戏增强（v2）」双档位，无 DirectML 依赖。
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
    nlohmann::json Recognize(const cv::Mat& crop, bool calibrated, Timing* timing = nullptr);
    nlohmann::json RuntimeInfo() const;

private:
    struct State;
    void Initialize();

    std::filesystem::path directory_;
    bool cloudEnhanced_ = false;
    std::unique_ptr<State> state_;
};
