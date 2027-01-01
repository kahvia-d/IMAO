#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <string>

namespace WgcHdr
{
    // WGC FP16 is already linear scRGB. One unit is 80 nits, including on
    // systems with a different white level selected for SDR content.
    struct Curve
    {
        float inverseWhite = 0;
        float shoulder = 0;
        bool Enabled() const { return inverseWhite > 0; }
        bool operator==(const Curve&) const = default;
    };

    struct Profile
    {
        HMONITOR monitor = nullptr;
        bool hdr = false;
        UINT whiteLevel = 0;
        float peakNits = 0;
        Curve curve;
        std::string issue;
        bool operator==(const Profile&) const = default;
    };

    Profile MakeProfile(HMONITOR monitor, bool hdr, UINT whiteLevel, float peakNits);

    class DisplayReader
    {
    public:
        Profile Read(HWND window);
    private:
        Microsoft::WRL::ComPtr<IDXGIFactory1> m_factory;
    };

    // The capture device is dedicated to this session. Both full frames and
    // stacked crops are copied to Input(), then one dispatch converts the
    // rectangle before any readback. No CPU access to linear FP16 pixels.
    class Converter
    {
    public:
        // R8 UAV stores B,G,R,A in byte order for the existing CV_8UC4 consumer.
        static constexpr DXGI_FORMAT OutputFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        ID3D11Texture2D* Input(ID3D11Device* device, UINT width, UINT height);
        ID3D11Texture2D* Convert(ID3D11DeviceContext* context, Curve curve);
    private:
        UINT m_width = 0, m_height = 0;
        Curve m_uploadedCurve;
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_shader;
        Microsoft::WRL::ComPtr<ID3D11Buffer> m_constants;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> m_input, m_output;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_uav;
    };
}
