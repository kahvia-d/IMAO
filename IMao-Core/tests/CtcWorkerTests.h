#pragma once
#include "Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.h"
#include "Coordinate/HudLayout.h"
#include "Runtime/FrameStorageAccounting.h"
#include "Runtime/OcrMemory.h"
#include <filesystem>
#include <iostream>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

// Compare the production worker with the synchronous path for the same
// pixels, including a shutdown with an outstanding request and a cold restart.
inline int CheckCtcWorker(const std::filesystem::path& root, const std::filesystem::path& image) {
    using Runtime = IdentifyWorldCoordinates;
    using Clock = LocalizationSignal::Clock;
    const auto require = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    struct RestoreSink {
        FrameStorage::StageSink previous = FrameStorage::stageSink;
        ~RestoreSink() { FrameStorage::stageSink = previous; }
    } restore;
    try {
        const auto source = cv::imread((root / image).string(), cv::IMREAD_COLOR);
        require(!source.empty(), "missing CTC worker source");
        const auto directory = (root / "Assets" / "models" / "coordinate-ctc").string();
        auto wake = std::make_shared<LocalizationSignal>();
        for (std::uint64_t session = 1; session <= 5; ++session) {
            require(!Runtime::HasLatestResult() && !Runtime::isLoaded && !Runtime::Submit({}),
                "an idle recognizer retained a result, model or pending queue");
            FrameStorage::stageSink = nullptr;
            if (session > 1) FrameStorage::stageSink = [](const char*) noexcept {};
            Runtime::BeginPreload(directory);
            std::string error;
            if (!Runtime::AwaitReady(error)) throw std::runtime_error("CTC worker preload: " + error);
            const auto ready = OcrMemory::Read();
            require(ready.input == (session > 1 ? 3 * 32 * 320 * sizeof(float) : 0),
                "diagnostics must track only enabled CTC sessions");
            cv::Mat pixels;
            cv::cvtColor(source, pixels, cv::COLOR_BGR2BGRA);
            CapturePixels frame(pixels);
            if (session % 2 == 0) {
                const auto box = hud::CaptureRegions(hud::Layout::For(source.size())).back();
                const auto tile = pixels(box).clone();
                frame = CapturePixels::Packed(tile.reshape(4, 1), source.size(), {box});
                pixels.setTo(cv::Scalar::all(0));
                tile.copyTo(pixels(box));
            }
            const auto expected = Runtime::RecognizeSnapshotForDiagnostics(pixels);
            require(expected.status == CoordinateRecognitionStatus::Ready && !expected.candidates.empty(),
                "CTC worker fixture must have a positive synchronous read");
            const auto measured = OcrMemory::Read();
            if (session > 1) {
                std::cout << "OCR stats " << measured.status << " inUse=" << measured.inUse
                    << " max=" << measured.maxInUse << " total=" << measured.totalAllocated
                    << " workspace=" << measured.workspace << std::endl;
                require(measured.workspace >= 320 * 32 * 3 && measured.input == ready.input &&
                    std::string_view(measured.status) == "ready" && measured.maxInUse >= measured.inUse &&
                    measured.maxInUse > 0 && measured.totalAllocated > 0, "missing ORT allocation statistics");
            } else require(!measured.input && !measured.workspace, "disabled CTC trace published memory");
            CoordinateRecognitionRequest request;
            request.sessionId = session;
            request.uiGeneration = session + 3;
            request.frameId = session + 10;
            request.requestId = session + 21;
            request.capturedAt = Clock::now();
            request.completionSignal = wake;
            const auto seen = wake->Snapshot();
            require(Runtime::Submit(request, frame), "first request after preload refused");
            // Simulate immediately recycling the entire source allocation.
            cv::Mat recycled = frame.Storage();
            recycled.setTo(cv::Scalar::all(0));
            if (session != 3) {
                require(wake->WaitUntil(seen, Clock::now() + std::chrono::seconds(15), false),
                    "CTC worker failed to notify completion");
                CoordinateRecognitionResult actual;
                require(Runtime::TryTakeLatestResult(actual) && !Runtime::HasLatestResult() &&
                    actual.sessionId == session && actual.uiGeneration == request.uiGeneration &&
                    actual.frameId == request.frameId && actual.requestId == request.requestId &&
                    actual.capturedAt == request.capturedAt && actual.status == expected.status &&
                    actual.candidates.size() == expected.candidates.size(), "CTC worker envelope mismatch");
                for (size_t i = 0; i < actual.candidates.size(); ++i) {
                    const auto& a = actual.candidates[i];
                    const auto& b = expected.candidates[i];
                    require(a.x == b.x && a.y == b.y && a.z == b.z && a.rawText == b.rawText &&
                        a.modelScore == b.modelScore, "CTC worker result differs from synchronous inference");
                }
            }
            Runtime::Shutdown();
            require(!OcrMemory::Read().input && std::string_view(OcrMemory::Read().status) == "idle",
                "CTC stats retained beyond shutdown");
        }
        require(!Runtime::HasLatestResult() && !Runtime::isLoaded, "CTC worker shutdown incomplete");
        std::cout << "CTC worker matched full and packed inputs across five sessions, including cancellation\n";
        return 0;
    } catch (const std::exception& e) {
        Runtime::Shutdown();
        std::cerr << e.what() << '\n';
        return 1;
    }
}
