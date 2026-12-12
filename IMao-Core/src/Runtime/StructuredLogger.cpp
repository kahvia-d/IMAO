#include "StructuredLogger.h"
#include "TextEncoding.h"
#include "../Diagnostics/ReproCapture.h"

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <thread>
#include <atomic>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <vector>

namespace {
std::mutex loggerMutex;
StructuredLogger::Observer observer;
bool initialized = false;
std::atomic_bool readOnlyMode = false;
constexpr std::uintmax_t kMaximumLogBytes = 100ull * 1024ull * 1024ull;
constexpr auto kRetention = std::chrono::hours(24 * 7);

std::string Timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &time);
    std::ostringstream stream;
    stream << std::put_time(&local, "%Y-%m-%dT%H:%M:%S%z");
    return stream.str();
}

std::string DateStamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &time);
    std::ostringstream stream;
    stream << std::put_time(&local, "%Y%m%d");
    return stream.str();
}
}

std::filesystem::path StructuredLogger::ApplicationDataDirectory() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return std::filesystem::path(localAppData) / L"IMao-WinUI";
    }
    return std::filesystem::temp_directory_path() / L"IMao-WinUI";
}

std::filesystem::path StructuredLogger::LogDirectory() {
    return ApplicationDataDirectory() / L"Logs";
}

std::filesystem::path StructuredLogger::CrashDirectory() {
    return ApplicationDataDirectory() / L"CrashReports";
}

std::filesystem::path StructuredLogger::DiagnosticsDirectory() {
    return ApplicationDataDirectory() / L"Diagnostics";
}

namespace {
void ReportLogFailure() noexcept {
    constexpr auto message = "IMao: cannot write or maintain the structured log.\n";
    OutputDebugStringA(message);
    std::fputs(message, stderr);
}

std::uintmax_t PruneLogs() {
    std::error_code error;
    const auto now = std::filesystem::file_time_type::clock::now();
    std::vector<std::filesystem::directory_entry> files;
    std::uintmax_t totalBytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(StructuredLogger::LogDirectory(), error)) {
        if (error || !entry.is_regular_file() || entry.path().extension() != L".jsonl") continue;
        const auto age = now - entry.last_write_time(error);
        if (!error && age > kRetention) {
            std::filesystem::remove(entry.path(), error);
            continue;
        }
        files.push_back(entry);
        totalBytes += entry.file_size(error);
    }
    std::sort(files.begin(), files.end(), [](const auto& left, const auto& right) {
        return left.last_write_time() < right.last_write_time();
    });
    for (const auto& entry : files) {
        if (totalBytes <= kMaximumLogBytes) break;
        const auto bytes = entry.file_size(error);
        std::filesystem::remove(entry.path(), error);
        if (!error && totalBytes >= bytes) totalBytes -= bytes;
    }
    if (error) ReportLogFailure();
    return totalBytes;
}

// One bounded queue per process. Only disk I/O is deferred: IPC and diagnostic
// recording still see the event on its originating thread with the same context.
class LogWriter {
    using Clock = std::chrono::steady_clock;
    struct Entry { std::string day, line; };
    static constexpr size_t batchBytes = 64 * 1024;
    static constexpr size_t queueBytes = 1024 * 1024;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<Entry> pending_;
    size_t bytes_ = 0;
    std::uint64_t submitted_ = 0, written_ = 0;
    bool urgent_ = false, stopping_ = false;
    std::uintmax_t total_ = PruneLogs();
    Clock::time_point nextPrune_ = Clock::now() + std::chrono::minutes(1);
    std::thread worker_{[this] { Run(); }};

    void Write(const std::vector<Entry>& batch) {
        // A batch can straddle midnight. Close before pruning so Windows can
        // remove a log even when the current day alone exceeds the budget.
        std::ofstream file;
        std::string day;
        for (const auto& entry : batch) {
            if (day != entry.day) {
                if (file.is_open()) file.close();
                day = entry.day;
                file.open(StructuredLogger::LogDirectory() / ("events-" + day + ".jsonl"), std::ios::app);
            }
            file << entry.line << '\n';
            if (!file) { ReportLogFailure(); break; }
            total_ += entry.line.size() + 2; // CRLF
        }
        file.close();
        if (!file) ReportLogFailure();
        if (total_ >= kMaximumLogBytes || Clock::now() >= nextPrune_) {
            total_ = PruneLogs();
            nextPrune_ = Clock::now() + std::chrono::minutes(1);
        }
    }

    void Run() {
        std::vector<Entry> batch;
        std::unique_lock lock(mutex_);
        for (;;) {
            changed_.wait(lock, [&] { return stopping_ || !pending_.empty(); });
            if (pending_.empty()) return;
            changed_.wait_for(lock, std::chrono::milliseconds(100),
                [&] { return stopping_ || urgent_ || bytes_ >= batchBytes; });
            batch.swap(pending_);
            bytes_ = 0;
            urgent_ = false;
            const auto through = submitted_;
            lock.unlock();
            changed_.notify_all();
            try { Write(batch); }
            catch (...) { ReportLogFailure(); }
            batch.clear();
            lock.lock();
            written_ = through;
            changed_.notify_all();
        }
    }

public:
    static LogWriter& Instance() {
        static LogWriter writer;
        return writer;
    }
    ~LogWriter() {
        { std::lock_guard lock(mutex_); stopping_ = true; }
        changed_.notify_all();
        worker_.join();
    }
    void Append(std::string line, bool urgent) {
        std::unique_lock lock(mutex_);
        // Apply backpressure rather than dropping diagnostics. A single oversized
        // event is allowed to drain on its own.
        changed_.wait(lock, [&] { return pending_.empty() || bytes_ + line.size() <= queueBytes; });
        const bool wake = pending_.empty();
        pending_.push_back({DateStamp(), std::move(line)});
        bytes_ += pending_.back().line.size();
        const auto ticket = ++submitted_;
        urgent_ |= urgent;
        if (wake || urgent || bytes_ >= batchBytes) changed_.notify_all();
        if (urgent) changed_.wait(lock, [&] { return written_ >= ticket; });
    }
};
}

void StructuredLogger::Initialize() {
    if (readOnlyMode.load()) return;
    std::scoped_lock lock(loggerMutex);
    if (initialized) return;
    std::error_code error;
    std::filesystem::create_directories(LogDirectory(), error);
    std::filesystem::create_directories(CrashDirectory(), error);
    std::filesystem::create_directories(DiagnosticsDirectory(), error);
    LogWriter::Instance();
    initialized = true;
}

void StructuredLogger::Record(std::string severity, std::string category, std::string message,
    std::string details) {
    if (readOnlyMode.load()) return;
    Initialize();
    StructuredLogEvent event{ Timestamp(), std::move(severity), std::move(category), std::move(message), std::move(details) };
    Observer observerCopy;
    nlohmann::json record{
        { "timestamp", event.timestamp }, { "severity", event.severity },
        { "category", event.category }, { "message", event.message }, { "details", event.details }
    };
    if (ReproCapture::Active()) record["diagnosticContext"] = ReproCapture::Context();
    LogWriter::Instance().Append(DumpJsonText(record), event.severity == "error" || event.severity == "fatal");
    {
        std::scoped_lock lock(loggerMutex);
        observerCopy = observer;
    }
    ReproCapture::Log(std::move(record));
    if (observerCopy) observerCopy(event);
}

std::filesystem::path StructuredLogger::WriteCrashReport(std::string source, std::string details) {
    if (readOnlyMode.load()) return {};
    Initialize();
    const auto path = CrashDirectory() / ("corehost-" + DateStamp() + "-" +
        std::to_string(GetTickCount64()) + ".json");
    const nlohmann::json report{
        { "timestamp", Timestamp() }, { "source", std::move(source) },
        { "details", std::move(details) }
    };
    std::scoped_lock lock(loggerMutex);
    std::ofstream output(path, std::ios::trunc);
    if (output) output << DumpJsonText(report, 2) << '\n';
    return path;
}

void StructuredLogger::SetObserver(Observer value) {
    std::scoped_lock lock(loggerMutex);
    observer = std::move(value);
}

void StructuredLogger::SetReadOnlyMode(bool enabled) { readOnlyMode = enabled; }
