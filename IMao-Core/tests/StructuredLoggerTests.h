#pragma once
#include "Runtime/StructuredLogger.h"
#include <Windows.h>
#include <fstream>
#include <nlohmann/json.hpp>

inline void TestStructuredLogger(void (*check)(bool, const std::string&)) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / (L"imao-logging-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    wchar_t previous[32768]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", previous, 32768);
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    const auto logs = StructuredLogger::LogDirectory();
    StructuredLogger::SetReadOnlyMode(true);
    StructuredLogger::Record("info", "test", "preflight");
    check(!fs::exists(logs), "read-only preflight never creates log files");
    StructuredLogger::SetReadOnlyMode(false);
    fs::create_directories(logs);
    const auto expired = logs / "expired.jsonl";
    const auto createExpired = [&] {
        std::ofstream(expired) << "{}\n";
        fs::last_write_time(expired, fs::file_time_type::clock::now() - std::chrono::hours(24 * 8));
    };
    createExpired();
    StructuredLogger::Initialize();
    check(!fs::exists(expired), "startup still enforces retention");
    createExpired();
    int observed = 0;
    StructuredLogger::SetObserver([&](const StructuredLogEvent&) { ++observed; });
    for (int i = 0; i < 256; ++i) StructuredLogger::Record("info", "test", std::to_string(i));
    check(observed == 256, "an observer sees records immediately");
    StructuredLogger::Record("error", "test", "urgent");
    StructuredLogger::SetObserver({});
    int count = 0;
    for (const auto& entry : fs::directory_iterator(logs)) {
        if (entry.path() == expired) continue;
        std::ifstream input(entry.path());
        std::string line;
        while (std::getline(input, line)) {
            const auto record = nlohmann::json::parse(line);
            check(record.at("message") == (count == 256 ? "urgent" : std::to_string(count)), "preserve log order");
            ++count;
        }
    }
    check(count == 257, "an error flushes all preceding records before returning");
    check(fs::exists(expired), "a burst of log entries does not repeatedly scan or prune the directory");
    SetEnvironmentVariableW(L"LOCALAPPDATA", previous[0] ? previous : nullptr);
    fs::remove_all(root);
}
