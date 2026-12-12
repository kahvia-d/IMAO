#pragma once
#include "Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.h"
#include "Coordinate/HudLayout.h"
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
    try {
        const auto source = cv::imread((root / image).string(), cv::IMREAD_COLOR);
        require(!source.empty(), "missing CTC worker source");
        const auto directory = (root / "Assets" / "models" / "coordinate-ctc").string();
        auto wake = std::make_shared<LocalizationSignal>();
        for (std::uint64_t session = 1; session <= 5; ++session) {
            require(!Runtime::HasLatestResult() && !Runtime::isLoaded && !Runtime::Submit({}),
                "an idle recognizer retained a result, model or pending queue");
            Runtime::BeginPreload(directory);
            std::string error;
            if (!Runtime::AwaitReady(error)) throw std::runtime_error("CTC worker preload: " + error);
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
