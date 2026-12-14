#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace guide {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
constexpr UINT ImageReady = WM_APP + 1;

struct Request {
    uint64_t generation;
    fs::path file;
    UINT width, height;
    bool large;
};

struct Pixels {
    UINT width{}, height{};
    std::vector<uint32_t> data;
    HRESULT error = S_OK;
    explicit operator bool() const { return !data.empty() && SUCCEEDED(error); }
};

inline void Check(HRESULT hr) { if (FAILED(hr)) throw hr; }

// WIC decodes into the requested box. No full-size application buffer for thumbnails.
// Bound both source pixels (including unusually narrow images) and output before allocating.
inline Pixels ReadImage(IWICImagingFactory* factory, const Request& request) {
    std::error_code ec;
    const auto bytes = fs::file_size(request.file, ec);
    if (ec || bytes == 0 || bytes > 12u * 1024 * 1024) throw WINCODEC_ERR_BADIMAGE;
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromFilename(request.file.c_str(), nullptr, GENERIC_READ,
                                             WICDecodeMetadataCacheOnDemand, &decoder));
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame));
    UINT w, h;
    Check(frame->GetSize(&w, &h));
    if (!w || !h || w > 16384 || h > 16384 || uint64_t(w)*h > 32u*1024*1024)
        throw WINCODEC_ERR_IMAGESIZEOUTOFRANGE;
    const double scale = std::min({1., double(request.width)/w, double(request.height)/h});
    Pixels result;
    result.width = std::max(1u, UINT(std::lround(w*scale)));
    result.height = std::max(1u, UINT(std::lround(h*scale)));
    if (uint64_t(result.width)*result.height > 12u*1024*1024) throw WINCODEC_ERR_IMAGESIZEOUTOFRANGE;
    ComPtr<IWICBitmapScaler> scaler;
    IWICBitmapSource* source = frame.Get();
    if (result.width != w || result.height != h) {
        Check(factory->CreateBitmapScaler(&scaler));
        Check(scaler->Initialize(source, result.width, result.height, WICBitmapInterpolationModeFant));
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> convert;
    Check(factory->CreateFormatConverter(&convert));
    Check(convert->Initialize(source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                              nullptr, 0, WICBitmapPaletteTypeCustom));
    result.data.resize(size_t(result.width)*result.height);
    Check(convert->CopyPixels(nullptr, result.width*4, UINT(result.data.size()*4),
                              reinterpret_cast<BYTE*>(result.data.data())));
    return result;
}

// The worker owns its COM apartment. The UI owns the bitmaps. Each queue has a
// single slot. Neither a stale completion nor a posted message owns a raw bitmap.
class Loader {
    HWND window;
    std::mutex mutex;
    std::condition_variable condition;
    uint64_t current = 0;
    bool closing = false;
    std::optional<Request> pending;
    std::optional<Pixels> finished;
    std::thread thread;

    void Run() {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IWICImagingFactory> factory;
        HRESULT status = FAILED(init) ? init : CoCreateInstance(CLSID_WICImagingFactory,
            nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        for (;;) {
            std::unique_lock lock(mutex);
            condition.wait(lock, [&] { return closing || pending.has_value(); });
            if (closing) break;
            Request request = std::move(*pending);
            pending.reset();
            lock.unlock();
            Pixels pixels;
            try {
                Check(status);
                pixels = ReadImage(factory.Get(), request);
            } catch (HRESULT hr) { pixels.error = hr; }
              catch (...) { pixels.error = E_FAIL; }
            lock.lock();
            if (!closing && current == request.generation) {
                finished.emplace(std::move(pixels));
                PostMessageW(window, ImageReady, WPARAM(current), request.large);
            }
        }
        factory.Reset();
        if (SUCCEEDED(init)) CoUninitialize();
    }
public:
    explicit Loader(HWND owner) : window(owner), thread([this] { Run(); }) {}
    ~Loader() {
        {
            std::lock_guard lock(mutex);
            closing = true;
        }
        condition.notify_one();
        thread.join();
    }
    void Cancel() {
        std::lock_guard lock(mutex);
        ++current;
        pending.reset();
        finished.reset();
    }
    void Load(fs::path file, UINT w, UINT h, bool large) {
        std::lock_guard lock(mutex);
        finished.reset();
        pending.emplace(Request{++current, std::move(file), w, h, large});
        condition.notify_one();
    }
    std::optional<Pixels> Take(uint64_t generation) {
        std::lock_guard lock(mutex);
        if (generation != current) return {};
        return std::exchange(finished, std::nullopt);
    }
};
}
