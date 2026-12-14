// Built into the opt-in profiling CoreHost only. No injection, remote reads or
// registry changes. Metadata storage must not allocate through operator new.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "MemoryProfile.h"
#include <nlohmann/json.hpp>
#include <Windows.h>
#include <Psapi.h>
#include <DbgHelp.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#pragma comment(lib, "dxgi.lib")
#include <new.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <map>
#include <vector>
#include <new>
#include <string_view>
#include <wil/resource.h>

namespace MemoryProfile {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Addr = uintptr_t;
using Stack = std::array<DWORD, 20>;
constexpr size_t minBytes = 1024;
constexpr unsigned maxSlots = 65536;
struct Block {
    Addr start;
    size_t size;
    uint64_t sequence, since;
    Stack trace;
    unsigned next;
};
struct HeapRange { Addr start; uint64_t bytes : 63; uint64_t busy : 1; };
struct Tables {
    unsigned buckets[maxSlots];
    Block blocks[maxSlots];
    HeapRange heap[1572864];
    ULONG_PTR pages[524289];
};
Tables* tables = nullptr; // OS releases this allocation after the last CRT destructor.
std::atomic_bool running{false};
thread_local bool paused = false;
struct Pause {
    bool prior = paused;
    Pause() { paused = true; }
    ~Pause() { paused = prior; }
};
SRWLOCK gate = SRWLOCK_INIT;
std::atomic_bool occupied[maxSlots]{};
unsigned used = 0, freeHead = 0;
uint64_t created = 0, released = 0, missed = 0, allocated = 0, freed = 0;
Addr image = 0;
size_t imageSize = 0;
unsigned Bucket(Addr p) noexcept { return static_cast<unsigned>(((p >> 4) * 11400714819323198485ull) >> 48); }

// Random sampling of tiny new calls is kept separate from the exact census.
// The sample is not scaled up or added to any resident category.
bool SampleSmall() noexcept {
    thread_local uint32_t state = GetCurrentThreadId() * 2654435761u + 1;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return (state & 127) == 0;
}
__declspec(noinline) void Add(void* p, size_t bytes) noexcept {
    Pause pause;
    Block block{};
    block.start = reinterpret_cast<Addr>(p);
    block.size = bytes;
    block.since = GetTickCount64();
    void* frames[40]{};
    const auto count = CaptureStackBackTrace(1, static_cast<DWORD>(std::size(frames)), frames, nullptr);
    size_t n = 0;
    for (USHORT i = 0; i < count && n < block.trace.size(); ++i) {
        const Addr code = reinterpret_cast<Addr>(frames[i]) - 1;
        if (code >= image && code - image < imageSize)
            block.trace[n++] = static_cast<DWORD>(code - image);
    }
    AcquireSRWLockExclusive(&gate);
    unsigned slot = freeHead;
    if (slot) freeHead = tables->blocks[slot].next;
    else if (used + 1 < maxSlots) slot = ++used;
    if (slot) {
        auto& head = tables->buckets[Bucket(block.start)];
        block.sequence = ++created;
        allocated += bytes;
        block.next = head;
        tables->blocks[slot] = block;
        head = slot;
        occupied[Bucket(block.start)].store(true, std::memory_order_release);
    } else ++missed;
    ReleaseSRWLockExclusive(&gate);
}

void Drop(void* p) noexcept {
    const auto key = reinterpret_cast<Addr>(p);
    if (!occupied[Bucket(key)].load(std::memory_order_acquire)) return;
    AcquireSRWLockExclusive(&gate);
    auto* link = &tables->buckets[Bucket(key)];
    while (*link) {
        const auto slot = *link;
        auto& b = tables->blocks[slot];
        if (b.start == key) {
            *link = b.next;
            b.start = 0;
            b.next = freeHead;
            freeHead = slot;
            if (!tables->buckets[Bucket(key)]) occupied[Bucket(key)].store(false, std::memory_order_release);
            freed += b.size;
            ++released;
            break;
        }
        link = &b.next;
    }
    ReleaseSRWLockExclusive(&gate);
}

struct Work {
    std::vector<Block> blocks;
    uint64_t added = 0, removed = 0, lost = 0, total = 0, returned = 0;
    void Take() {
        blocks.clear();
        blocks.reserve(maxSlots);
        AcquireSRWLockShared(&gate);
        for (unsigned i = 1; i <= used; ++i)
            if (tables->blocks[i].start) blocks.push_back(tables->blocks[i]);
        added = created; removed = released; lost = missed; total = allocated; returned = freed;
        ReleaseSRWLockShared(&gate);
    }
    void Check() {
        AcquireSRWLockShared(&gate);
        for (auto& b : blocks) {
            unsigned slot = tables->buckets[Bucket(b.start)];
            while (slot && tables->blocks[slot].sequence != b.sequence) slot = tables->blocks[slot].next;
            if (!slot) b.start = 0;
        }
        ReleaseSRWLockShared(&gate);
    }
};

// Walk only the CRT's process heap. A foreign heap can be destroyed as soon as
// GetProcessHeaps returns. No allocations, log writes or other locks under HeapLock.
struct Walk {
    unsigned count = 0;
    DWORD error = 0;
    uint64_t busy = 0, freeBytes = 0, largestFree = 0, belowThreshold = 0;
    long long us = 0;
    void Run() noexcept {
        const auto start = Clock::now();
        const auto heap = GetProcessHeap();
        PROCESS_HEAP_ENTRY entry{};
        if (!HeapLock(heap)) { error = GetLastError(); return; }
        for (;;) {
            if (!HeapWalk(heap, &entry)) {
                const auto last = GetLastError();
                if (last != ERROR_NO_MORE_ITEMS) error = last ? last : ERROR_GEN_FAILURE;
                break;
            }
            if (entry.wFlags & (PROCESS_HEAP_REGION | PROCESS_HEAP_UNCOMMITTED_RANGE)) continue;
            const size_t bytes = entry.cbData;
            if (!bytes) continue;
            const bool live = (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0;
            if (live) {
                busy += bytes;
                if (bytes < minBytes) belowThreshold += bytes;
            } else {
                freeBytes += bytes;
                largestFree = (std::max)(largestFree, static_cast<uint64_t>(bytes));
            }
            tables->heap[count++] = {reinterpret_cast<Addr>(entry.lpData), bytes, live};
            if (count == std::size(tables->heap)) { error = ERROR_MORE_DATA; break; }
            if (!(count % 1024) && Clock::now() - start > std::chrono::milliseconds(45)) { error = WAIT_TIMEOUT; break; }
        }
        if (!HeapUnlock(heap)) error = GetLastError();
        us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        if (error) count = 0; // Never report a partial heap as a complete one.
    }
};

struct Site { uint64_t bytes = 0, resident = 0, oldestMs = 0, count = 0; Stack stack{}; };
std::map<Stack, unsigned> siteIds; // used only by the recorder thread after startup
std::filesystem::path output;
struct Span { Addr start, end; Site* site; size_t matOrigin = 0; };
// Track commitment separately from first touch. Keys never leave the process.
// An ID represents matching VirtualQuery ranges in consecutive samples, not
// proof that an allocator did not reuse the same address between samples.
struct LargeRegion {
    std::array<Addr, 3> key;
    DWORD protection;
    uint64_t resident, mat, cpp, heap, unknown;
    uint64_t allocationBytes = 0, allocationCommit = 0, allocationParts = 0;
    bool otherHeapRoot = false;
};
struct Partition {
    uint64_t mat = 0, cpp = 0, heapBusy = 0, heapFree = 0, probe = 0, executable = 0;
    uint64_t unknownSmall = 0, unknownLarge = 0, privateResident = 0;
    uint64_t privateCommitted = 0, regions = 0, largestRegion = 0, privateReserved = 0, otherHeapRoots = 0;
    FrameStorage::OriginBytes matOwners{};
    DWORD heapCount = 0, heapHandles = 0;
    size_t errors = 0, overlaps = 0;
    std::array<LargeRegion, 128> largeRanges{};
    size_t largeCount = 0, omittedLarge = 0;
    Json LargeRegions() const {
        // As with siteIds, only the sampling thread calls this method.
        static std::map<std::array<Addr, 3>, uint64_t> previous;
        static uint64_t nextId = 0;
        decltype(previous) current;
        auto records = Json::array();
        for (size_t i = 0; i < largeCount; ++i) {
            const auto& r = largeRanges[i];
            const auto last = previous.find(r.key);
            const auto id = last == previous.end() ? ++nextId : last->second;
            current.emplace(r.key, id);
            // A size and offset describe the reservation without logging an address.
            records.push_back({{"id", id}, {"committed", r.key[2]}, {"protect", r.protection},
                {"allocationBytes", r.allocationBytes}, {"allocationCommit", r.allocationCommit},
                {"allocationParts", r.allocationParts}, {"allocationOffset", r.key[1] - r.key[0]},
                {"otherHeapRoot", r.otherHeapRoot},
                {"resident", r.resident}, {"unknown", r.unknown}, {"mat", r.mat}, {"cpp", r.cpp}, {"heap", r.heap}});
        }
        previous.swap(current);
        return records;
    }
    std::vector<Span> known;
    size_t pos = 0;
    unsigned heapPos = 0;
    void Page(Addr at, const Walk& walk, bool code, bool large, bool heapRoot) {
        privateResident += 4096;
        const auto end = at + 4096;
        if (at >= reinterpret_cast<Addr>(tables) && at < reinterpret_cast<Addr>(tables) + sizeof(Tables)) {
            probe += 4096;
            return;
        }
        // Only one category can claim a byte. Known buffers outrank a containing
        // heap block. Alignment, bookkeeping and gaps stay unattributed.
        while (at < end) {
            while (pos < known.size() && known[pos].end <= at) ++pos;
            auto next = end;
            if (pos < known.size()) {
                const auto& range = known[pos];
                if (range.start <= at) {
                    next = (std::min)(next, range.end);
                    if (range.site) { cpp += next - at; range.site->resident += next - at; }
                    else { mat += next - at; matOwners[range.matOrigin] += next - at; }
                    at = next;
                    continue;
                }
                next = (std::min)(next, range.start);
            }
            while (heapPos < walk.count && tables->heap[heapPos].start + tables->heap[heapPos].bytes <= at) ++heapPos;
            if (heapPos < walk.count) {
                auto& h = tables->heap[heapPos];
                if (h.start <= at) {
                    next = (std::min)(next, h.start + h.bytes);
                    (h.busy ? heapBusy : heapFree) += next - at;
                    at = next;
                    continue;
                }
                next = (std::min)(next, h.start);
            }
            (heapRoot ? otherHeapRoots : code ? executable : large ? unknownLarge : unknownSmall) += next - at;
            at = next;
        }
    }
    // A single resident-page list anchors all counters in this partition.
    void Classify(const Walk& walk) {
        std::sort(known.begin(), known.end(), [](const Span& a, const Span& b) { return a.start < b.start; });
        for (size_t j = 1; j < known.size(); ++j) if (known[j].start < known[j-1].end) ++overlaps;
        std::sort(tables->heap, tables->heap + walk.count, [](auto& a, auto& b) { return a.start < b.start; });
        auto* pages = tables->pages + 1;
        const size_t count = tables->pages[0];
        for (size_t i = 0; i < count; ++i) pages[i] &= ~Addr(4095);
        std::sort(pages, pages + count);
        // Heap handles belonging to other libraries can expire immediately.
        // Never dereference them or pass them to HeapWalk. Only identify the
        // reservations containing the handle values, without guessing about
        // disjoint segments that might also belong to those heaps.
        HANDLE handles[1024]{};
        std::vector<void*> roots;
        heapCount = GetProcessHeaps(static_cast<DWORD>(std::size(handles)), handles);
        if (heapCount && heapCount <= std::size(handles)) {
            for (DWORD j = 0; j < heapCount; ++j) {
                if (handles[j] == GetProcessHeap()) continue;
                MEMORY_BASIC_INFORMATION r{};
                if (VirtualQuery(handles[j], &r, sizeof(r)) && r.Type == MEM_PRIVATE && r.State == MEM_COMMIT) {
                    roots.push_back(r.AllocationBase);
                    ++heapHandles;
                }
            }
        }
        // VirtualQuery splits one reservation at changes in page protection
        // or commitment. Attribute neighboring ranges in this same walk so a
        // large committed run is not mistaken for a standalone allocation.
        void* allocation = nullptr;
        size_t firstLarge = 0;
        uint64_t allocationBytes = 0, allocationCommit = 0, allocationParts = 0;
        const auto finishAllocation = [&] {
            for (size_t j = firstLarge; j < largeCount; ++j) {
                auto& part = largeRanges[j];
                part.allocationBytes = allocationBytes;
                part.allocationCommit = allocationCommit;
                part.allocationParts = allocationParts;
            }
            firstLarge = largeCount;
            allocationBytes = allocationCommit = allocationParts = 0;
        };
        Addr base = 0;
        size_t i = 0;
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        if (si.dwPageSize != 4096) { ++errors; return; }
        while (base < reinterpret_cast<Addr>(si.lpMaximumApplicationAddress)) {
            MEMORY_BASIC_INFORMATION r{};
            if (!VirtualQuery(reinterpret_cast<void*>(base), &r, sizeof(r)) || !r.RegionSize) { ++errors; break; }
            const auto end = base + r.RegionSize;
            if (r.AllocationBase != allocation) {
                finishAllocation();
                allocation = r.AllocationBase;
            }
            if (allocation) {
                ++allocationParts;
                allocationBytes += r.RegionSize;
                if (r.State == MEM_COMMIT) allocationCommit += r.RegionSize;
            }
            const bool own = r.State == MEM_COMMIT && r.Type == MEM_PRIVATE;
            bool heapRoot = false;
            if (r.State == MEM_RESERVE && r.Type == MEM_PRIVATE) privateReserved += r.RegionSize;
            if (own) {
                heapRoot = std::find(roots.begin(), roots.end(), r.AllocationBase) != roots.end();
                privateCommitted += r.RegionSize;
                ++regions;
                largestRegion = (std::max)(largestRegion, static_cast<uint64_t>(r.RegionSize));
            }
            const auto wasResident = privateResident, wasMat = mat, wasCpp = cpp;
            const auto wasHeap = heapBusy + heapFree, wasUnknown = unknownLarge;
            while (i < count && pages[i] < end) {
                if (own) Page(pages[i], walk, (r.Protect & 0xf0) != 0, r.RegionSize >= 1024 * 1024, heapRoot);
                ++i;
            }
            if (own && r.RegionSize >= 8 * 1024 * 1024) {
                if (largeCount < largeRanges.size()) {
                    largeRanges[largeCount++] = {{reinterpret_cast<Addr>(r.AllocationBase), base, r.RegionSize},
                        r.Protect, privateResident - wasResident, mat - wasMat, cpp - wasCpp,
                        heapBusy + heapFree - wasHeap, unknownLarge - wasUnknown, 0, 0, 0, heapRoot};
                } else ++omittedLarge;
            }
            base = end;
        }
        finishAllocation();
    }
};
// Per-process video memory on each adapter's first node. Local and non-local
// usage are driver metrics; neither is additive with the CPU working set.
Json GpuUsage() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    auto hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return {{"error", hr}};
    UINT64 local = 0, nonLocal = 0;
    UINT adapters = 0;
    HRESULT lastError = S_OK;
    for (UINT i = 0; i < 32; ++i) {
        ComPtr<IDXGIAdapter1> item;
        hr = factory->EnumAdapters1(i, &item);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) { lastError = hr; break; }
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(item->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        ComPtr<IDXGIAdapter3> adapter;
        DXGI_QUERY_VIDEO_MEMORY_INFO a{}, b{};
        if (FAILED(hr = item.As(&adapter)) ||
            FAILED(hr = adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &a)) ||
            FAILED(hr = adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &b))) {
            lastError = hr;
            continue;
        }
        local += a.CurrentUsage;
        nonLocal += b.CurrentUsage;
        ++adapters;
    }
    if (!adapters) return {{"error", FAILED(lastError) ? lastError : DXGI_ERROR_NOT_FOUND}};
    return {{"local", local}, {"nonLocal", nonLocal}, {"adapters", adapters}, {"error", lastError}};
}
} // anonymous namespace

bool Start(const std::filesystem::path& file) {
    wchar_t setting[2]{};
    if (GetEnvironmentVariableW(L"IMAO_MEMORY_PROFILE", setting, 2) != 1 || setting[0] != L'1') return false;
    output = file.parent_path() / (L"sources-" + std::to_wstring(GetCurrentProcessId()) + L".json");
    MODULEINFO module{};
    if (!GetModuleInformation(GetCurrentProcess(), GetModuleHandleW(nullptr), &module, sizeof(module))) return false;
    image = reinterpret_cast<Addr>(module.lpBaseOfDll);
    imageSize = module.SizeOfImage;
    tables = static_cast<Tables*>(VirtualAlloc(nullptr, sizeof(Tables), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!tables) return false;
    running.store(true);
    return true;
}

void Capture(nlohmann::json& row, const FrameStorage::Allocator& allocator,
             const std::vector<FrameStorage::MatRange>& mats) {
    if (!running.load()) return;
    Pause pause;
    const auto begin = Clock::now();
    row["gpu"] = GpuUsage();
    static Work work;
    work.Take();
    Walk walk;
    walk.Run();
    Partition p;
    if (!QueryWorkingSet(GetCurrentProcess(), tables->pages, static_cast<DWORD>(sizeof(tables->pages)))) {
        const auto error = GetLastError();
        row["profileError"] = error;
        return;
    }
    work.Check();
    uint64_t changed = 0;
    for (auto& mat : mats) {
        if (allocator.StillLive(mat)) p.known.push_back({mat.start, mat.start + mat.bytes, nullptr, static_cast<size_t>(mat.origin)});
        else changed += mat.bytes;
    }
    const uint64_t now = GetTickCount64();
    std::map<Stack, Site> sites, smallSample;
    uint64_t sampledBytes = 0, sampledCount = 0;
    for (auto& b : work.blocks) {
        if (!b.start) { changed += b.size; continue; }
        auto& site = (b.size < minBytes ? smallSample : sites)[b.trace];
        site.stack = b.trace;
        site.bytes += b.size;
        site.oldestMs = (std::max)(site.oldestMs, now - b.since);
        ++site.count;
        if (b.size < minBytes) {
            sampledBytes += b.size;
            ++sampledCount;
        } else p.known.push_back({b.start, b.start + b.size, &site});
    }
    p.Classify(walk);
    row["profileMatOwners"] = p.matOwners;
    std::vector<Site*> ordered;
    for (auto& [key, site] : sites) ordered.push_back(&site);
    std::sort(ordered.begin(), ordered.end(), [](auto* a, auto* b) { return a->resident > b->resident; });
    Json top = Json::array();
    uint64_t other = p.cpp;
    for (auto* site : ordered) {
        if (top.size() >= 32 || siteIds.size() >= 8192) break;
        const auto id = siteIds.try_emplace(site->stack, static_cast<unsigned>(siteIds.size()+1)).first->second;
        top.push_back({{"id", id}, {"bytes", site->bytes}, {"resident", site->resident},
            {"count", site->count}, {"oldestMs", site->oldestMs}});
        other -= site->resident;
    }
    ordered.clear();
    for (auto& [key, site] : smallSample) ordered.push_back(&site);
    std::sort(ordered.begin(), ordered.end(), [](auto* a, auto* b) { return a->bytes > b->bytes; });
    Json samples = Json::array();
    for (auto* site : ordered) {
        if (samples.size() >= 20 || siteIds.size() >= 8192) break;
        const auto id = siteIds.try_emplace(site->stack, static_cast<unsigned>(siteIds.size()+1)).first->second;
        samples.push_back({{"id", id}, {"bytes", site->bytes}, {"count", site->count}, {"oldestMs", site->oldestMs}});
    }
    row["profile"] = {
        {"smallSample", std::move(samples)}, {"sampledBytes", sampledBytes}, {"sampledCount", sampledCount}, {"sampleEvery", 128},
        {"minNewBytes", minBytes}, {"created", work.added}, {"released", work.removed}, {"missed", work.lost},
        {"allocated", work.total}, {"freed", work.returned}, {"changedBytes", changed}, {"overlaps", p.overlaps},
        {"heapCount", p.heapCount}, {"otherHeapHandlesLocated", p.heapHandles}, {"privateReserved", p.privateReserved}, {"heapWalkError", walk.error}, {"heapWalkUs", walk.us}, {"heapBlocks", walk.count},
        {"privateCommit", p.privateCommitted}, {"privateRegions", p.regions}, {"largestRegion", p.largestRegion},
        {"largeRegions", p.LargeRegions()}, {"omittedLargeRegions", p.omittedLarge},
        {"privateResident", p.privateResident}, {"queryErrors", p.errors}, {"sites", std::move(top)}, {"otherSites", other},
        {"private", {{"mat", p.mat}, {"cpp", p.cpp}, {"heapBusy", p.heapBusy}, {"heapFree", p.heapFree},
            {"otherHeapRoots", p.otherHeapRoots}, {"profiler", p.probe}, {"executable", p.executable}, {"unclassifiedLarge", p.unknownLarge},
            {"unclassifiedSmall", p.unknownSmall}}},
        {"elapsedUs", std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count()}};
    if (!walk.error) row["profile"]["defaultWalk"] = {{"busy", walk.busy}, {"below1K", walk.belowThreshold},
        {"free", walk.freeBytes}, {"largestFree", walk.largestFree}};
}

// No PDB loading or symbol lookup in the measured interval. Emit only leaf file
// names, line numbers and function names. No virtual addresses or stack contents.
void Finish() {
    if (!running.exchange(false)) return;
    auto h = GetCurrentProcess();
    Json result = {{"error", 0}, {"resolved", 0}, {"sites", Json::object()}};
    wchar_t root[32768]{}, exe[32768]{};
    const auto size = GetEnvironmentVariableW(L"IMAO_PROFILE_SYMBOLS", root, static_cast<DWORD>(std::size(root)));
    const auto prior = SymGetOptions();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS |
        SYMOPT_NO_PROMPTS | SYMOPT_IGNORE_NT_SYMPATH);
    bool initialized = false;
    auto restore = wil::scope_exit([&]{ if (initialized) SymCleanup(h); SymSetOptions(prior); });
    if (!size || size >= std::size(root) || !GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe))) ||
        !(initialized = SymInitializeW(h, root, FALSE) != FALSE) ||
        !SymLoadModuleExW(h, nullptr, exe, nullptr, image, static_cast<DWORD>(imageSize), nullptr, 0)) {
        const auto error = GetLastError();
        result["error"] = error ? error : ERROR_FILE_NOT_FOUND;
    } else {
        std::map<DWORD, std::string> cache;
        unsigned resolved = 0;
        for (const auto& [stack,id] : siteIds) {
            std::string chain;
            unsigned taken = 0;
            std::string appFrame;
            for (auto rva : stack) {
                if (!rva) break;
                auto [item, inserted] = cache.try_emplace(rva);
                if (inserted) {
                    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
                    auto* info = reinterpret_cast<SYMBOL_INFO*>(buffer);
                    info->SizeOfStruct = sizeof(SYMBOL_INFO);
                    info->MaxNameLen = MAX_SYM_NAME;
                    IMAGEHLP_LINE64 line{sizeof(IMAGEHLP_LINE64)};
                    DWORD displacement = 0;
                    if (SymFromAddr(h, image + rva, nullptr, info) &&
                        SymGetLineFromAddr64(h, image + rva, &displacement, &line) && line.FileName) {
                        std::string_view file(line.FileName);
                        file.remove_prefix(file.find_last_of("\\/") + 1);
                        if (file.ends_with(".cpp") || file.ends_with(".h") || file.ends_with(".hpp")) {
                            std::string name(info->Name);
                            if (name.starts_with("nlohmann::")) name = "JSON";
                            if (name.size() > 110) name.resize(110);
                            if (!name.starts_with("operator new") && !name.starts_with("MemoryProfile::"))
                                item->second = name + " [" + std::string(file) + ":" + std::to_string(line.LineNumber) + "]";
                        }
                    }
                }
                if (!item->second.empty() && item->second.find(".cpp:") != std::string::npos &&
                    item->second.find("[thread.cpp:") == std::string::npos && appFrame.empty())
                    appFrame = item->second;
                if (!item->second.empty() && taken < 5) {
                    if (taken++) chain += " <- ";
                    chain += item->second;
                }
            }
            if (!appFrame.empty() && chain.find(appFrame) == std::string::npos) chain += " <- " + appFrame;
            if (!chain.empty()) ++resolved;
            result["sites"][std::to_string(id)] = chain.empty() ? "unresolved" : chain;
        }
        result["resolved"] = resolved;
        if (!resolved && !siteIds.empty()) result["error"] = ERROR_NOT_FOUND;
    }
    std::ofstream stream(output, std::ios::binary);
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream << result.dump(-1, ' ', false, Json::error_handler_t::replace);
    stream.close();
}
} // namespace MemoryProfile

// MSVC static CRT replaceable allocation functions. Keep malloc/free and new-handler
// behavior, including for calls made before the profile begins or after shutdown.
__declspec(noinline) void* operator new(std::size_t bytes) {
    for (;;) {
        if (void* p = std::malloc(bytes ? bytes : 1)) {
            if (MemoryProfile::running.load(std::memory_order_acquire) && !MemoryProfile::paused &&
                (bytes >= MemoryProfile::minBytes || MemoryProfile::SampleSmall())) MemoryProfile::Add(p, bytes);
            return p;
        }
        if (!_callnewh(bytes)) throw std::bad_alloc();
    }
}
void operator delete(void* p) noexcept {
    if (p && MemoryProfile::running.load(std::memory_order_relaxed)) MemoryProfile::Drop(p);
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
