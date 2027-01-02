#include "../../src/Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.h"
#include "../../tests/CtcReplay.h"
#include "../../tests/CtcWorkerTests.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <optional>
#include <vector>

namespace {
std::optional<CoordinateCandidate> ParseExpected(const std::string& expectedText) {
    const auto expected = CoordinateCandidateParser::Parse(expectedText, 1.0f);
    if (expected.empty()) return std::nullopt;
    return expected.front();
}
}

int wmain(int argumentCount, wchar_t** arguments) {
    if (argumentCount == 4 && std::wstring(arguments[1]) == L"--check-ctc-worker")
        return CheckCtcWorker(arguments[2], arguments[3]);
    if (argumentCount == 5 && (std::wstring(arguments[1]) == L"--ctc-full" ||
        std::wstring(arguments[1]) == L"--ctc-hud"))
        return ReplayCtc(arguments[2], arguments[3], arguments[4], std::wstring(arguments[1]) == L"--ctc-hud");
    if (argumentCount != 4) {
        std::wcerr << L"Usage: IMaoCoordinateRegression [--ctc-full|--ctc-hud] <repo-root> <manifest.json> <report.json>\n"
                      L"       IMaoCoordinateRegression --check-ctc-worker <repo-root> <image>\n";
        return 2;
    }
    const std::filesystem::path repositoryRoot(arguments[1]);
    const std::filesystem::path manifestPath(arguments[2]);
    const std::filesystem::path reportPath(arguments[3]);

    std::ifstream manifestFile(manifestPath);
    if (!manifestFile) {
        std::cerr << "Regression manifest cannot be opened.\n";
        return 1;
    }
    const nlohmann::json manifest = nlohmann::json::parse(manifestFile);
    IdentifyWorldCoordinates::BeginPreload(
        (repositoryRoot / "Assets" / "models" / "coordinate-ctc").string());
    std::string initializationError;
    if (!IdentifyWorldCoordinates::AwaitReady(initializationError)) {
        std::cerr << "Recognition model initialization failed: " << initializationError << '\n';
        return 1;
    }

    int processed = 0;
    int missing = 0;
    int labeled = 0;
    int labeledMatched = 0;
    int labeledExactMatched = 0;
    int producedCandidates = 0;
    std::vector<double> inferenceTimes;
    nlohmann::json sampleResults = nlohmann::json::array();
    for (const auto& sample : manifest.at("samples")) {
        const auto imagePath = repositoryRoot / sample.at("image").get<std::string>();
        const cv::Mat image = cv::imread(imagePath.string(), cv::IMREAD_UNCHANGED);
        if (image.empty()) {
            ++missing;
            continue;
        }
        ++processed;
        // CTC retries low-confidence input internally. Submitting the same
        // pixels twice would also count two observations in the sign guard.
        const auto result = sample.value("fullSnapshot", false)
            ? IdentifyWorldCoordinates::RecognizeSnapshotForDiagnostics(image)
            : IdentifyWorldCoordinates::RecognizeCropForDiagnostics(image);
        inferenceTimes.push_back(result.inferenceMilliseconds);
        producedCandidates += static_cast<int>(result.candidates.size());

        const bool hasExpected = sample.contains("expectedText") && !sample.at("expectedText").is_null();
        bool matched = false;
        bool exactMatched = false;
        if (hasExpected) {
            ++labeled;
            const std::string expected = sample.at("expectedText").get<std::string>();
            const auto expectedCandidate = ParseExpected(expected);
            for (const auto& candidate : result.candidates) {
                if (expectedCandidate.has_value()) {
                    if (candidate.x == expectedCandidate->x && candidate.y == expectedCandidate->y) matched = true;
                    if (candidate.x == expectedCandidate->x && candidate.y == expectedCandidate->y &&
                        candidate.hasHeight && candidate.z == expectedCandidate->z) exactMatched = true;
                }
            }
            if (matched) ++labeledMatched;
            if (exactMatched) ++labeledExactMatched;
        }

        nlohmann::json candidates = nlohmann::json::array();
        for (const auto& candidate : result.candidates) {
            candidates.push_back({
                {"rawText", candidate.rawText}, {"score", candidate.modelScore},
                {"x", candidate.x}, {"y", candidate.y}, {"hasHeight", candidate.hasHeight},
                {"z", candidate.hasHeight ? nlohmann::json(candidate.z) : nlohmann::json(nullptr)},
                {"correction", candidate.correction}
            });
        }
        sampleResults.push_back({
            {"id", sample.at("id")}, {"labeled", hasExpected}, {"matched", matched},
            {"exact3dMatched", exactMatched},
            {"inferenceMilliseconds", result.inferenceMilliseconds},
            {"candidates", candidates}
        });
    }
    IdentifyWorldCoordinates::Shutdown();

    std::sort(inferenceTimes.begin(), inferenceTimes.end());
    const auto percentile = [&](double value) -> double {
        if (inferenceTimes.empty()) return 0.0;
        const auto index = static_cast<std::size_t>(std::ceil(value * inferenceTimes.size()) - 1.0);
        return inferenceTimes[std::min(index, inferenceTimes.size() - 1)];
    };
    nlohmann::json report = {
        {"processed", processed}, {"recognitionRequests", inferenceTimes.size()},
        {"missing", missing}, {"labeled", labeled},
        {"labeledMatched", labeledMatched},
        {"labeledSuccessRate", labeled == 0 ? 0.0 : static_cast<double>(labeledMatched) / labeled},
        {"labeledExact3dMatched", labeledExactMatched},
        {"labeledExact3dSuccessRate", labeled == 0 ? 0.0 : static_cast<double>(labeledExactMatched) / labeled},
        {"producedCandidates", producedCandidates},
        {"inferenceP50Milliseconds", percentile(0.50)},
        {"inferenceP95Milliseconds", percentile(0.95)},
        {"samples", sampleResults}
    };
    std::filesystem::create_directories(reportPath.parent_path());
    std::ofstream reportFile(reportPath, std::ios::binary | std::ios::trunc);
    reportFile << report.dump(2) << '\n';
    if (!reportFile) {
        std::cerr << "Regression report cannot be written.\n";
        return 1;
    }
    std::cout << report.dump() << '\n';
    return missing == 0 ? 0 : 1;
}
