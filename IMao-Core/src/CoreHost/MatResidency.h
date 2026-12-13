#pragma once
#include "../Runtime/FrameStorageAccounting.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <Psapi.h>
#include <algorithm>

namespace MemoryLifecycle {
struct MatResidency {
    FrameStorage::OriginBytes owners{};
    size_t resident = 0, changed = 0;
    DWORD error = 0;
};

// Ask Windows for the Valid bit only. Do not fault pages in, read pixels, or
// hold the allocator lock while querying the OS. Count the intersection with
// each buffer, so adjacent allocations on the same page never count it twice.
inline MatResidency MeasureResidency(const FrameStorage::Allocator& allocator,
                                     const std::vector<FrameStorage::MatRange>& ranges) {
    MatResidency result;
    if (ranges.empty()) return result;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    std::vector<PSAPI_WORKING_SET_EX_INFORMATION> batch(4096);
    for (const auto& range : ranges) {
        size_t covered = 0;
        const auto end = range.start + range.bytes;
        for (auto base = range.start - range.start % page; base < end;) {
            const auto count = (std::min)(batch.size(), (end - base + page - 1) / page);
            for (size_t i = 0; i < count; ++i)
                batch[i].VirtualAddress = reinterpret_cast<void*>(base + i * page);
            if (!QueryWorkingSetEx(GetCurrentProcess(), batch.data(), static_cast<DWORD>(count * sizeof(batch[0])))) {
                const auto error = GetLastError();
                result.error = error ? error : ERROR_GEN_FAILURE;
                return result;
            }
            for (size_t i = 0; i < count; ++i, base += page)
                if (batch[i].VirtualAttributes.Valid)
                    covered += (std::min)(base + page, end) - (std::max)(base, range.start);
        }
        if (allocator.StillLive(range)) {
            result.resident += covered;
            result.owners[static_cast<size_t>(range.origin)] += covered;
        } else result.changed += range.bytes;
    }
    return result;
}
}
