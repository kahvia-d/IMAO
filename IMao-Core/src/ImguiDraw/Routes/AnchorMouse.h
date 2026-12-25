#pragma once
#include "../../Runtime/SpatialAnchor.h"
#include "../../Runtime/StructuredLogger.h"
#include <Windows.h>

namespace DirectionHud {
// Owned by the overlay message pump, registered only for modes that use anchors. No
// desktop coordinates, packet history or persisted camera state.
class AnchorMouse {
public:
    AnchorMouse(HWND overlay, HWND game) : sink(overlay), client(game) {}
    AnchorMouse(const AnchorMouse&)=delete;
    AnchorMouse& operator=(const AnchorMouse&)=delete;
    ~AnchorMouse() { Disable(); }

    std::optional<CameraInput> Update(bool allowed, int scene, bool hasTarget) {
        const auto now=PitchEstimate::Clock::now();
        if (!allowed || activeScene!=scene) Disable();
        if (!allowed) return {};
        if (hasTarget) lastTarget=now;
        // A one-frame location dropout should not require another middle click.
        if (!hasTarget && (!registered || now-lastTarget>std::chrono::milliseconds(600))) {
            Disable();
            return {};
        }
        if (!registered) {
            if (failed) return {};
            RAWINPUTDEVICE mouse{1,2,RIDEV_INPUTSINK,sink};
            if (!RegisterRawInputDevices(&mouse,1,sizeof(mouse))) {
                Error("register",GetLastError());
                failed=true;
                return {};
            }
            registered=true;
            activeScene=scene;
        }
        if (estimate.Settling(now)) return {};
        auto manual=recentReset ? estimate.Read(now) : std::nullopt;
        recentReset=false;
        return CameraInput{motion,estimate.Travel(),manual};
    }
    void Receive(const MSG& message) {
        if (!registered || message.hwnd!=sink || message.message!=WM_INPUT) return;
        if (GetForegroundWindow()!=client) { estimate.Forget(); return; }
        RAWINPUT input{};
        UINT bytes=sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(message.lParam),RID_INPUT,&input,&bytes,
                            sizeof(RAWINPUTHEADER))==UINT(-1)) {
            const auto error=GetLastError();
            estimate.Forget();
            if (!reportedReadError) Error("read",error);
            reportedReadError=true;
            return;
        }
        if (input.header.dwType!=RIM_TYPEMOUSE) return;
        const auto& m=input.data.mouse;
        const auto now=PitchEstimate::Clock::now();
        if (m.usFlags&MOUSE_MOVE_ABSOLUTE) { estimate.Forget(); return; }
        if (m.usButtonFlags&RI_MOUSE_WHEEL) estimate.Wheel(static_cast<SHORT>(m.usButtonData));
        if (m.usButtonFlags&RI_MOUSE_MIDDLE_BUTTON_DOWN) {
            estimate.Recenter(now);
            recentReset=true;
            motion=0;
        } else if (m.lLastY) {
            estimate.Move(now,m.lLastY);
            motion-=double(m.lLastY)*PitchEstimate::degreesPerCount;
        }
    }
private:
    static void Error(const char* action, DWORD code) {
        StructuredLogger::Record("warning","anchor-preview",action,"win32="+std::to_string(code));
    }
    void Disable() {
        estimate.Forget();
        recentReset=false;
        motion=0;
        activeScene=0;
        if (!registered) return;
        RAWINPUTDEVICE mouse{1,2,RIDEV_REMOVE,nullptr};
        if (!RegisterRawInputDevices(&mouse,1,sizeof(mouse))) Error("unregister",GetLastError());
        registered=false;
    }
    HWND sink,client;
    PitchEstimate estimate;
    double motion=0;
    bool recentReset=false;
    PitchEstimate::Clock::time_point lastTarget{};
    bool registered=false, failed=false, reportedReadError=false;
    int activeScene=0;
};
}
