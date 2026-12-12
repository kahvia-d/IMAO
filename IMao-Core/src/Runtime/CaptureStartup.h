#pragma once
#include <Windows.h>
#include <winrt/base.h>
#include <exception>
#include <string>

namespace CaptureStartup {
// Preview and overlay have independent lifetimes. A failed WGC startup may
// retry once for the same target, without changing the saved preference.
template<class Attempt, class Report, class CanRetry>
bool Run(bool preferGraphics, Attempt attempt, Report report, CanRetry canRetry) {
    const auto start = [&](bool graphics) {
        try {
            if (attempt(graphics)) return true;
            report(graphics, "no usable first frame");
        } catch (const winrt::hresult_error& error) {
            // C++/WinRT failures are not std::exceptions. Keep these inside
            // the capture boundary, including when called by std::async.
            report(graphics, "hr=" + std::to_string(error.code().value));
        } catch (const std::exception& error) {
            report(graphics, error.what());
        } catch (...) {
            report(graphics, "unknown capture exception");
        }
        return false;
    };
    if (!preferGraphics) return start(false);
    return start(true) || (canRetry() && start(false));
}
}
