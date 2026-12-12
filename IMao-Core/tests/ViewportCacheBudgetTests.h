#pragma once
#include "App/ViewportCacheBudget.h"
#include <map>
template<class Check>
void CheckViewportCacheBudget(Check check) {
    struct Entry {size_t bytes, lastUsed;};
    std::map<int, Entry> cache{{2,{2200,1}}, {3,{2100,3}}, {4,{2000,2}}};
    size_t held = 6300;
    const auto evict = [&](size_t bytes, size_t entries) {
        return ViewportCacheBudget::MakeRoom(cache, held, bytes, 8000, entries);
    };
    check(!ViewportCacheBudget::Reservation(32, 128, 28, 8000) && !evict(12000, 3) && held == 6300,
        "oversized entries are transient and cannot empty the warm cache");
    check(ViewportCacheBudget::Reservation(8, 128, 28, 8000) == 4320,
        "admission reserves descriptor and keypoint bytes before building");
    check(evict(3000, 3) == 1 && !cache.contains(2) && held == 4100, "reservation takes the oldest entry first");
    check(evict(3100, 2) == 1 && !cache.contains(4) && held == 2100, "actual index bytes and entry cap are enforced");
    check(evict(5900, 2) == 0 && held == 2100, "exact fit does not cause churn");
    check(ViewportCacheBudget::MakeRoom(cache,held,8001,0,1) == 1 && held == 0, "single entry mode replaces old storage");
}
