#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CtcCoordinateRecognizer.h"
#include "CtcLineDecoder.h"
#include "CtcPrefixCheck.h"
#include "Spatial/FieldSession.h"
#include "Spatial/FieldReport.h"

#include "../../Diagnostics/ReproCapture.h"
#include "../HudLayout.h"
#include "../../Runtime/FrameStorageAccounting.h"
#include "../../Runtime/OcrMemory.h"
#include <charconv>
#include <cstring>
#include "../../../packages/onnxruntime/include/onnxruntime_c_api.h"
#include <opencv2/imgproc.hpp>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr int kCtcH = 32;
constexpr int kCtcW = 320;
constexpr int kCtcClasses = 13; // 0=blank, 1..10='0'..'9', 11='-', 12=','
constexpr char kCtcChars[] = "0123456789-,";

std::string RuntimeErrorUtf8(const std::string& message) {
    if (message.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, message.data(),
        static_cast<int>(message.size()), nullptr, 0) > 0) return message;
    const int count = MultiByteToWideChar(CP_ACP, 0, message.data(), static_cast<int>(message.size()), nullptr, 0);
    if (count <= 0) return "CPU runtime error (message encoding unavailable)";
    std::wstring wide(count, L'\0');
    MultiByteToWideChar(CP_ACP, 0, message.data(), static_cast<int>(message.size()), wide.data(), count);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, nullptr, 0, nullptr, nullptr);
    std::string utf8(bytes, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, utf8.data(), bytes, nullptr, nullptr);
    return utf8;
}

// The runtime serializes a recognizer's calls under inferenceMutex_.
// Keep this storage local to the model lifetime, including the CLAHE LUT.
struct CtcWorkspace {
    std::array<float, 3 * kCtcH * kCtcW> tensor;
    cv::Mat bgr, padded, resized, lab, blurred, enhanced;
    std::array<cv::Mat,3> channels;
    cv::Ptr<cv::CLAHE> clahe;
    CoordinateCtc::PrefixCheck prefixCheck;

    size_t ImageBytes() const {
        size_t bytes = prefixCheck.ImageBytes();
        for (const auto* mat : {&bgr, &padded, &resized, &lab, &blurred, &enhanced,
                                &channels[0], &channels[1], &channels[2]})
            if (mat->u) bytes += mat->u->size;
        return bytes;
    }

    cv::Mat Prepare(const cv::Mat& crop) {
        const int target = hud::CtcStripWidth(crop.rows);
        const auto strip = crop.colRange(0, std::min(target, crop.cols));
        cv::Mat color;
        if (strip.channels() == 1 || strip.channels() == 4) {
            cv::cvtColor(strip, bgr, strip.channels() == 4 ? cv::COLOR_BGRA2BGR : cv::COLOR_GRAY2BGR);
            color = bgr;
        } else color = strip;
        if (color.cols == target) return color;
        cv::copyMakeBorder(color, padded, 0, 0, 0, target - color.cols, cv::BORDER_REPLICATE);
        return padded;
    }

    const cv::Mat& Resize(const cv::Mat& roi, int interpolation) {
        cv::resize(roi, resized, cv::Size(kCtcW, kCtcH), 0, 0, interpolation);
        return resized;
    }

    const cv::Mat& Enhance(const cv::Mat& roi) {
        cv::cvtColor(Resize(roi, cv::INTER_CUBIC), lab, cv::COLOR_BGR2Lab);
        cv::split(lab, channels.data());
        if (!clahe) clahe = cv::createCLAHE(2.5, cv::Size(6, 4));
        auto& lightness = channels[0];
        clahe->apply(lightness, lightness);
        cv::GaussianBlur(lightness, blurred, cv::Size(0, 0), 0.9);
        cv::addWeighted(lightness, 1.35, blurred, -0.35, 0.0, lightness);
        cv::merge(channels.data(), channels.size(), lab);
        cv::cvtColor(lab, enhanced, cv::COLOR_Lab2BGR);
        return enhanced;
    }
};

// 严格解析单轴整数（允许首位负号，禁止空串/非法字符/越界）。
bool ParseCtcInt(const std::string& s, int maxDigits, int maxAbs, int& out) {
    if (s.empty()) return false;
    size_t pos = 0;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        pos = 1;
    }
    const size_t digits = s.size() - pos;
    if (digits == 0 || static_cast<int>(digits) > maxDigits) return false;
    int val = 0;
    for (size_t i = pos; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        val = val * 10 + (s[i] - '0');
    }
    if (val > maxAbs) return false;
    out = neg ? -val : val;
    return true;
}

bool ParseCtcCoord(const std::string& text, int& x, int& y, int& z) {
    const size_t c1 = text.find(',');
    if (c1 == std::string::npos) return false;
    const size_t c2 = text.find(',', c1 + 1);
    if (c2 == std::string::npos || text.find(',', c2 + 1) != std::string::npos) return false;
    return ParseCtcInt(text.substr(0, c1), 5, 20000, x) &&
           ParseCtcInt(text.substr(c1 + 1, c2 - c1 - 1), 5, 20000, y) &&
           ParseCtcInt(text.substr(c2 + 1), 4, 5000, z);
}

struct CtcDecodeOutput {
    bool valid = false;
    bool spacingValid = true;
    bool separateSuffix = false;
    int x = 0, y = 0, z = 0;
    double minProb = 0.0;
    std::string text;
    CoordinateCtc::Prefix prefix;
    bool recovered = false;

    bool Recover(double minCharProb) {
        if (!prefix.length || prefix.minProb < minCharProb) return false;
        const auto candidate = text.substr(0, prefix.length);
        if (!ParseCtcCoord(candidate, x, y, z)) return false;
        text.resize(prefix.length);
        minProb = prefix.minProb;
        recovered = true;
        separateSuffix = true;
        spacingValid = true;
        valid = true;
        return true;
    }
};
} // namespace

struct CtcCoordinateRecognizer::State {
    HMODULE library = nullptr;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* memory = nullptr;
    CtcWorkspace workspace;
    CoordinateFields::Session fields;
    OrtValue* input = nullptr;

    // 镜像负号跳变守卫状态（防止特效或糊帧物理抹除/误判行首负号引发跨半球跳变）。
    bool hasLastCtc = false;
    int lastCtcX = 0;
    int lastCtcY = 0;
    int mirrorStreak = 0;
    int mirrorX = 0;
    int mirrorY = 0;
    std::chrono::steady_clock::time_point lastCtcAt{};

    void Check(OrtStatus* status) const {
        if (!status) return;
        std::string message = api->GetErrorMessage(status);
        api->ReleaseStatus(status);
        throw std::runtime_error("coordinate CTC: " + RuntimeErrorUtf8(message));
    }

    OrtAllocator *diagnosticAllocator = nullptr, *fieldAllocator = nullptr;
    OcrMemory::Clock::time_point lastInferenceSample{};
    bool tracing = false;

    void Measure(bool afterInference) noexcept {
        const auto now = OcrMemory::Clock::now();
        const bool first = lastInferenceSample == OcrMemory::Clock::time_point{};
        if (afterInference && !first && now - lastInferenceSample < std::chrono::seconds(5)) return;
        if (afterInference) lastInferenceSample = now;
        OcrMemory::Snapshot sample;
        sample.sampled = now;
        sample.status = "error";
        sample.input = sizeof(workspace.tensor);
        sample.workspace = workspace.ImageBytes() + fields.WorkspaceBytes();
        // Keep the CTC input counter stable. Detector tensors are part of
        // workspace above. Count both ORT arenas, never the global allocator.
        for (auto* allocator : {diagnosticAllocator, fieldAllocator}) {
            OrtKeyValuePairs* stats = nullptr;
            if (!allocator) { sample.status = "error"; break; }
            if (auto* error = api->AllocatorGetStats(allocator, &stats)) {
                api->ReleaseStatus(error);
                sample.status = "error";
                break;
            }
            if (!stats) { sample.status = "error"; break; }
            const auto accumulate = [&](const char* key, uint64_t& sum) {
                const char* begin = api->GetKeyValue(stats, key);
                if (!begin) return false;
                const auto* end = begin + std::strlen(begin);
                uint64_t value = 0;
                auto result = std::from_chars(begin, end, value);
                if (result.ec != std::errc{} || result.ptr != end) return false;
                sum += value;
                return true;
            };
            const bool available = api->GetKeyValue(stats, "InUse") != nullptr;
            const bool complete = available && accumulate("InUse", sample.inUse) &&
                accumulate("MaxInUse", sample.maxInUse) && accumulate("TotalAllocated", sample.totalAllocated);
            api->ReleaseKeyValuePairs(stats);
            sample.status = complete ? "ready" : available ? "error" : "unsupported";
            if (!complete) break;
        }
        OcrMemory::Publish(sample);
        if (!afterInference) FrameStorage::Mark("ocr-ready");
        else if (first) FrameStorage::Mark("ocr-first");
    }

    ~State() {
        if (api) {
            if (diagnosticAllocator) api->ReleaseAllocator(diagnosticAllocator);
            if (fieldAllocator) api->ReleaseAllocator(fieldAllocator);
            fields.Reset();
            if (input) api->ReleaseValue(input);
            if (session) api->ReleaseSession(session);
            if (memory) api->ReleaseMemoryInfo(memory);
            if (env) api->ReleaseEnv(env);
        }
        if (library) FreeLibrary(library);
        if (tracing) {
            OcrMemory::Publish({});
            FrameStorage::Mark("ocr-released");
        }
    }
};

cv::Rect CtcCoordinateRecognizer::Region(cv::Size frame) {
    if (frame.width <= 0 || frame.height <= 0) return {};
    // 与原 YOLO 坐标行裁剪框保持完全一致（2560x1440 下对应 [32, 1405, 608, 33]）。
    const auto region = hud::MapBox(frame, hud::kCtcCoordinateLine);
    if (region.height < CoordinateFields::kMinHeight || region.width < CoordinateFields::StripWidth(region.height) ||
        (region & cv::Rect({}, frame)) != region) return {};
    return region;
}

CtcCoordinateRecognizer::~CtcCoordinateRecognizer() = default;

CtcCoordinateRecognizer::CtcCoordinateRecognizer(const std::filesystem::path& directory)
    : directory_(directory) {
    wchar_t profile[32]{};
    const auto len = GetEnvironmentVariableW(L"IMAO_OCR_PROFILE", profile, 32);
    cloudEnhanced_ = (len > 0 && len < 32 && _wcsicmp(profile, L"cloud") == 0);
    Initialize();
}

void CtcCoordinateRecognizer::Initialize() {
    state_.reset();
    state_ = std::make_unique<State>();
    auto& s = *state_;

    // 显式加载应用自带纯 CPU onnxruntime.dll，不搜索系统 PATH，不依赖 DirectML。
    s.library = LoadLibraryExW(
        (std::filesystem::absolute(directory_) / L"onnxruntime.dll").c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!s.library) {
        throw std::runtime_error("coordinate CTC runtime DLL unavailable: " + std::to_string(GetLastError()));
    }
    const auto entry = reinterpret_cast<const OrtApiBase*(ORT_API_CALL*)()>(GetProcAddress(s.library, "OrtGetApiBase"));
    if (!entry || (s.api = entry()->GetApi(ORT_API_VERSION)) == nullptr) {
        throw std::runtime_error("coordinate CTC runtime API unavailable");
    }
    s.Check(s.api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "IMao-coordinate-ctc", &s.env));

    const auto modelPath = directory_ / (cloudEnhanced_ ? L"coord_ctc_v2.onnx" : L"coord_ctc_v1.onnx");
    if (!std::filesystem::is_regular_file(modelPath)) {
        throw std::runtime_error("coordinate CTC model missing: " + modelPath.string());
    }

    OrtSessionOptions* options = nullptr;
    s.Check(s.api->CreateSessionOptions(&options));
    try {
        s.Check(s.api->SetIntraOpNumThreads(options, 4));
        s.Check(s.api->SetInterOpNumThreads(options, 1));
        s.Check(s.api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL));
        s.Check(s.api->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0"));
        s.Check(s.api->CreateSession(s.env, modelPath.c_str(), options, &s.session));
    } catch (...) {
        s.api->ReleaseSessionOptions(options);
        throw;
    }
    s.api->ReleaseSessionOptions(options);
    s.Check(s.api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &s.memory));
    const int64_t shape[] = {1, 3, kCtcH, kCtcW};
    auto& tensor = s.workspace.tensor;
    s.Check(s.api->CreateTensorWithDataAsOrtValue(
        s.memory, tensor.data(), tensor.size() * sizeof(float), shape, 4,
        ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &s.input));
    s.fields.Open(s);
    if (FrameStorage::stageSink) {
        s.tracing = true;
        if (auto* error = s.api->CreateAllocator(s.session, s.memory, &s.diagnosticAllocator))
            s.api->ReleaseStatus(error);
        if (auto* error = s.api->CreateAllocator(s.fields.Handle(), s.memory, &s.fieldAllocator))
            s.api->ReleaseStatus(error);
        s.Measure(false);
    }
}

nlohmann::json CtcCoordinateRecognizer::RuntimeInfo() const {
    return {
        {"backend", "cpu"},
        {"requested", cloudEnhanced_ ? "cloud" : "standard"},
        {"adapter", 0},
        {"fallback", ""}
    };
}

namespace {
template <typename StateT>
CtcDecodeOutput RunCtcPass(StateT& s, const cv::Mat& bgr320, double minCharProb, bool cloud) {
    CtcDecodeOutput res;
    if (!s.api || !s.session || !s.memory || bgr320.rows != kCtcH || bgr320.cols != kCtcW) return res;
    auto& tensor = s.workspace.tensor;
    constexpr int plane = kCtcH * kCtcW;
    for (int y = 0; y < kCtcH; ++y) {
        const auto* row = bgr320.ptr<cv::Vec3b>(y);
        for (int x = 0; x < kCtcW; ++x) {
            const int idx = y * kCtcW + x;
            tensor[idx] = row[x][2] * (1.0f / 255.0f);
            tensor[plane + idx] = row[x][1] * (1.0f / 255.0f);
            tensor[2 * plane + idx] = row[x][0] * (1.0f / 255.0f);
        }
    }
    OrtValue* output = nullptr;
    struct Guard {
        StateT& st;
        OrtValue*& v;
        ~Guard() { if (v) st.api->ReleaseValue(v); }
    } outGuard{s, output};

    const char* inputName = "input";
    const char* outputName = "logits";
    s.Check(s.api->Run(s.session, nullptr, &inputName, &s.input, 1, &outputName, 1, &output));

    OrtTensorTypeAndShapeInfo* info = nullptr;
    s.Check(s.api->GetTensorTypeAndShape(output, &info));
    size_t ndims = 0;
    s.Check(s.api->GetDimensionsCount(info, &ndims));
    int64_t dims[3] = {0, 0, 0};
    if (ndims == 3) s.Check(s.api->GetDimensions(info, dims, 3));
    s.api->ReleaseTensorTypeAndShapeInfo(info);
    if (ndims != 3 || dims[0] != 1 || dims[1] <= 0 || dims[2] != kCtcClasses) return res;

    const float* logits = nullptr;
    s.Check(s.api->GetTensorMutableData(output, reinterpret_cast<void**>(const_cast<float**>(&logits))));

    const int T = static_cast<int>(dims[1]);
    CoordinateCtc::LineDecoder decoder(T, cloud);

    for (int t = 0; t < T; ++t) {
        const float* row = logits + t * kCtcClasses;
        float maxLogit = row[0];
        int bestIdx = 0;
        for (int c = 1; c < kCtcClasses; ++c) {
            if (row[c] > maxLogit) {
                maxLogit = row[c];
                bestIdx = c;
            }
        }
        double sumExp = 0.0;
        for (int c = 0; c < kCtcClasses; ++c) {
            sumExp += std::exp(static_cast<double>(row[c] - maxLogit));
        }
        const double prob = 1.0 / sumExp;
        decoder.Push(bestIdx ? kCtcChars[bestIdx - 1] : 0, t, prob);
    }
    auto line = decoder.Finish();
    res.text = std::move(line.text);
    res.minProb = line.minProb;
    res.spacingValid = line.spacingValid;
    res.separateSuffix = line.separateSuffix;
    res.prefix = line.prefix;
    if (res.spacingValid && res.minProb >= minCharProb && ParseCtcCoord(res.text, res.x, res.y, res.z)) {
        res.valid = true;
    }
    return res;
}

template <typename StateT>
bool PassCtcMirrorSignGuard(StateT& s, int x, int y) {
    const auto now = std::chrono::steady_clock::now();
    if (!s.hasLastCtc || std::chrono::duration_cast<std::chrono::milliseconds>(now - s.lastCtcAt).count() > 3500) {
        s.hasLastCtc = true;
        s.lastCtcX = x;
        s.lastCtcY = y;
        s.lastCtcAt = now;
        s.mirrorStreak = 0;
        return true;
    }
    const bool isMirrorX = (std::abs(x + s.lastCtcX) <= 45 && std::abs(y - s.lastCtcY) <= 45 && std::abs(s.lastCtcX) > 45);
    const bool isMirrorY = (std::abs(x - s.lastCtcX) <= 45 && std::abs(y + s.lastCtcY) <= 45 && std::abs(s.lastCtcY) > 45);
    if (isMirrorX || isMirrorY) {
        if (s.mirrorStreak > 0 && std::abs(x - s.mirrorX) <= 25 && std::abs(y - s.mirrorY) <= 25) {
            ++s.mirrorStreak;
        } else {
            s.mirrorStreak = 1;
        }
        s.mirrorX = x;
        s.mirrorY = y;
        if (s.mirrorStreak < 6) return false;
    }
    s.lastCtcX = x;
    s.lastCtcY = y;
    s.lastCtcAt = now;
    s.mirrorStreak = 0;
    return true;
}
} // namespace

// First use of Lab can build conversion tables. Do that alongside model
// loading, without running inference or priming the coordinate history.
void CtcCoordinateRecognizer::WarmupColorConversion() {
    cv::Mat pixels(kCtcH,kCtcW,CV_8UC3,cv::Scalar::all(0)), lab;
    cv::cvtColor(pixels,lab,cv::COLOR_BGR2Lab);
    cv::cvtColor(lab,pixels,cv::COLOR_Lab2BGR);
}

nlohmann::json CtcCoordinateRecognizer::Recognize(const cv::Mat& crop, bool calibrated, Timing* timing,
                                                        nlohmann::json* detection) {
    if (detection) *detection = nullptr;
    if (crop.empty() || !state_ || !state_->session) return nullptr;
    // RunCtcPass reads one Vec3b per pixel after grayscale/BGRA conversion.
    if (crop.type() != CV_8UC1 && crop.type() != CV_8UC3 && crop.type() != CV_8UC4)
        throw std::invalid_argument("unsupported coordinate crop pixels");

    if (timing) *timing = {};
    auto mark = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        const auto now = std::chrono::steady_clock::now();
        const auto ms = std::chrono::duration<double,std::milli>(now-mark).count();
        mark = now;
        return ms;
    };
    auto reading = state_->fields.Read(*state_, crop);
    if (timing) timing->firstPassMs = elapsed();
    const char* channel = "none";
    const auto verify = [&](const cv::Mat& pixels, CoordinateFields::Reading& candidate) {
        const double minProb = cloudEnhanced_ ? .70 : .78;
        auto& workspace = state_->workspace;
        const auto roi = state_->fields.VerifierInput(workspace.Prepare(pixels), pixels.rows, 0, candidate, cloudEnhanced_);
        auto out = RunCtcPass(*state_, workspace.Resize(roi, cv::INTER_LINEAR), minProb, cloudEnhanced_);
        if (timing) timing->firstPassMs += elapsed();
        channel = "ctc-raw";
        CoordinateCtc::PrefixEvidence evidence;
        if (!out.valid) {
            const auto& enhanced = workspace.Enhance(roi);
            if (timing) timing->enhancementMs += elapsed();
            auto labOut = RunCtcPass(*state_, enhanced, minProb, cloudEnhanced_);
            // Preserve normal reads from both passes. Only use a shorter
            // prefix when both failed, preferring the unenhanced pass.
            if (!labOut.valid && !out.Recover(minProb)) labOut.Recover(minProb);
            if (labOut.valid) {
                out = std::move(labOut);
                channel = "ctc-lab";
            }
            if (out.recovered && pixels.cols >= roi.cols) {
                evidence = workspace.prefixCheck.Verify(roi, out.text, out.minProb);
                if (evidence.signConflict) out.valid = false;
            }
            if (timing) timing->retryMs += elapsed();
        }
        candidate.Check(out.valid, out.x, out.y, !out.recovered || evidence.heightTrusted, out.z, out.minProb);
        return evidence.signConflict || (out.valid && (out.x != candidate.x || out.y != candidate.y));
    };
    state_->fields.VerifyReading(*state_, crop, reading, verify);
    if (timing) timing->retryMs += elapsed();
    if (state_->tracing) state_->Measure(true);
    if (timing) timing->memorySampleMs = elapsed();
    const bool mirror = reading.valid && !PassCtcMirrorSignGuard(*state_, reading.x, reading.y);
    auto selected = CoordinateFields::Select(reading, mirror);
    const bool recording = ReproCapture::Active();
    if (recording || detection) {
        auto trace = CoordinateFields::Trace(reading, calibrated, cloudEnhanced_, channel, mirror, selected);
        if (recording) ReproCapture::Record("ocr-detections", trace);
        if (detection) *detection = std::move(trace);
    }
    return selected;
}
