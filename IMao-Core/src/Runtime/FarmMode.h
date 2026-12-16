#pragma once
#include "UiLanguage.h"
#include <atomic>
#include <stdexcept>

// 刷怪采集模式配置：在跟随路线导航时，目标进入设定的小地图触发像素范围后自动标记完成。
// 仅对每日刷新的点位（采集物、敌人、每日自由点）生效，记录写入 FarmCompletionStore。
namespace FarmMode {
// 目标方向指示距离小地图中心玩家箭头的触发像素范围。
inline constexpr int DefaultRangePixels = 30;
inline constexpr int MinimumRangePixels = 5;
inline constexpr int MaximumRangePixels = 120;

class Range {
public:
    static int Pixels() { return pixels_.load(std::memory_order_relaxed); }
    static void Validate(int pixels) {
        if (pixels < MinimumRangePixels || pixels > MaximumRangePixels)
            throw std::invalid_argument(DisplayLanguage::Choose("刷怪采集触发范围必须在 5–120 像素之间", "Farming range must be 5–120 pixels"));
    }
    static void Apply(int pixels) { Validate(pixels); pixels_.store(pixels, std::memory_order_relaxed); }
private:
    inline static std::atomic<int> pixels_{DefaultRangePixels};
};
} // namespace FarmMode
