#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "WgcHdr.h"
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <cmath>
#include <vector>

namespace
{
    using Microsoft::WRL::ComPtr;
    constexpr float Knee = 0.6f;

    // Match the DXGI output to its DisplayConfig target, never to the first
    // active path or the primary monitor. Clones can have different whites.
    UINT ReadWhite(const DXGI_OUTPUT_DESC1& output, LUID adapter)
    {
        UINT32 pathCount = 0, modeCount = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
            return 0;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
            return 0;
        UINT white = 0;
        for (UINT32 i = 0; i < pathCount; ++i)
        {
            const auto& source = paths[i].sourceInfo;
            if (source.adapterId.HighPart != adapter.HighPart || source.adapterId.LowPart != adapter.LowPart)
                continue;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), source.adapterId, source.id };
            if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
                lstrcmpiW(name.viewGdiDeviceName, output.DeviceName) != 0) continue;
            const auto& target = paths[i].targetInfo;
            DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
            level.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level), target.adapterId, target.id };
            if (DisplayConfigGetDeviceInfo(&level.header) != ERROR_SUCCESS || !level.SDRWhiteLevel ||
                (white && white != level.SDRWhiteLevel)) return 0;
            white = level.SDRWhiteLevel;
        }
        return white;
    }

    // Scale all channels equally, preserving hue even for lights above the
    // reported display peak. The sRGB transfer happens exactly once.
    constexpr char Shader[] = R"(
        Texture2D<float4> linearFrame : register(t0);
        RWTexture2D<unorm float4> bytes : register(u0);
        cbuffer Parameters : register(b0) { float inverseWhite, shoulder, knee, reservedValue; }
        [numthreads(8,8,1)]
        void main(uint3 id : SV_DispatchThreadID)
        {
            uint w,h;
            bytes.GetDimensions(w,h);
            if (id.x >= w || id.y >= h) return;
            float3 rgb = max(linearFrame.Load(int3(id.xy,0)).rgb, 0) * inverseWhite;
            float v = max(max(rgb.r,rgb.g),rgb.b);
            float u = max(v - knee, 0);
            float mapped = min(1, knee + u / (1 + shoulder * u));
            rgb *= min(1, mapped / max(v, knee));
            float3 srgb = rgb <= 0.0031308 ? 12.92 * rgb : 1.055 * pow(rgb, 1.0 / 2.4) - 0.055;
            // Quantize explicitly. Leaving rounding to the UNORM store can
            // move a channel by one code and change weak SURF matches.
            bytes[id.xy] = float4(round(saturate(srgb.bgr) * 255.0) / 255.0, 1);
        }
    )";
}

namespace WgcHdr
{
    Profile MakeProfile(HMONITOR monitor, bool hdr, UINT whiteLevel, float peakNits)
    {
        Profile result;
        result.monitor = monitor;
        result.hdr = hdr;
        if (!hdr) return result;
        // Windows SDRWhiteLevel is in thousandths of an 80 nit white.
        result.whiteLevel = whiteLevel >= 1000 && whiteLevel <= 125000 ? whiteLevel : 0;
        result.peakNits = std::isfinite(peakNits) && peakNits >= 80 && peakNits <= 10000 ? peakNits : 0;
        const float white = result.whiteLevel / 1000.0f;
        const float peak = result.peakNits / 80.0f;
        if (white == 0)
        {
            result.issue = peak > 0 ? "white-unavailable-use-peak" : "no-usable-luminance";
            if (peak > 0) result.curve.inverseWhite = 1 / peak;
            return result;
        }
        result.curve.inverseWhite = 1 / white;
        if (peak > white)
        {
            // Above the knee, y = knee + x/(1 + shoulder*x), x = v - knee.
            // Match slope 1 at the knee and pass through (peak/white, 1).
            result.curve.shoulder = 1 / (1 - Knee) - 1 / (peak / white - Knee);
        }
        else if (peak < white) result.issue = "peak-unusable-use-white";
        return result;
    }

    Profile DisplayReader::Read(HWND window)
    {
        const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
        Profile unavailable;
        unavailable.monitor = monitor;
        unavailable.issue = "output-unavailable";
        if (!monitor) return unavailable;
        if (!m_factory || !m_factory->IsCurrent())
        {
            m_factory.Reset();
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&m_factory)))) return unavailable;
        }
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; SUCCEEDED(m_factory->EnumAdapters1(i, &adapter)); ++i)
        {
            ComPtr<IDXGIOutput> output;
            for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, &output)); ++j)
            {
                ComPtr<IDXGIOutput6> output6;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output.As(&output6)) || FAILED(output6->GetDesc1(&desc)) ||
                    !desc.AttachedToDesktop || desc.Monitor != monitor) continue;
                const bool hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                DXGI_ADAPTER_DESC1 gpu{};
                const UINT white = hdr && SUCCEEDED(adapter->GetDesc1(&gpu)) ? ReadWhite(desc, gpu.AdapterLuid) : 0;
                if (!m_factory->IsCurrent() || monitor != MonitorFromWindow(window, MONITOR_DEFAULTTONULL))
                    return unavailable;
                return MakeProfile(monitor, hdr, white, desc.MaxLuminance);
            }
        }
        return unavailable;
    }

    ID3D11Texture2D* Converter::Input(ID3D11Device* device, UINT width, UINT height)
    {
        if (!m_shader)
        {
            ComPtr<ID3DBlob> code;
            winrt::check_hresult(D3DCompile(Shader, sizeof(Shader) - 1, "WgcHdr", nullptr, nullptr,
                "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr));
            D3D11_BUFFER_DESC buffer{};
            buffer.ByteWidth = 16;
            buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            winrt::check_hresult(device->CreateBuffer(&buffer, nullptr, &m_constants));
            winrt::check_hresult(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_shader));
        }
        if (m_width == width && m_height == height && m_input) return m_input.Get();

        m_width = m_height = 0;
        m_srv.Reset();
        m_uav.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, &m_input));
        winrt::check_hresult(device->CreateShaderResourceView(m_input.Get(), nullptr, &m_srv));
        desc.Format = OutputFormat;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, &m_output));
        winrt::check_hresult(device->CreateUnorderedAccessView(m_output.Get(), nullptr, &m_uav));
        m_width = width;
        m_height = height;
        return m_input.Get();
    }

    ID3D11Texture2D* Converter::Convert(ID3D11DeviceContext* context, Curve curve)
    {
        if (!curve.Enabled() || !m_width || !m_height) throw winrt::hresult_invalid_argument();
        if (curve != m_uploadedCurve)
        {
            const float parameters[] = { curve.inverseWhite, curve.shoulder, Knee, 0 };
            context->UpdateSubresource(m_constants.Get(), 0, nullptr, parameters, 0, 0);
            m_uploadedCurve = curve;
        }
        context->CSSetShader(m_shader.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, m_constants.GetAddressOf());
        context->CSSetShaderResources(0, 1, m_srv.GetAddressOf());
        context->CSSetUnorderedAccessViews(0, 1, m_uav.GetAddressOf(), nullptr);
        context->Dispatch((m_width + 7) / 8, (m_height + 7) / 8, 1);
        ID3D11ShaderResourceView* noInput = nullptr;
        ID3D11UnorderedAccessView* noOutput = nullptr;
        ID3D11Buffer* noBuffer = nullptr;
        context->CSSetShaderResources(0, 1, &noInput);
        context->CSSetUnorderedAccessViews(0, 1, &noOutput, nullptr);
        context->CSSetConstantBuffers(0, 1, &noBuffer);
        context->CSSetShader(nullptr, nullptr, 0);
        return m_output.Get();
    }
}
