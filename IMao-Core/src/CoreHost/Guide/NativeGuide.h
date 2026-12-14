#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>

namespace guide {
// Only the tray owner pumps or renders the guide. Game callbacks and the verified
// controller channel just enqueue events; they never wait for a window, disk or HTTP.
class NativeGuide {
    using Json=nlohmann::json;
    struct State;
    std::unique_ptr<State> state;
public:
    NativeGuide(HWND owner, std::function<void(const Json&)> fallback, std::function<Json()> context);
    ~NativeGuide();
    bool Enqueue(const Json& event);
    void Pump();
    void Suspend(bool value);
    void AppendPadContext(Json& context) const;
};
}
