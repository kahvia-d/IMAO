#include "../../Runtime/OverlayUiScale.h"
#include "Notification.h"
#include "../ImGuiOverWindows.h"
#include "../../Diagnostics/Diagnostics.h"

#include <algorithm>

std::vector<NotificationDatas> Notification::notifications;
std::thread Notification::timerThread;
std::atomic_bool Notification::timerStopFlag = false;
std::mutex Notification::notificationsMutex;

namespace {
constexpr ImGuiWindowFlags kWindowFlags = ImGuiWindowFlags_NoDecoration |
    ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
    ImGuiWindowFlags_NoMove;
}

void Notification::DrawInfo() {
    // 常规提示只进日志，不遮挡小地图；仅异常提示以黑曜石暗红微倒角卡片显示在右下角。
    std::vector<NotificationDatas> errors;
    {
        std::scoped_lock lock(notificationsMutex);
        for (const auto& notification : notifications) {
            if (notification.severity == NotificationSeverity::Error && notification.timeDuration > 0) {
                errors.push_back(notification);
            }
        }
    }
    if (errors.empty()) return;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float scale = OverlayUiScale::Frame(OverlayUiScale::Part::Hint);
    const float kPadding = 16.0f * scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * scale, 10 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * scale, 6 * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0x13 / 255.0f, 0x15 / 255.0f, 0x19 / 255.0f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x5C / 255.0f, 0x35 / 255.0f, 0x40 / 255.0f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0xF1 / 255.0f, 0xF0 / 255.0f, 0xEB / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0x24 / 255.0f, 0x28 / 255.0f, 0x30 / 255.0f, 1.0f));

    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(viewport->WorkSize.x - 2 * kPadding, viewport->WorkSize.y - 2 * kPadding));
    const ImVec2 position(viewport->WorkPos.x + viewport->WorkSize.x - kPadding,
        viewport->WorkPos.y + viewport->WorkSize.y - kPadding);
    ImGui::SetNextWindowPos(position, ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    bool open = true;
    if (ImGui::Begin("IMao Errors", &open, kWindowFlags)) {
        ImGui::SetWindowFontScale(scale);
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        // 左侧 3px 朱红异常刻度条
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(winPos.x + 1.0f, winPos.y + 3.0f * scale),
            ImVec2(winPos.x + 4.0f * scale, winPos.y + winSize.y - 3.0f * scale),
            IM_COL32(0xE8, 0x76, 0x78, 255), 1.0f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.0f, viewport->WorkSize.x - 4 * kPadding));
        for (size_t i = 0; i < errors.size(); ++i) {
            const auto& error = errors[i];
            ImGui::Indent(4.0f * scale);
            ImGui::TextUnformatted(error.content.c_str());
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0xEA / 255.0f, 0x9E / 255.0f, 0x98 / 255.0f, 1.0f), "(%ds)", error.timeDuration);
            ImGui::Unindent(4.0f * scale);
            if (i + 1 < errors.size()) ImGui::Separator();
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(4);
}

void Notification::AddInfo(NotificationDatas notification) {
    notification.severity = NotificationSeverity::Info;
    Diagnostics::Record("notification-info", notification.content);
}

void Notification::AddError(NotificationDatas notification) {
    notification.severity = NotificationSeverity::Error;
    Diagnostics::Record("notification-error", notification.content);
    std::scoped_lock lock(notificationsMutex);
    for (auto& existing : notifications) {
        if (existing.content == notification.content) {
            existing.timeDuration = notification.timeDuration;
            existing.severity = NotificationSeverity::Error;
            return;
        }
    }
    notifications.push_back(std::move(notification));
}

void Notification::Timer() {
    while (!timerStopFlag.load()) {
        try {
            {
                std::scoped_lock lock(notificationsMutex);
                for (auto& notification : notifications) --notification.timeDuration;
                std::erase_if(notifications, [](const NotificationDatas& notification) {
                    return notification.timeDuration <= 0;
                });
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
        catch (const std::exception& exception) {
            Diagnostics::Record("notification-timer-error", exception.what());
        }
    }
}
