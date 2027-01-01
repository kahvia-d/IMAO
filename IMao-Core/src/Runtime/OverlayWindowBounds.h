#pragma once
#include <Windows.h>
#include "GameCaptureTarget.h"

namespace OverlayWindowBounds {
inline bool GameClient(HWND game, RECT& physical) {
    RECT client{}; POINT origin{};
    if (!GameCaptureTarget::Client(game, client) || !GameCaptureTarget::Origin(game, origin) || client.right <= 0 || client.bottom <= 0) return false;
    physical = {origin.x, origin.y, origin.x + client.right, origin.y + client.bottom}; return true;
}
inline bool ToolPanel(HWND host, const RECT& reported, RECT& physical) {
    if (!GetWindowRect(host, &physical)) return false;
    // A clipped WinUI host keeps the size of the largest page even on Home.
    // Window regions are relative to the HWND. Use the live clip, not a previous
    // page's reported bounds, for markers, canvas gestures and gamepad targeting.
    RECT clip{};
    const int region = GetWindowRgnBox(host, &clip);
    if (region == NULLREGION) return false;
    if (region == SIMPLEREGION || region == COMPLEXREGION) {
        OffsetRect(&clip, physical.left, physical.top);
        return IntersectRect(&physical, &physical, &clip) != FALSE;
    }
    // A normal HWND with no custom region returns ERROR. Preserve the moving
    // window guard for the unshaped lightweight panel.
    if (!IsRectEmpty(&reported)) UnionRect(&physical, &physical, &reported);
    return true;
}

inline bool Synchronize(HWND overlay, const RECT& physical) {
    RECT actual{}, client{};
    if (!GetWindowRect(overlay, &actual)) return false;
    if (!EqualRect(&actual, &physical) && !SetWindowPos(overlay, HWND_TOPMOST, physical.left, physical.top,
        physical.right - physical.left, physical.bottom - physical.top, SWP_NOACTIVATE)) return false;
    // Success is actual geometry, not merely a successful request or a cache.
    return GetWindowRect(overlay, &actual) && EqualRect(&actual, &physical) && GetClientRect(overlay, &client) &&
        client.right == physical.right - physical.left && client.bottom == physical.bottom - physical.top;
}
}
