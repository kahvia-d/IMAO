#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>

namespace guide {
// 要求来自同一记录本的可靠答复；缺失或失败查询不能被当成导航已结束。
bool CanReportEmptyRoute(const nlohmann::json& target, const nlohmann::json& request);

// 仅允许宿主 UI 线程泵送或渲染攻略窗口；游戏回调与手柄通道仅入队，从不阻塞磁盘或网络。
struct FocusApi {
    decltype(&GetForegroundWindow) current = GetForegroundWindow;
    decltype(&SetForegroundWindow) activate = SetForegroundWindow;
};
class NativeGuide {
    using Json = nlohmann::json;
    struct State;
    std::unique_ptr<State> state;
public:
    NativeGuide(HWND owner, std::function<void(const Json&)> fallback, std::function<Json()> context,
                std::function<Json(const Json&)> targets = {}, FocusApi focus = {});
    ~NativeGuide();
    bool Enqueue(const Json& event);
    void Pump();
    void Suspend(bool value);
    // 桌面模式与轻量后台切换时原地更新回退回调，不销毁已打开的攻略窗口。
    void SetFallback(std::function<void(const Json&)> fallback);
    // 在桌面与轻量后台交接边界主动取消未完成的键鼠长按跳过，防止松键延迟导致误跳过。
    void CancelPendingSkip();
    // 线程安全：可从桌面 IPC 线程、托盘线程或后台服务线程并发读取当前攻略手柄上下文快照。
    void AppendPadContext(Json& context) const;
};
} // namespace guide
