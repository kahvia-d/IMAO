#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include "../CoordinateOffline/SampleStore.h"
#include "Coordinate/CameraHeading.h"

namespace camera {
namespace wgc = winrt::Windows::Graphics::Capture;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

// Poll on the sampling thread. Only map the minimap for regular frames and
// the landscape when the mouse has stopped. No desktop capture fallback.
class CameraFrames {
    HWND target;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::com_ptr<ID3D11Texture2D> staging[2];
    cv::Size sizes[2]{};
public:
    explicit CameraFrames(HWND window) : target(window) {
        winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
        winrt::com_ptr<IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
        auto factory = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(factory->CreateForWindow(target, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
        pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(inspectable.as<IDirect3DDevice>(),
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
        session = pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        session.StartCapture();
    }
    ~CameraFrames() {
        try { session.Close(); pool.Close(); }
        catch (const winrt::hresult_error& e) { std::cerr << "capture close failed " << e.code().value << '\n'; }
    }
    auto Next() {
        auto frame = pool.TryGetNextFrame();
        if (frame) if (auto newer = pool.TryGetNextFrame()) frame = std::move(newer);
        return frame;
    }
    cv::Rect Client(const wgc::Direct3D11CaptureFrame& frame) const {
        RECT client{}, bounds{};
        POINT origin{};
        if (!GetClientRect(target, &client) || !ClientToScreen(target, &origin))
            throw std::runtime_error("client lost");
        auto size = frame.ContentSize();
        cv::Rect rect(origin.x,origin.y,client.right,client.bottom);
        if (size.Width == rect.width && size.Height == rect.height) return {0,0,rect.width,rect.height};
        if (FAILED(DwmGetWindowAttribute(target,DWMWA_EXTENDED_FRAME_BOUNDS,&bounds,sizeof(bounds))) ||
            size.Width != bounds.right-bounds.left || size.Height != bounds.bottom-bounds.top) {
            if (!GetWindowRect(target,&bounds)) throw std::runtime_error("window lost");
        }
        return MapCapturedClient({size.Width,size.Height}, rect,
            {bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top});
    }
    cv::Mat Read(const wgc::Direct3D11CaptureFrame& frame, cv::Rect r, int slot) {
        auto access=frame.Surface().as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (r.empty() || (r & cv::Rect(0,0,desc.Width,desc.Height)) != r ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count != 1)
            throw std::runtime_error("invalid capture surface");
        auto& dest = staging[slot];
        if (!dest || sizes[slot] != r.size()) {
            dest = nullptr;
            D3D11_TEXTURE2D_DESC cpu{};
            cpu.Width=r.width; cpu.Height=r.height; cpu.Format=desc.Format;
            cpu.ArraySize=cpu.MipLevels=cpu.SampleDesc.Count=1;
            cpu.Usage=D3D11_USAGE_STAGING; cpu.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(device->CreateTexture2D(&cpu,nullptr,dest.put()));
            sizes[slot]=r.size();
        }
        D3D11_BOX box{UINT(r.x),UINT(r.y),0,UINT(r.br().x),UINT(r.br().y),1};
        context->CopySubresourceRegion(dest.get(),0,0,0,0,texture.get(),0,&box);
        cv::Mat pixels(r.size(), CV_8UC4);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        winrt::check_hresult(context->Map(dest.get(),0,D3D11_MAP_READ,0,&mapped));
        for (int y=0;y<r.height;++y)
            std::memcpy(pixels.ptr(y),static_cast<BYTE*>(mapped.pData)+size_t(y)*mapped.RowPitch,size_t(r.width)*4);
        context->Unmap(dest.get(),0);
        return pixels;
    }
};

// Store only matched coordinates. SIFT descriptors and image pixels stay in RAM.
struct Landscape {
    std::vector<cv::KeyPoint> points;
    cv::Mat descriptors;
    double scaleX{},scaleY{};
    static cv::Rect Region(cv::Size client) {
        const int x=client.width/7, y=client.height/6;
        return {x,y,client.width-2*x,client.height-2*y};
    }
    explicit Landscape(const cv::Mat& bgra) {
        cv::Mat smaller, gray;
        double scale=std::min(1.,960./bgra.cols);
        cv::resize(bgra,smaller,{},scale,scale,cv::INTER_AREA);
        cv::cvtColor(smaller,gray,cv::COLOR_BGRA2GRAY);
        cv::Mat mask(gray.size(),CV_8U,cv::Scalar(255));
        mask(cv::Rect(gray.cols*36/100,gray.rows/3,gray.cols*28/100,gray.rows-gray.rows/3)).setTo(0);
        cv::SIFT::create(1400)->detectAndCompute(gray,mask,points,descriptors);
        scaleX=double(bgra.cols)/gray.cols;
        scaleY=double(bgra.rows)/gray.rows;
    }
    cv::Point2d Point(int i) const {
        const auto p=points[i].pt;
        return {(p.x+.5)*scaleX-.5,(p.y+.5)*scaleY-.5};
    }
    std::vector<cv::Vec4d> Matches(const Landscape& next) const {
        std::vector<cv::Vec4d> result;
        if (descriptors.empty() || next.descriptors.rows<2) return result;
        std::vector<std::vector<cv::DMatch>> pairs;
        cv::BFMatcher(cv::NORM_L2).knnMatch(descriptors,next.descriptors,pairs,2);
        for (auto& pair : pairs) {
            if (pair.size()!=2 || pair[0].distance>=.74f*pair[1].distance) continue;
            auto a=Point(pair[0].queryIdx), b=next.Point(pair[0].trainIdx);
            result.push_back({a.x,a.y,b.x,b.y});
        }
        return result;
    }
};
}
