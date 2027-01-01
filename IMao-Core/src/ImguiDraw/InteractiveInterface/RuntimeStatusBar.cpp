#include "../../Runtime/UiLanguage.h"
#include "../../Runtime/OverlayUiScale.h"
#include "../../Runtime/GameCaptureTarget.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "RuntimeStatusBar.h"
#include "../UiTextFont.h"
#include "../../Runtime/RuntimeStatus.h"
#include "../../Runtime/RouteGamepadBridge.h"
#include "../Items/DrawItemBase.h"
#include "../ImGuiOverWindows.h"
#include <cfloat>
#include <string>

namespace {
// 黑曜石遥测三态色板：正常青玉 / 恢复香槟金 / 异常朱红
constexpr ImU32 kStatusOk = IM_COL32(0x7E, 0xD4, 0xC0, 255);
constexpr ImU32 kStatusWarn = IM_COL32(0xDE, 0xC4, 0x86, 255);
constexpr ImU32 kStatusErr = IM_COL32(0xE8, 0x76, 0x78, 255);
constexpr ImU32 kBgObsidian = IM_COL32(0x13, 0x15, 0x19, 244);
constexpr ImU32 kBgInnerDial = IM_COL32(0x1D, 0x22, 0x2B, 245);
constexpr ImU32 kBorderOuter = IM_COL32(0x3D, 0x41, 0x4A, 228);
constexpr ImU32 kInkPrimary = IM_COL32(0xF1, 0xF0, 0xEB, 255);
constexpr ImU32 kInkSecondary = IM_COL32(0xA4, 0xA8, 0xB2, 255);

struct StatusLayout {
    // 将可用性与可见性分开：状态栏与状态球是独立开关，关闭状态栏不影响状态球显示。
    bool available = false;
    bool visible = false;
    float scale = 1, secondLineHeight = 0;
    OverlayPanel::Rect bounds;
    std::string first, second;
    ImU32 color = kStatusOk;
};
StatusLayout layout;
ImFont* uiFont = nullptr;

const char* GameStateText(const std::string& state) {
    if (state == "gameplay") return DisplayLanguage::Choose("小地图", "Minimap");
    if (state == "bigMap") return DisplayLanguage::Choose("大地图", "World map");
    if (state == "enteringBigMap") return DisplayLanguage::Choose("正在打开大地图", "Opening map");
    if (state == "leavingBigMap") return DisplayLanguage::Choose("正在返回游戏", "Returning to game");
    return DisplayLanguage::Choose("等待游戏界面", "Waiting for game");
}

std::string LocalizationText(const std::string& state) {
    if (state == "tracking") return DisplayLanguage::Choose("小地图追踪中", "Tracking");
    if (state == "mapTracking") return DisplayLanguage::Choose("大地图定位完成", "Map located");
    if (state == "mapLocating") return DisplayLanguage::Choose("大地图定位中", "Locating map");
    if (state == "stale") return DisplayLanguage::Choose("等待更新定位", "Awaiting update");
    if (state == "recovering") return DisplayLanguage::Choose("正在恢复定位", "Recovering");
    return DisplayLanguage::Choose("等待定位", "Locating");
}

void DrawDiamond(ImDrawList* draw, ImVec2 center, float half, ImU32 color) {
    draw->AddQuadFilled(
        ImVec2(center.x, center.y - half),
        ImVec2(center.x + half, center.y),
        ImVec2(center.x, center.y + half),
        ImVec2(center.x - half, center.y),
        color);
}
}

void RuntimeStatusBar::SetUiFont(ImFont* font) { uiFont = font; OverlayTextFont::highResolution = font; }
ImFont* RuntimeStatusBar::UiFont() { return uiFont ? uiFont : ImGui::GetFont(); }
float RuntimeStatusBar::Scale() { return layout.scale; }
float RuntimeStatusBar::ToolbarTop() { return layout.visible ? layout.bounds.bottom + 12 * layout.scale : 18 * layout.scale; }

void RuntimeStatusBar::Prepare(HWND gameWindow, bool bigMap) {
    layout = {};
    RECT client{}; if (!GameCaptureTarget::Client(gameWindow, client)) return;
    layout.scale = static_cast<float>(OverlayUiScale::Effective(bigMap ? OverlayUiScale::Part::MapStatus : OverlayUiScale::Part::MinimapStatus,
        static_cast<float>(GetDpiForWindow(gameWindow)),
        static_cast<float>(client.right), static_cast<float>(client.bottom)));
    layout.scale = std::min({layout.scale, client.right / 500.0f, client.bottom / 250.0f});
    const auto status = RuntimeStatus::Snapshot();
    layout.available = status.coreState == "running" && DrawItemBase::IsMarkerDisplayContext(gameWindow);
    layout.visible = layout.available && (bigMap ? status.mapStatusBarEnabled : status.statusBarEnabled);
    if (!layout.available) return;
    const auto s = layout.scale;
    const float width = std::min(450 * s, std::max(1.0f, client.right - 32 * s));
    layout.first = "IMao  ·  " + LocalizationText(status.localization);
    layout.second = std::string(GameStateText(status.gameState));
    if (status.gameState == "bigMap") layout.second += " · " + std::to_string(status.mapMarkers) + DisplayLanguage::Choose(" 个标记", " markers");
    else if (status.gameState == "gameplay") layout.second += " · " + std::to_string(status.minimapMarkers) + DisplayLanguage::Choose(" 个标记", " markers");
    if (status.frameMilliseconds > 0) layout.second += " · " + std::to_string(status.frameMilliseconds) + " ms";
    if (status.localization == "stale") layout.second += DisplayLanguage::Choose(" · 定位暂留", " · Last position");
    if (status.localization == "faulted") layout.color = kStatusErr;
    else if (status.localization == "recovering" || status.localization == "stale" || status.localization == "mapLocating")
        layout.color = kStatusWarn;
    if (!status.hint.empty()) {
        layout.second += " · " + status.hint;
        layout.color = kStatusWarn;
    }
    const auto returning = RouteGamepadBridge::Shared().ReturnDisplay(gameWindow, DrawItemBase::MarkerProfile());
    if (returning.visible) {
        layout.first = returning.failed ? DisplayLanguage::Choose("IMao  ·  未能返回游戏", "IMao  ·  Could not return")
            : DisplayLanguage::Choose("IMao  ·  正在返回游戏", "IMao  ·  Returning to game");
        layout.second = returning.Message();
        layout.color = kStatusWarn;
    }
    // 测量与绘制统一采用同一折行宽度，避免临界文案多算一行造成底边下移。
    const float wrapWidth = std::max(1.0f, width - 32.0f * s);
    layout.secondLineHeight = UiFont()->CalcTextSizeA(14 * s, FLT_MAX, wrapWidth, layout.second.c_str()).y;
    // 严格保留原有顶部居中坐标，确保玩家开关大地图时状态栏不产生位置跳动。
    const float top = 18 * s;
    layout.bounds = {(client.right - width) / 2, top, (client.right + width) / 2, top + 43 * s + layout.secondLineHeight};
}

void RuntimeStatusBar::Draw(HWND) {
    if (!layout.visible) return;
    const auto& box = layout.bounds;
    const float s = layout.scale;
    const float radius = 4.0f * s;
    auto* draw = ImGui::GetForegroundDrawList();
    // 黑曜石 4px 微倒角遥测条 + 左侧 3px 状态色标 + 菱形刻度 ◆
    draw->AddRectFilled(ImVec2(box.left, box.top + 3 * s), ImVec2(box.right, box.bottom + 3 * s), IM_COL32(0, 0, 0, 88), radius);
    draw->AddRectFilled(ImVec2(box.left, box.top), ImVec2(box.right, box.bottom), kBgObsidian, radius);
    draw->AddRect(ImVec2(box.left, box.top), ImVec2(box.right, box.bottom), kBorderOuter, radius, 0, 1.0f);
    draw->AddRectFilled(ImVec2(box.left + 1.0f, box.top + 3 * s), ImVec2(box.left + 4.0f * s, box.bottom - 3 * s), layout.color, 1.0f);
    DrawDiamond(draw, ImVec2(box.left + 17 * s, box.top + 20 * s), 3.6f * s, layout.color);
    draw->AddText(UiFont(), 17 * s, ImVec2(box.left + 28 * s, box.top + 10 * s), kInkPrimary, layout.first.c_str());
    draw->AddText(UiFont(), 14 * s, ImVec2(box.left + 17 * s, box.top + 34 * s), kInkSecondary,
        layout.second.c_str(), nullptr, box.Width() - 32 * s);
}

RECT RuntimeStatusBar::ReservedBounds() {
    RECT rect{};
    if (!layout.available) return rect;
    rect.left = static_cast<LONG>(layout.bounds.left);
    rect.top = static_cast<LONG>(layout.bounds.top);
    rect.right = static_cast<LONG>(layout.bounds.right + 0.5f);
    rect.bottom = static_cast<LONG>(layout.bounds.bottom + 0.5f);
    return rect;
}

bool RuntimeStatusBar::DrawCompact(float centerX, float centerY, float radius) {
    if (!layout.available || radius <= 0.0f) return false;
    auto* draw = ImGui::GetForegroundDrawList();
    const ImVec2 center(centerX, centerY);
    const float thickness = std::max(1.0f, radius * 0.11f);
    // 黑曜石双环表盘：外环细银边 + 黑曜石盘体 + 内凹微环 + 居中状态菱形微芯
    draw->AddCircleFilled(ImVec2(center.x, center.y + radius * 0.12f), radius, IM_COL32(0, 0, 0, 96));
    draw->AddCircleFilled(center, radius, kBgObsidian);
    draw->AddCircleFilled(center, radius * 0.72f, kBgInnerDial);
    DrawDiamond(draw, center, radius * 0.44f, layout.color);
    draw->AddCircle(center, radius, kBorderOuter, 0, thickness);
    return true;
}
