#pragma once
#include <windows.h>

// Only long-lived worker entries use this. In particular, restore the WinRT
// pool thread's previous description when the localization coroutine returns.
namespace Diagnostics {
class ThreadRole {
    PWSTR previous_ = nullptr;
    bool changed_ = false;
public:
    explicit ThreadRole(PCWSTR name) noexcept {
        if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &previous_)))
            changed_ = SUCCEEDED(SetThreadDescription(GetCurrentThread(), name));
    }
    ~ThreadRole() {
        if (changed_) SetThreadDescription(GetCurrentThread(), previous_ ? previous_ : L"");
        if (previous_) LocalFree(previous_);
    }
    ThreadRole(const ThreadRole&) = delete;
    ThreadRole& operator=(const ThreadRole&) = delete;
};
}
