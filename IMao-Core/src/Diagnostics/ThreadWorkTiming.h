#pragma once

#include <windows.h>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace ThreadWorkTiming {
using Clock = std::chrono::steady_clock;

// Use the same absolute counter as PresentMon --qpc_time. Do not align on
// file write times: both the event logger and ETW may deliver in batches.
inline std::int64_t Qpc() {
    LARGE_INTEGER ticks{};
    return QueryPerformanceCounter(&ticks) ? ticks.QuadPart : -1;
}

inline std::string Stamp() {
    return " qpc=" + std::to_string(Qpc());
}

struct Sample {
    Clock::time_point at;
    std::int64_t qpc;
    DWORD thread;
    std::optional<std::uint64_t> cpu100ns;
    std::optional<std::uint64_t> cycles;
};

inline Sample Read() {
    Sample s{Clock::now(), Qpc(), GetCurrentThreadId(), {}, {}};
    FILETIME created{}, exited{}, kernel{}, user{};
    auto ticks = [](FILETIME t) {
        return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
        s.cpu100ns = ticks(kernel) + ticks(user);
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) s.cycles = cycles;
    return s;
}

inline double Ms(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

// Thread times are quantized. The residual includes descheduling, blocking
// and measurement error. It cannot distinguish CPU contention from I/O.
inline std::string Fields(const Sample& start, const Sample& end) {
    const double wall = Ms(end.at - start.at);
    std::string fields = " thread=" + std::to_string(start.thread) +
        " startQpc=" + std::to_string(start.qpc) + " endQpc=" + std::to_string(end.qpc) +
        " wallMs=" + std::to_string(wall);
    if (start.thread == end.thread && start.cpu100ns && end.cpu100ns && *end.cpu100ns >= *start.cpu100ns) {
        const double cpu = static_cast<double>(*end.cpu100ns - *start.cpu100ns) / 10000.0;
        fields += " threadCpuMs=" + std::to_string(cpu) +
            " nonCpuEstimateMs=" + std::to_string(wall > cpu ? wall - cpu : 0.0);
    } else {
        fields += " threadCpuMs=unavailable nonCpuEstimateMs=unavailable";
    }
    if (start.thread == end.thread && start.cycles && end.cycles && *end.cycles >= *start.cycles)
        fields += " threadCycles=" + std::to_string(*end.cycles - *start.cycles);
    else
        fields += " threadCycles=unavailable";
    return fields;
}
}
