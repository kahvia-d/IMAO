#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>

namespace guide {
// Require a verified reply from the same notebook. Missing route data or
// a failed lookup is not evidence that navigation has stopped.
bool CanReportEmptyRoute(const nlohmann::json& target, const nlohmann::json& request);

// Only the tray owner pumps or renders the guide. Game callbacks and the verified
// controller channel just enqueue events; they never wait for a window, disk or HTTP.
struct FocusApi {
    decltype(&GetForegroundWindow) current=GetForegroundWindow;
    decltype(&SetForegroundWindow) activate=SetForegroundWindow;
};
class NativeGuide {
    using Json=nlohmann::json;
    struct State;
    std::unique_ptr<State> state;
public:
    NativeGuide(HWND owner, std::function<void(const Json&)> fallback, std::function<Json()> context,
                std::function<Json(const Json&)> targets={}, FocusApi focus={});
    ~NativeGuide();
    bool Enqueue(const Json& event);
    void Pump();
    void Suspend(bool value);
    void AppendPadContext(Json& context) const;
};
}
