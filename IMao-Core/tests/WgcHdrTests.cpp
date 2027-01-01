#define NOMINMAX
#include "WindowsCapture/WindowsGraphicsCapture/WgcHdr.h"
#include <DirectXPackedVector.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
    using Microsoft::WRL::ComPtr;
    using namespace DirectX::PackedVector;
    using Linear = std::array<HALF, 4>;
    using Bytes = std::array<unsigned char, 4>;

    void Check(bool ok, const char* reason)
    {
        if (!ok) throw std::runtime_error(reason);
    }

    void Profiles()
    {
        using WgcHdr::MakeProfile;
        const auto sdr = MakeProfile(nullptr, false, 3000, 420);
        Check(!sdr.curve.Enabled() && sdr.issue.empty(), "SDR must bypass conversion even on HDR hardware");
        const auto hdr = MakeProfile(nullptr, true, 3000, 420);
        Check(hdr.issue.empty() && std::abs(hdr.curve.inverseWhite - 1.0 / 3) < 1e-6, "240 nit white");
        Check(std::abs(hdr.curve.shoulder - (2.5 - 1 / (1.75 - .6))) < 1e-6, "420 nit shoulder");
        const auto changed = MakeProfile(nullptr, true, 2000, 1000);
        Check(changed.curve.inverseWhite == .5f && changed.curve.shoulder > hdr.curve.shoulder,
            "changing monitor or Windows SDR white must change the curve");
        const auto whiteOnly = MakeProfile(nullptr, true, 2000, std::numeric_limits<float>::quiet_NaN());
        Check(!whiteOnly.issue.empty() && whiteOnly.curve.inverseWhite == .5f && whiteOnly.curve.shoulder == 0,
            "invalid peak must use only the available white");
        const auto peakOnly = MakeProfile(nullptr, true, 0, 400);
        Check(!peakOnly.issue.empty() && peakOnly.curve.inverseWhite == .2f, "missing white must be diagnosed");
        const auto missing = MakeProfile(nullptr, true, 0, 0);
        Check(!missing.curve.Enabled() && !missing.issue.empty(), "missing calibration must not silently enable FP16");
    }

    struct Renderer
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        WgcHdr::Converter converter;

        Renderer()
        {
            winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                D3D11_SDK_VERSION, &device, nullptr, &context));
        }

        std::vector<Bytes> Render(const Linear* pixels, UINT w, UINT h, WgcHdr::Curve curve)
        {
            auto input = converter.Input(device.Get(), w, h);
            context->UpdateSubresource(input, 0, nullptr, pixels, static_cast<UINT>(w * sizeof(Linear)), 0);
            auto output = converter.Convert(context.Get(), curve);
            D3D11_TEXTURE2D_DESC desc{};
            output->GetDesc(&desc);
            Check(desc.Width == w && desc.Height == h && desc.Format == WgcHdr::Converter::OutputFormat,
                "wrong readback shape or format");
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.BindFlags = 0;
            ComPtr<ID3D11Texture2D> staging;
            winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, &staging));
            context->CopyResource(staging.Get(), output);
            std::vector<Bytes> result(w * h);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            winrt::check_hresult(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
            for (UINT y = 0; y < h; ++y)
                std::memcpy(result.data() + w * y, static_cast<const BYTE*>(mapped.pData) + mapped.RowPitch * y,
                    w * sizeof(Bytes));
            context->Unmap(staging.Get(), 0);
            return result;
        }
    };

    Linear Pixel(float r, float g, float b)
    {
        return { XMConvertFloatToHalf(r), XMConvertFloatToHalf(g), XMConvertFloatToHalf(b), XMConvertFloatToHalf(1) };
    }

    void Conversion()
    {
        Renderer renderer;
        const auto curve = WgcHdr::MakeProfile(nullptr, true, 3000, 420).curve;
        // Linear scRGB samples and expected encoded BGRA bytes. Include
        // negative channels, toe, midtones, white, peak and above-peak color.
        const Linear samples[] = {
            Pixel(-.25f, 0, 0), Pixel(.003f, .006f, .009f), Pixel(.75f, 1.5f, 0),
            Pixel(1.8f, 1.8f, 1.8f), Pixel(3, 3, 3), Pixel(5.25f, 5.25f, 5.25f),
            Pixel(12.5f, 6.25f, 3.125f)
        };
        const Bytes expected[] = { {0,0,0,255}, {10,7,3,255}, {0,188,137,255},
            {203,203,203,255}, {236,236,236,255}, {255,255,255,255}, {137,188,255,255} };
        std::vector<Linear> frame(19 * 11);
        for (size_t i = 0; i < frame.size(); ++i) frame[i] = samples[i % std::size(samples)];
        const auto full = renderer.Render(frame.data(), 19, 11, curve);
        for (size_t i = 0; i < full.size(); ++i)
            Check(full[i] == expected[i % std::size(expected)], "wrong mapped color");
        const auto changed = renderer.Render(frame.data(), 19, 11, WgcHdr::MakeProfile(nullptr, true, 1000, 400).curve);
        Check(changed[2][1] > full[2][1], "cached resources must accept new settings");
        const auto crop = renderer.Render(frame.data() + 37, 7, 3, curve);
        Check(std::equal(crop.begin(), crop.end(), full.begin() + 37), "compact readback changed color");
        Check(renderer.Render(frame.data(), 19, 11, curve) == full, "switch back to full frame changed color");
    }
}

int main() try
{
    Profiles();
    Conversion();
    std::cout << "WGC display profiles and WARP FP16 readback passed\n";
    return 0;
}
catch (const winrt::hresult_error& e)
{
    std::cerr << "D3D failure hr=" << e.code().value << '\n';
    return 1;
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
