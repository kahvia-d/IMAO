#pragma once
#include "Content.h"
#include <optional>
#include <string>

namespace guide {

// 持久化存储三类局内浮窗的相对位置偏移（"guide"、"assistant"、"chooser" 三键各自独立）。
// 仅保存相对于游戏客户区可用位移范围的归一化比例 (rx, ry ∈ [0, 1])，
// 换分辨率、换屏或 DPI 缩放后仍自动钳回可视工作区且保持原有停靠方位。
struct SavedPlacement {
    double rx = 0.0;
    double ry = 0.0;
};

namespace PlacementStore {
inline fs::path FilePath() {
    return StructuredLogger::ApplicationDataDirectory() / "guide-window-placements.json";
}

// 区分「文件不存在（正常初始态）」与「文件存在但读取/解析失败（禁止覆盖，防止误清空另两类窗口的位置）」。
inline std::optional<Json> ReadAllStrict() {
    const auto path = FilePath();
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        if (ec) {
            Note("guide-placement-stat-failed");
            return std::nullopt;
        }
        return Json::object();
    }
    try {
        auto doc = ReadJson(path, 64 * 1024);
        if (doc.is_object()) return doc;
        Note("guide-placement-non-object");
    } catch (...) {
        Note("guide-placement-read-failed");
    }
    return std::nullopt;
}

inline std::optional<SavedPlacement> Load(const std::string& key) {
    const auto docOpt = ReadAllStrict();
    if (!docOpt) return std::nullopt;
    const auto& doc = *docOpt;
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_object()) return std::nullopt;
    if (!it->contains("rx") || !it->contains("ry")) return std::nullopt;
    if (!it->at("rx").is_number() || !it->at("ry").is_number()) return std::nullopt;
    const double rx = it->at("rx").get<double>();
    const double ry = it->at("ry").get<double>();
    if (!std::isfinite(rx) || !std::isfinite(ry)) return std::nullopt;
    return SavedPlacement{std::clamp(rx, 0.0, 1.0), std::clamp(ry, 0.0, 1.0)};
}

inline bool Save(const std::string& key, double rx, double ry) {
    if (!std::isfinite(rx) || !std::isfinite(ry)) return false;
    auto docOpt = ReadAllStrict();
    if (!docOpt) return false;
    try {
        auto& doc = *docOpt;
        doc[key] = Json{{"rx", std::clamp(rx, 0.0, 1.0)}, {"ry", std::clamp(ry, 0.0, 1.0)}};
        WriteFileAtomic(FilePath(), doc.dump());
        return true;
    } catch (...) {
        Note("guide-placement-write-failed");
        return false;
    }
}

inline bool Clear(const std::string& key) {
    auto docOpt = ReadAllStrict();
    if (!docOpt) return false;
    try {
        auto& doc = *docOpt;
        if (!doc.contains(key)) return true;
        doc.erase(key);
        WriteFileAtomic(FilePath(), doc.dump());
        return true;
    } catch (...) {
        Note("guide-placement-clear-failed");
        return false;
    }
}

// 根据目标窗口当前屏幕坐标与游戏基准矩形，换算并落盘归一化相对位置。
inline bool CaptureAndSave(const std::string& key, RECT winRect, RECT base) {
    const int winW = winRect.right - winRect.left;
    const int winH = winRect.bottom - winRect.top;
    const int spanX = std::max(1, int(base.right - base.left) - winW);
    const int spanY = std::max(1, int(base.bottom - base.top) - winH);
    const double rx = std::clamp(double(winRect.left - base.left) / spanX, 0.0, 1.0);
    const double ry = std::clamp(double(winRect.top - base.top) / spanY, 0.0, 1.0);
    return Save(key, rx, ry);
}

// 将已保存的归一化比例还原为安全屏幕坐标，并严格钳位到显示器工作区内。
inline POINT Resolve(const SavedPlacement& saved, RECT base, RECT workArea, int winW, int winH) {
    const int spanX = std::max(0, int(base.right - base.left) - winW);
    const int spanY = std::max(0, int(base.bottom - base.top) - winH);
    const int rawX = base.left + int(std::lround(saved.rx * spanX));
    const int rawY = base.top + int(std::lround(saved.ry * spanY));
    const int minX = workArea.left;
    const int maxX = std::max(minX, int(workArea.right) - winW);
    const int minY = workArea.top;
    const int maxY = std::max(minY, int(workArea.bottom) - winH);
    return POINT{std::clamp(rawX, minX, maxX), std::clamp(rawY, minY, maxY)};
}

// 直接按目标矩形所在显示器查询有效 DPI，彻底避免为了调用 GetDpiForWindow 而把可见窗口瞬移到屏幕左上角。
inline UINT MonitorDpiForRect(RECT bounds, HWND fallback = nullptr) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const GetDpiForMonitorFn getDpiForMonitor = []() -> GetDpiForMonitorFn {
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        return shcore ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
    }();
    if (getDpiForMonitor) {
        if (HMONITOR mon = MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST)) {
            UINT dpiX = 96, dpiY = 96;
            if (SUCCEEDED(getDpiForMonitor(mon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY)) && dpiX >= 72)
                return dpiX;
        }
    }
    if (fallback) {
        const UINT dpi = GetDpiForWindow(fallback);
        if (dpi >= 72) return dpi;
    }
    return 96;
}
} // namespace PlacementStore
} // namespace guide
