#pragma once
#include "../Runtime/FrameStorageTrace.h"
#include "../Runtime/StructuredLogger.h"
#include "../Runtime/OcrMemory.h"
#include "../Feature/Match/OwnedFlannMatcher.h"
#include "MatResidency.h"
#ifdef IMAO_MEMORY_PROFILE
#include "MemoryProfile.h"
#endif
#include <wil/resource.h>
#include <ShlObj.h>
#include <Psapi.h>
#include <nlohmann/json.hpp>
#include <condition_variable>
#include <filesystem>
#include <thread>

namespace MemoryLifecycle {
// A private session is created by the UI. No path, event text or game data comes from the game.
class Recorder {
    using Json = nlohmann::json;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::mutex mutex_;
    std::condition_variable signal_;
    std::array<const char*, 32> queue_{};
    size_t first_ = 0, pending_ = 0, rows_ = 0;
    std::atomic_uint64_t dropped_{0};
    bool stopping_ = false;
    std::jthread worker_;
    inline static Recorder* active_ = nullptr;
    static void Error(const char* stage) noexcept {
        try { StructuredLogger::Record("error", "memory", "memory-trace-incomplete", stage); }
        catch (...) { OutputDebugStringA("IMao memory diagnostics incomplete\n"); }
    }
    // Stage names are string literals. Keep file IO, JSON and heap walks off recognition threads.
    static void Enqueue(const char* stage) noexcept {
        auto& self = *active_;
        try {
            std::lock_guard lock(self.mutex_);
            if (self.pending_ == self.queue_.size()) { ++self.dropped_; return; }
            self.queue_[(self.first_ + self.pending_++) % self.queue_.size()] = stage;
            self.signal_.notify_one();
        } catch (...) { ++self.dropped_; }
    }
    size_t sampledHigh_ = 0;

    static void WriteBreakdown(Json& row) {
        HEAP_SUMMARY heap{};
        heap.cb = sizeof(heap);
        if (HeapSummary(GetProcessHeap(), 0, &heap))
            row["defaultHeap"] = {{"allocated", heap.cbAllocated}, {"committed", heap.cbCommitted}, {"reserved", heap.cbReserved}};
        else {
            const auto error = GetLastError();
            row["defaultHeap"] = {{"error", error}};
        }
        row["ownedDescriptors"] = OwnedFlannMatcher::LiveDescriptorBytes();
        row["ownedIndex"] = OwnedFlannMatcher::LiveIndexBytes();
        row["featureRows"] = FrameStorage::featureRowBytes.load(std::memory_order_relaxed);
        row["mapKeypoints"] = FrameStorage::mapKeypointBytes.load(std::memory_order_relaxed);
        row["runtimeIndex"] = FrameStorage::runtimeIndexBytes.load(std::memory_order_relaxed);
        const auto ocr = OcrMemory::Read();
        auto& detail = row["ocr"] = {{"status", ocr.status}};
        if (ocr.input) {
            detail["ageMs"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                OcrMemory::Clock::now() - ocr.sampled).count();
            detail["input"] = ocr.input;
            detail["workspace"] = ocr.workspace;
            if (std::string_view(ocr.status) == "ready") {
                detail["inUse"] = ocr.inUse;
                detail["maxInUse"] = ocr.maxInUse;
                detail["totalAllocated"] = ocr.totalAllocated;
            }
        }
    }

    void Write(const char* stage, bool final = false, bool highOnly = false) noexcept {
        if (rows_ >= 1799 && !final) { ++dropped_; return; }
        try {
            const auto utc = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            Json row = {{"utcMs", utc}, {"pid", GetCurrentProcessId()}, {"stage", stage}, {"dropped", dropped_.load()}};
            PROCESS_MEMORY_COUNTERS_EX counters{};
            counters.cb = sizeof(counters);
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
                if (highOnly && counters.WorkingSetSize <= sampledHigh_) return;
                sampledHigh_ = (std::max)(sampledHigh_, counters.WorkingSetSize);
                row["working"] = counters.WorkingSetSize;
                row["commit"] = counters.PrivateUsage;
                row["peakWorking"] = counters.PeakWorkingSetSize;
            } else row["processError"] = GetLastError();
            // Compare the same stage across sessions independently of live
            // frame bytes. A graphics object can outlive all of its pixels.
            DWORD handles = 0;
            if (GetProcessHandleCount(GetCurrentProcess(), &handles)) row["handles"] = handles;
            else row["handlesError"] = GetLastError();
            WriteBreakdown(row);
            const auto mapped = MappedDescriptorStorage::Read();
            row["mappedDescriptors"] = mapped.bytes;
            row["descriptorReadViews"] = mapped.readViews;
            row["mappingErrors"] = mapped.failures + mapped.closeErrors;
            row["matcherCache"] = FrameStorage::viewportCacheBytes.load(std::memory_order_relaxed);
            if (auto* allocator = FrameStorage::ActiveAllocator()) {
                std::vector<FrameStorage::MatRange> ranges;
                const auto state = allocator->Read({}, &ranges);
#ifdef IMAO_MEMORY_PROFILE
                MemoryProfile::Capture(row, *allocator, ranges);
#endif
                const auto residency = MeasureResidency(*allocator, ranges);
                if (residency.error) row["residencyError"] = residency.error;
                else {
                    row["matResident"] = residency.resident;
                    row["matChanged"] = residency.changed;
                }
                row["trackingFailures"] = state.trackingFailures;
                row["matLive"] = state.matLiveBytes;
                row["matPeak"] = state.matPeakBytes;
                auto& owners = row["owners"] = Json::object();
                for (size_t i = 0; i < state.activity.size(); ++i) {
                    const auto& a = state.activity[i];
                    if (!a.created) continue;
                    auto& detail = owners[FrameStorage::Name(static_cast<FrameStorage::Origin>(i))] = {
                        {"created", a.created}, {"released", a.released}, {"allocated", a.allocatedBytes},
                        {"atMatPeak", state.peakOwners[i]},
                        {"freed", a.releasedBytes}, {"live", a.allocatedBytes - a.releasedBytes}, {"peak", a.peakBytes}};
                    if (!residency.error) detail["resident"] = residency.owners[i];
#ifdef IMAO_MEMORY_PROFILE
                    if (row.contains("profileMatOwners")) detail["privateResident"] = row["profileMatOwners"][i];
#endif
                }
#ifdef IMAO_MEMORY_PROFILE
                row.erase("profileMatOwners");
#endif
                auto& frames = row["frames"] = Json::array();
                for (const auto& f : state.details) {
                    if (frames.size() == 16) break;
                    frames.push_back({{"id", f.id}, {"producer", FrameStorage::Name(f.origin)}, {"bytes", f.bytes},
                        {"references", f.references}, {"ageMs", f.ageMs}});
                }
                auto& readers = row["readers"] = Json::array();
                for (const auto& r : state.readers) {
                    if (readers.size() == 16) break;
                    readers.push_back({{"id", r.allocationId}, {"reader", FrameStorage::Name(r.role)},
                        {"heldMs", r.heldMs}, {"waiting", r.waiting}});
                }
                row["omittedDetails"] = state.details.size() + state.readers.size() - frames.size() - readers.size();
            } else row["allocatorUnavailable"] = true;
            const auto data = row.dump() + '\n';
            DWORD written = 0;
            if (!WriteFile(file_, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) || written != data.size()) {
                if (!dropped_.fetch_add(1)) Error("write");
            }
            ++rows_;
        } catch (...) { if (!dropped_.fetch_add(1)) Error("snapshot"); }
    }
    void Run() noexcept {
        try {
            using namespace std::chrono;
            const auto start = steady_clock::now();
            auto next = start + seconds(1);
            std::unique_lock lock(mutex_);
            for (;;) {
                signal_.wait_until(lock, next, [&] { return stopping_ || pending_; });
                if (stopping_ && !pending_) return;
                const char* stage = "sample";
                bool highOnly = false;
                // Stage notifications must never postpone the periodic baseline.
                const auto now = steady_clock::now();
                if (now >= next && !stopping_) {
                    // Cheap totals each second. Keep a full snapshot at five-second
                    // intervals and whenever the sampled working set sets a new high.
                    do {
                        const auto tick = duration_cast<seconds>(next - start).count();
                        highOnly = tick > 10 && tick % 5 != 0;
                        next += seconds(1);
                    } while (next <= now);
                } else if (pending_) {
                    stage = queue_[first_];
                    first_ = (first_ + 1) % queue_.size();
                    --pending_;
                }
                lock.unlock();
                Write(stage, false, highOnly);
                lock.lock();
            }
        } catch (...) { ++dropped_; Error("worker"); }
    }
public:
#ifdef IMAO_MEMORY_PROFILE
    void Probe(const char* stage) { if (!worker_.joinable()) Write(stage); }
#endif
    explicit Recorder(bool offline = false) noexcept {
        wchar_t id[33]{};
        const auto length = GetEnvironmentVariableW(L"IMAO_MEMORY_SESSION", id, 33);
        if (!length) return;
        try {
            wchar_t flag[2]{};
            if (GetEnvironmentVariableW(L"IMAO_MEMORY_DIAGNOSTICS", flag, 2) != 1 || flag[0] != L'1') return;
            if (length != 32 || wcsspn(id, L"0123456789abcdef") != 32) { Error("session"); return; }
            PWSTR local = nullptr;
            if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) { Error("profile"); return; }
            const auto freePath = wil::scope_exit([&] { CoTaskMemFree(local); });
            auto path = std::filesystem::path(local) / L"IMao-WinUI" / L"Diagnostics" / L"Memory" / id /
                (L"core-" + std::to_wstring(GetCurrentProcessId()) + L".jsonl");
            file_ = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file_ == INVALID_HANDLE_VALUE) { Error("create"); return; }
#ifdef IMAO_MEMORY_PROFILE
            if (!MemoryProfile::Start(path) && GetEnvironmentVariableW(L"IMAO_MEMORY_PROFILE", nullptr, 0))
                Error("profile-start");
#endif
            active_ = this;
            FrameStorage::stageSink = Enqueue;
            FrameStorage::InstallFromEnvironment();
            Write("core-start");
            if (!offline) worker_ = std::jthread([this] { Run(); });
        } catch (...) { ++dropped_; Error("start"); }
    }
    ~Recorder() {
        if (file_ == INVALID_HANDLE_VALUE) return;
        FrameStorage::stageSink = nullptr;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            signal_.notify_one();
        }
        if (worker_.joinable()) worker_.join();
        Write("core-exit", true);
#ifdef IMAO_MEMORY_PROFILE
        try { MemoryProfile::Finish(); } catch (...) { Error("profile-symbols"); }
#endif
        if (!CloseHandle(file_)) Error("close");
        active_ = nullptr;
    }
};
}
