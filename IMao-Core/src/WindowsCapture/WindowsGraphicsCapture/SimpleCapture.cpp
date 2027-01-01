#include "..\..\pch.h"
#include "..\..\Coordinate\HudLayout.h"
#include "SimpleCapture.h"
#include "../../Runtime/FrameStorageAccounting.h"
#include "../../Runtime/AnchorCapture.h"
#include "..\..\Runtime\StructuredLogger.h"
#include "..\..\Runtime\OverlayPacing.h"
#include <iostream>
#include <vector>
#include <exception>

namespace winrt
{
    using namespace Windows::Foundation;
    using namespace Windows::Foundation::Metadata;
    using namespace Windows::Foundation::Numerics;
    using namespace Windows::Graphics;
    using namespace Windows::Graphics::Capture;
    using namespace Windows::Graphics::DirectX;
    using namespace Windows::Graphics::DirectX::Direct3D11;
    using namespace Windows::System;
    using namespace Windows::UI;
    using namespace Windows::UI::Composition;
}

namespace util
{
    using namespace robmikh::common::uwp;
}

namespace
{
    constexpr int FramePoolBuffers = 2;
}

SimpleCapture::SimpleCapture(
    winrt::IDirect3DDevice const& device,
    std::shared_ptr<DirtyRegionVisualizer> const& dirtyRegionVisualizer,
    winrt::GraphicsCaptureItem const& item, 
    HWND window, bool compositionSurface)
{
    m_item = item;
    m_device = device;
    m_window = window;
    m_lastSize = m_item.Size();
    m_dirtyRegionVisualizer = dirtyRegionVisualizer;

    m_d3dDevice = GetDXGIInterfaceFromObject<ID3D11Device>(m_device);
    m_d3dDevice->GetImmediateContext(m_d3dContext.put());

    RefreshDisplayProfile();
    for (;;)
    {
        try {
            if (compositionSurface || m_dirtyRegionVisualizer)
                m_swapChain = util::CreateDXGISwapChain(m_d3dDevice, static_cast<uint32_t>(m_lastSize.Width),
                    static_cast<uint32_t>(m_lastSize.Height), static_cast<DXGI_FORMAT>(m_pixelFormat), 2);
            // Deliver frames on a worker even when the caller has no dispatcher queue.
            m_framePool = winrt::Direct3D11CaptureFramePool::CreateFreeThreaded(m_device, m_pixelFormat, FramePoolBuffers, m_lastSize);
            m_session = m_framePool.CreateCaptureSession(m_item);
            break;
        } catch (const winrt::hresult_error& error) {
            if (m_pixelFormat != winrt::DirectXPixelFormat::R16G16B16A16Float)
            {
                StructuredLogger::Record("error", "capture", "capture-wgc-session-error",
                    "create-pool-or-session hr=" + std::to_string(error.code().value));
                throw;
            }
            DisableHdr("create-session", error.code());
        }
    }
    m_callbackGate = std::make_shared<CaptureCallbackGate<SimpleCapture>>(this);
    m_frameArrivedToken = m_framePool.FrameArrived(
        [gate = m_callbackGate](winrt::Direct3D11CaptureFramePool const& sender, winrt::IInspectable const& args) {
            gate->Invoke([&](SimpleCapture& capture) { capture.OnFrameArrived(sender, args); });
        });
    ApplyMinUpdateInterval();
}

// Windows Graphics Capture delivers a frame for every frame the game presents. On a 120 Hz game that
// is 120 full-screen GPU readbacks and 120 owned 14.7 MB copies per second, while the fastest
// consumer in this process asks for one every 33 ms. MinUpdateInterval moves that ceiling into the
// capture session, so the frames nobody reads are never copied out of the GPU at all. It is an
// optional property: on a Windows build without it the session keeps its unthrottled behaviour and
// the interval recorded here is what the diagnostics attribute the measured readback rate to.
void SimpleCapture::ApplyMinUpdateInterval()
{
    try
    {
        if (!winrt::ApiInformation::IsPropertyPresent(
            winrt::name_of<winrt::GraphicsCaptureSession>(), L"MinUpdateInterval"))
        {
            m_minUpdateIntervalSupported = false;
            StructuredLogger::Record("info", "capture", "capture-wgc-rate-limit",
                "applied=0 reason=unsupported requestedMs=" +
                std::to_string(OverlayPacing::kCaptureMinUpdateInterval.count() / 1000.0));
            return;
        }
        m_minUpdateIntervalSupported = true;
        SetMinUpdateInterval(OverlayPacing::kCaptureMinUpdateInterval);
    }
    catch (const winrt::hresult_error& error)
    {
        RecordFrameDiagnostic("capture-wgc-rate-limit-error",
            "hr=" + std::to_string(static_cast<long>(error.code().value)));
    }
}

bool SimpleCapture::SetMinUpdateInterval(std::chrono::microseconds interval)
{
    if (interval <= std::chrono::microseconds::zero()) return false;
    std::lock_guard<std::mutex> lock(m_closeMutex);
    if (m_closed.load() || !m_minUpdateIntervalSupported || !m_session) return false;
    if (m_appliedMinUpdateInterval == interval) return true;
    try
    {
        const auto duration = std::chrono::duration_cast<winrt::Windows::Foundation::TimeSpan>(interval);
        m_session.MinUpdateInterval(duration);
        m_appliedMinUpdateInterval = interval;
        StructuredLogger::Record("info", "capture", "capture-wgc-rate-limit",
            "applied=1 intervalMs=" + std::to_string(duration.count() / 10000.0));
        return true;
    }
    catch (const winrt::hresult_error& error)
    {
        RecordFrameDiagnostic("capture-wgc-rate-limit-error",
            "hr=" + std::to_string(static_cast<long>(error.code().value)));
        return false;
    }
}

void SimpleCapture::StartCapture()
{
    CheckClosed();
    m_session.StartCapture();
}

winrt::ICompositionSurface SimpleCapture::CreateSurface(winrt::Compositor const& compositor)
{
    CheckClosed();
    if (!m_swapChain) throw winrt::hresult_illegal_method_call();
    return util::CreateCompositionSurfaceForSwapChain(compositor, m_swapChain.get());
}

void SimpleCapture::VisualizeDirtyRegions(bool value)
{
    CheckClosed();
    if (m_dirtyRegionVisualizer != nullptr) {
        auto expected = !value;
        m_visualizeDirtyRegions.compare_exchange_strong(expected, value);
    }
}

void SimpleCapture::Close() noexcept
{
    // Destruction may run while a free-threaded FrameArrived is copying pixels.
    // Drain it before any COM member is released. Queued delegates retain only
    // the detached gate, so revocation need not synchronously destroy delegates.
    std::scoped_lock closeLock(m_closeMutex);
    {
        // Synchronize close with the sequence predicate to avoid a lost wake.
        std::lock_guard lock(m_frameMutex);
        if (m_closed.exchange(true)) return;
    }
    m_frameCondition.notify_all();
    if (m_callbackGate) m_callbackGate->StopAndWait();
    unsigned closeErrors = 0;
    const auto recordCloseError = [&](const char* step, auto&& detail) noexcept {
        ++closeErrors;
        try {
            StructuredLogger::Record("error", "capture", "capture-wgc-close-error",
                std::string("step=") + step + " " + detail());
        }
        catch (...) { OutputDebugStringA("IMao: capture close failed; diagnostic logging also failed.\n"); }
    };
    const auto closeStep = [&](const char* step, auto&& action) noexcept {
        try { action(); }
        catch (const winrt::hresult_error& error) {
            recordCloseError(step, [&] { return "hr=" + std::to_string(static_cast<long>(error.code().value)); });
        }
        catch (const std::exception& error) {
            recordCloseError(step, [&] { return std::string("what=") + error.what(); });
        }
        catch (...) { recordCloseError(step, [] { return "unknown exception"; }); }
    };
    closeStep("revoke-frame-arrived", [&] { if (m_framePool) m_framePool.FrameArrived(m_frameArrivedToken); });
    closeStep("close-session", [&] { if (m_session) m_session.Close(); });
    closeStep("close-frame-pool", [&] { if (m_framePool) m_framePool.Close(); });
    m_swapChain = nullptr;
    m_hdrConverter = {};
    m_framePool = nullptr;
    m_session = nullptr;
    m_item = nullptr;
    try
    {
        StructuredLogger::Record("info", "capture", "capture-wgc-closed",
            "callbacksDrained=1 closeErrors=" + std::to_string(closeErrors));
    }
    catch (...) { OutputDebugStringA("IMao: capture close diagnostic logging failed.\n"); }
}

bool SimpleCapture::WaitForFirstFrame(cv::Mat& outputFrame, std::chrono::milliseconds timeout,
    std::uint64_t* frameSequence, nlohmann::json* readbackInfo, WgcFrameDelivery* delivery)
{
    // Based on the last sequence this call itself handed out, not on whether a frame is being held:
    // the callback now overwrites one retained buffer, so "not empty" can no longer mean "not seen".
    const std::uint64_t afterSequence = m_deliveredSequence;
    std::unique_lock lock(m_frameMutex);
    if (!m_frameCondition.wait_for(lock, timeout, [this, afterSequence] {
        return m_closed.load() || (m_frameSequence > afterSequence && !m_latestFrame.empty());
    }) || m_latestFrame.empty() || m_frameSequence <= afterSequence) {
        return false;
    }
    DeliverLatestLocked(outputFrame, delivery);
    m_deliveredSequence = m_frameSequence;
    if (frameSequence != nullptr) *frameSequence = m_frameSequence;
    if (readbackInfo != nullptr) *readbackInfo = m_latestReadbackInfo;
    return true;
}

void SimpleCapture::ResizeSwapChain()
{
    // Content size and pixel format must still recreate the frame pool
    // even when direct readback has no composition buffers to resize.
    if (!m_swapChain) return;
    winrt::check_hresult(m_swapChain->ResizeBuffers(2, static_cast<uint32_t>(m_lastSize.Width), static_cast<uint32_t>(m_lastSize.Height),
        static_cast<DXGI_FORMAT>(m_pixelFormat), 0));
}

bool SimpleCapture::TryResizeSwapChain(winrt::Direct3D11CaptureFrame const& frame)
{
    auto const contentSize = frame.ContentSize();
    if ((contentSize.Width != m_lastSize.Width) ||
        (contentSize.Height != m_lastSize.Height))
    {
        // The thing we have been capturing has changed size, resize the swap chain to match.
        m_lastSize = contentSize;
        ResizeSwapChain();
        return true;
    }
    return false;
}

bool SimpleCapture::RefreshDisplayProfile()
{
    // Poll configuration only. No game frame, UI element or transient
    // highlight participates in the exposure calculation.
    m_nextDisplayCheck = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    auto profile = m_displayReader.Read(m_window);
    if (m_profile == profile) return false;
    m_profile = std::move(profile);
    const bool fp16 = m_profile.curve.Enabled();
    StructuredLogger::Record(m_profile.issue.empty() ? "info" : "warning", "capture", "capture-wgc-color",
        std::string("format=") + (fp16 ? "FP16" : "BGRA8") +
        " hdr=" + std::to_string(m_profile.hdr) + " whiteLevel=" + std::to_string(m_profile.whiteLevel) +
        " peakNits=" + std::to_string(m_profile.peakNits) +
        " inverseWhite=" + std::to_string(m_profile.curve.inverseWhite) +
        " shoulder=" + std::to_string(m_profile.curve.shoulder) + " issue=" + m_profile.issue);
    const auto desired = fp16 ? winrt::DirectXPixelFormat::R16G16B16A16Float :
        winrt::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    if (m_pixelFormat == desired) return false;
    m_pixelFormat = desired;
    if (!fp16) m_hdrConverter = {};
    return true;
}

void SimpleCapture::DisableHdr(const char* stage, HRESULT hr)
{
    // Keep the observed profile so a broken device is not retried every
    // two seconds. A different profile or a new session can try FP16 again.
    m_pixelFormat = winrt::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    m_hdrConverter = {};
    StructuredLogger::Record("warning", "capture", "capture-wgc-hdr-fallback",
        std::string("format=BGRA8 stage=") + stage + " hr=" + std::to_string(static_cast<long>(hr)));
}

void SimpleCapture::RecreatePool()
{
    m_recreatePending = true;
    const auto recreate = [&] {
        ResizeSwapChain();
        m_framePool.Recreate(m_device, m_pixelFormat, FramePoolBuffers, m_lastSize);
    };
    try {
        recreate();
    } catch (const winrt::hresult_error& error) {
        if (m_pixelFormat != winrt::DirectXPixelFormat::R16G16B16A16Float) throw;
        DisableHdr("recreate-pool", error.code());
        recreate();
    }
    m_recreatePending = false;
    m_roiVerifyPending.store(true);
}

void SimpleCapture::CopyForReadback(ID3D11Texture2D* source, ID3D11Texture2D* staging, bool partial)
{
    const bool fp16 = m_pixelFormat == winrt::DirectXPixelFormat::R16G16B16A16Float;
    auto destination = staging;
    if (fp16)
    {
        D3D11_TEXTURE2D_DESC desc{};
        staging->GetDesc(&desc);
        try {
            destination = m_hdrConverter.Input(m_d3dDevice.get(), desc.Width, desc.Height);
        } catch (const winrt::hresult_error& error) {
            DisableHdr("converter", error.code());
            m_recreatePending = true;
            throw; // Drop this FP16 frame. Never reinterpret it as BGRA8.
        }
    }
    if (partial)
    {
        for (const auto& slot : m_roiSlots)
        {
            D3D11_BOX region{ slot.x, slot.y, 0, slot.x + slot.width, slot.y + slot.height, 1 };
            m_d3dContext->CopySubresourceRegion(destination, 0, 0, slot.rowOffset, 0, source, 0, &region);
        }
    }
    else m_d3dContext->CopyResource(destination, source);
    if (fp16)
        m_d3dContext->CopyResource(staging, m_hdrConverter.Convert(m_d3dContext.get(), m_profile.curve));
}

// An exception escaping a WinRT frame callback terminates CoreHost; the client then reports a core
// fault with no first frame, and Windows Graphics Capture looked broken instead of failing loudly.
// Every failure stays inside ProcessFrame and is reported as a diagnostic.
void SimpleCapture::OnFrameArrived(winrt::Direct3D11CaptureFramePool const& sender, winrt::IInspectable const&)
{
    try
    {
        ProcessFrame(sender);
    }
    catch (const winrt::hresult_error& error)
    {
        RecordFrameDiagnostic("capture-wgc-hresult", "hr=" + std::to_string(static_cast<long>(error.code().value)));
    }
    catch (const std::exception& error)
    {
        RecordFrameDiagnostic("capture-wgc-error", error.what());
    }
    catch (...)
    {
        RecordFrameDiagnostic("capture-wgc-error", "unknown exception");
    }
}

void SimpleCapture::RecordFrameDiagnostic(const char* message, const std::string& details)
{
    const auto now = std::chrono::steady_clock::now();
    if (m_lastFrameDiagnosticAt != std::chrono::steady_clock::time_point{} && now - m_lastFrameDiagnosticAt < std::chrono::seconds(1)) return;
    m_lastFrameDiagnosticAt = now;
    StructuredLogger::Record("error", "capture", message, details);
}

void SimpleCapture::ProcessFrame(winrt::Direct3D11CaptureFramePool const& sender)
{
    FrameStorage::Scope allocationOrigin(FrameStorage::Origin::CaptureBuffer);
    ++m_framesArrived;
    // Frame accounting is what distinguishes "the capture never delivers" from "we drop every frame".
    const auto frameNow = std::chrono::steady_clock::now();
    if (m_recreatePending || (frameNow >= m_nextDisplayCheck && RefreshDisplayProfile()))
    {
        // The callback itself signals a queued frame in the old format.
        // Recreating without consuming it can leave that frame at the head
        // and stall delivery. Bound the drain even if the game keeps drawing.
        for (int i = 0; i < FramePoolBuffers; ++i)
        {
            auto queued = sender.TryGetNextFrame();
            if (!queued) break;
            queued.Close();
            ++m_framesSkipped;
        }
        RecreatePool();
        return;
    }
    if (m_lastFrameSummaryAt == std::chrono::steady_clock::time_point{} || frameNow - m_lastFrameSummaryAt >= std::chrono::seconds(2))
    {
        m_lastFrameSummaryAt = frameNow;
        StructuredLogger::Record("info", "capture", "capture-wgc-frames",
            "arrived=" + std::to_string(m_framesArrived.load()) + " published=" + std::to_string(m_framesPublished.load()) +
            " callbackTid=" + std::to_string(GetCurrentThreadId()) +
            " skipped=" + std::to_string(m_framesSkipped.load()) + " stagingFailures=" + std::to_string(m_stagingFailures.load()) +
            // How long the callback waited for the frame it published: this is the cost the capture
            // method adds to the frame pool's thread, and what a mode switch is traded against.
            " readbackAvgMs=" + std::to_string(m_readbackCount == 0 ? 0.0 : m_readbackTotalMs / m_readbackCount) +
            " readbackMaxMs=" + std::to_string(m_readbackMaxMs) +
            // The cumulative figures above cannot separate the phases of an A/B: they are session
            // averages. These are the same measurements since the previous summary, which is the window a
            // phase boundary falls in.
            " winReadbackAvgMs=" + std::to_string(m_windowReadbackCount == 0 ? 0.0 : m_windowReadbackTotalMs / m_windowReadbackCount) +
            " winReadbackMaxMs=" + std::to_string(m_windowReadbackMaxMs) +
            // Which readback each frame used, so a phase of an A/B can be read off the log instead of
            // assumed from the switch.
            " roiFrames=" + std::to_string(m_roiFrames.load()) + " fullFrames=" + std::to_string(m_fullFrames.load()) +
            " cpuFrameBytes=" + std::to_string(m_readbackPool.RetainedBytes(m_latestFrame)) +
            " poolSpills=" + std::to_string(m_readbackPool.spills) +
            // Logical texture sizes, not an assertion about GPU/driver residency.
            " stagingLogicalBytes=" + std::to_string(static_cast<uint64_t>(m_stagingWidth) * m_stagingHeight * 4 +
                static_cast<uint64_t>(m_roiStagingWidth) * m_roiStagingHeight * 4));
        m_windowReadbackTotalMs = 0.0; m_windowReadbackMaxMs = 0.0; m_windowReadbackCount = 0;
    }
    auto swapChainResizedToFrame = false;

    {
        auto startTime = std::chrono::high_resolution_clock::now();
        auto frame = sender.TryGetNextFrame();
        if (!frame) return;
        swapChainResizedToFrame = TryResizeSwapChain(frame);

        auto surfaceTexture = GetDXGIInterfaceFromObject<ID3D11Texture2D>(frame.Surface());
        D3D11_TEXTURE2D_DESC actual{};
        surfaceTexture->GetDesc(&actual);
        if (actual.Format != static_cast<DXGI_FORMAT>(m_pixelFormat))
        {
            ++m_framesSkipped;
            RecordFrameDiagnostic("capture-wgc-unexpected-format", "format=" + std::to_string(actual.Format));
            if (m_pixelFormat == winrt::DirectXPixelFormat::R16G16B16A16Float)
            {
                DisableHdr("surface-format", DXGI_ERROR_UNSUPPORTED);
                m_recreatePending = true;
            }
            return;
        }

        // If we have a dirty region visualizer, then we're running on a build
        // of Windows that supports dirty regions.
        bool renderRects = m_dirtyRegionVisualizer && frame.DirtyRegionMode() == winrt::GraphicsCaptureDirtyRegionMode::ReportAndRender;

        // A frame that contains the whole image is read back straight from its surface. Routing it
        // through the swap chain back buffer only added a full-surface copy, and presenting that chain
        // blocked this callback on vblank for a surface nothing consumed.
        winrt::com_ptr<ID3D11Texture2D> backBuffer;
        ID3D11Texture2D* readbackSource = surfaceTexture.get();
        if (renderRects)
        {
            // When the dirty region mode is set to ReportAndRender, only the pixels within
            // the dirty region are valid. To visualize this, we'll clear our render target
            // to opaque black and copy out the dirty regions.
            winrt::check_hresult(m_swapChain->GetBuffer(0, winrt::guid_of<ID3D11Texture2D>(), backBuffer.put_void()));

            // First, let's clear our render target
            winrt::com_ptr<ID3D11RenderTargetView> rtv;
            winrt::check_hresult(m_d3dDevice->CreateRenderTargetView(backBuffer.get(), nullptr, rtv.put()));
            float clearColor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
            m_d3dContext->ClearRenderTargetView(rtv.get(), clearColor);

            D3D11_TEXTURE2D_DESC desc = {};
            surfaceTexture->GetDesc(&desc);
            int textureWidth = static_cast<int>(desc.Width);
            int textureHeight = static_cast<int>(desc.Height);

            // Next, let's copy out each dirty region
            auto dirtyRegion = frame.DirtyRegions();
            for (auto&& dirtyRegion : dirtyRegion)
            {
                // Some of these checks are a bit paranoid. The real thing we need to look out for
                // is when the render target and the source texture differ in size (e.g. during a
                // window resize, where we resize the swap chain before we resize the frame pool).

                if (dirtyRegion.X >= textureWidth || dirtyRegion.Y >= textureHeight)
                {
                    continue;
                }

                int right = dirtyRegion.X + dirtyRegion.Width;
                int bottom = dirtyRegion.Y + dirtyRegion.Height;

                if (right <= 0 || bottom <= 0)
                {
                    continue;
                }

                int left = std::max(dirtyRegion.X, 0);
                int top = std::max(dirtyRegion.Y, 0);
                right = std::min(right, textureWidth);
                bottom = std::min(bottom, textureHeight);

                D3D11_BOX region = {};
                region.left = static_cast<uint32_t>(left);
                region.right = static_cast<uint32_t>(right);
                region.top = static_cast<uint32_t>(top);
                region.bottom = static_cast<uint32_t>(bottom);
                region.back = 1;
                m_d3dContext->CopySubresourceRegion(backBuffer.get(), 0, static_cast<uint32_t>(left), static_cast<uint32_t>(top), 0, surfaceTexture.get(), 0, &region);
            }

            if (m_dirtyRegionVisualizer && m_visualizeDirtyRegions.load())
            {
                m_dirtyRegionVisualizer->Render(backBuffer, frame);
            }
            readbackSource = backBuffer.get();
        }

        const bool roiRequested = m_roiReadback.load() && !renderRects && readbackSource != nullptr;
        if (roiRequested && EnsureRoiStaging(readbackSource))
        {
            D3D11_TEXTURE2D_DESC readbackDesc = {};
            readbackSource->GetDesc(&readbackDesc);
            const int width = static_cast<int>(readbackDesc.Width);
            const int height = static_cast<int>(readbackDesc.Height);

            nlohmann::json readbackInfo = {
                { "partial", true }, { "validRegions", nlohmann::json::array() },
                { "width", width }, { "height", height },
                { "configuredClient", { m_roiSlotsOriginX, m_roiSlotsOriginY,
                    m_roiSlotsLayoutWidth, m_roiSlotsLayoutHeight } }
            };
            for (const auto& slot : m_roiSlots)
                readbackInfo["validRegions"].push_back({ slot.x, slot.y, slot.width, slot.height });

            const auto readbackStart = std::chrono::steady_clock::now();
            CopyForReadback(readbackSource, m_roiStaging.get(), true);
            // Submitted for the same reason as the full copy below: nothing else in this path presents, so
            // a copy left in this context's command buffer never completes.
            m_d3dContext->Flush();

            D3D11_MAPPED_SUBRESOURCE mappedResource{};
            const HRESULT mapped = m_d3dContext->Map(m_roiStaging.get(), 0, D3D11_MAP_READ, 0, &mappedResource);
            if (FAILED(mapped))
            {
                ++m_framesSkipped;
                RecordFrameDiagnostic("capture-wgc-readback-failed", "hr=" + std::to_string(static_cast<long>(mapped)));
            }
            else
            {
                WgcRoiLayout layout;
                cv::Mat scratch;
                try {
                    // The first probed frame also reads the whole client and compares, so the box list
                    // and the offsets it rests on are checked rather than assumed.
                    if (m_roiVerifyPending.exchange(false))
                        VerifyRoiAgainstFullFrame(readbackSource, mappedResource);
                    layout = {{width, height}, m_roiSlots};
                    scratch = m_readbackPool.Acquire(layout.PackedSize());
                    layout.Pack(static_cast<const std::uint8_t*>(mappedResource.pData),
                        mappedResource.RowPitch, scratch);
                }
                catch (...) {
                    m_d3dContext->Unmap(m_roiStaging.get(), 0);
                    throw;
                }
                m_d3dContext->Unmap(m_roiStaging.get(), 0);

                {
                    std::lock_guard<std::mutex> lock(m_frameMutex);
                    using std::swap;
                    swap(m_latestFrame, scratch);
                    m_latestLayout = std::move(layout);
                    m_latestReadbackInfo.swap(readbackInfo);
                    m_frameCapturedAt = std::chrono::steady_clock::now();
                    ++m_frameSequence;
                }
                m_frameCondition.notify_all();
                ++m_framesPublished;
                ++m_roiFrames;
                if (m_framesPublished == 1)
                    StructuredLogger::Record("info", "capture", "capture-wgc-first-frame",
                        "width=" + std::to_string(width) + " height=" + std::to_string(height) + " mode=roi");
                const double readbackMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - readbackStart).count();
                m_readbackTotalMs += readbackMs;
                ++m_readbackCount;
                if (readbackMs > m_readbackMaxMs) m_readbackMaxMs = readbackMs;
                m_windowReadbackTotalMs += readbackMs;
                ++m_windowReadbackCount;
                if (readbackMs > m_windowReadbackMaxMs) m_windowReadbackMaxMs = readbackMs;
            }
        }
        else if (EnsureStaging(readbackSource))
        {
            D3D11_TEXTURE2D_DESC readbackDesc = {};
            readbackSource->GetDesc(&readbackDesc);
            const int width = static_cast<int>(readbackDesc.Width);
            const int height = static_cast<int>(readbackDesc.Height);

            nlohmann::json readbackInfo = {
                { "partial", false }, { "validRegions", { { 0, 0, width, height } } },
                { "width", width }, { "height", height }
            };

            const auto readbackStart = std::chrono::steady_clock::now();
            CopyForReadback(readbackSource, m_stagingTexture.get(), false);
            // Submit the copy now instead of leaving it in this context's command buffer: nothing else
            // in this path presents, so a copy that is never submitted never completes.
            m_d3dContext->Flush();

            // This copy was issued by this very callback, so a non-blocking Map answers
            // DXGI_ERROR_WAS_STILL_DRAWING for it every single time and only the first frame of the
            // session would ever be published (measured: arrived=473 published=1, which left the
            // overlay showing one stale frame). Reading the frame back is therefore not optional; the
            // wait is a few milliseconds on the frame pool's own thread, never on the thread that
            // services input or presents the overlay, and it is measured as readbackMs below.
            D3D11_MAPPED_SUBRESOURCE mappedResource{};
            const HRESULT mapped = m_d3dContext->Map(m_stagingTexture.get(), 0, D3D11_MAP_READ, 0, &mappedResource);
            if (FAILED(mapped))
            {
                ++m_framesSkipped;
                RecordFrameDiagnostic("capture-wgc-readback-failed", "hr=" + std::to_string(static_cast<long>(mapped)));
            }
            else
            {
                {
                    cv::Mat mappedFrame(height, width, CV_8UC4, mappedResource.pData, static_cast<size_t>(mappedResource.RowPitch));
                    // The D3D mapping expires at Unmap. Publish the owned copy as read-only.
                    cv::Mat scratch;
                    try {
                        scratch = m_readbackPool.Acquire(mappedFrame.size());
                        mappedFrame.copyTo(scratch);
                    }
                    catch (...) {
                        m_d3dContext->Unmap(m_stagingTexture.get(), 0);
                        throw;
                    }
                    m_d3dContext->Unmap(m_stagingTexture.get(), 0);

                    // The 14.7 MB copy above must not run under m_frameMutex: the readback waits on the
                    // GPU for tens of milliseconds, and a consumer blocked on that same lock waited the
                    // whole time (measured before this split: captureAvgMs 13.6 and captureMaxMs 71.7
                    // against a readback of about 30 ms). Only the buffer swap and the published
                    // sequence run under the lock, so a consumer sees either the previous frame or the
                    // new one and never a half-written buffer.
                    {
                        std::lock_guard<std::mutex> lock(m_frameMutex);
                        using std::swap;
                        swap(m_latestFrame, scratch);
                        m_latestLayout = {};
                        m_latestReadbackInfo.swap(readbackInfo);
                        m_frameCapturedAt = std::chrono::steady_clock::now();
                        ++m_frameSequence;
                    }
                    m_frameCondition.notify_all();
                    ++m_framesPublished;
                    ++m_fullFrames;
                    if (m_framesPublished == 1)
                        StructuredLogger::Record("info", "capture", "capture-wgc-first-frame",
                            "width=" + std::to_string(width) + " height=" + std::to_string(height) + " mode=full");
                }
                const double readbackMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - readbackStart).count();
                m_readbackTotalMs += readbackMs;
                ++m_readbackCount;
                if (readbackMs > m_readbackMaxMs) m_readbackMaxMs = readbackMs;
                m_windowReadbackTotalMs += readbackMs;
                ++m_windowReadbackCount;
                if (readbackMs > m_windowReadbackMaxMs) m_windowReadbackMaxMs = readbackMs;
            }
        }
        else
        {
            ++m_stagingFailures;
            D3D11_TEXTURE2D_DESC failedDesc = {};
            if (readbackSource != nullptr) readbackSource->GetDesc(&failedDesc);
            RecordFrameDiagnostic("capture-wgc-staging-failed",
                "width=" + std::to_string(failedDesc.Width) + " height=" + std::to_string(failedDesc.Height));
        }
    }

    if (swapChainResizedToFrame)
    {
        m_framePool.Recreate(m_device, m_pixelFormat, FramePoolBuffers, m_lastSize);
    }
}

bool SimpleCapture::EnsureRoiStaging(ID3D11Texture2D* source)
{
    if (source == nullptr) return false;
    D3D11_TEXTURE2D_DESC desc = {};
    source->GetDesc(&desc);
    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) desc.Format = WgcHdr::Converter::OutputFormat;
    if (desc.Width == 0 || desc.Height == 0) return false;

    // The consumer crops the client area out of this texture, so a box is the client-relative
    // rectangle plus that crop's origin. Sizing the boxes from the texture instead moved every
    // top-anchored box on a windowed client - a 2564x1487 texture for a 2560x1440 client is 3% off by
    // the bottom of the minimap - and left the tail of each crop unread.
    std::array<int,4> clientGeometry;
    { std::lock_guard<std::mutex> lock(m_roiClientGeometryMutex); clientGeometry=m_roiClientGeometry; }
    const int clientWidth = clientGeometry[2];
    const int clientHeight = clientGeometry[3];
    const bool haveClientGeometry = clientWidth > 0 && clientHeight > 0;
    const hud::Layout layout = haveClientGeometry
        ? hud::Layout::For(clientWidth, clientHeight)
        : hud::Layout::For(static_cast<double>(desc.Width), static_cast<double>(desc.Height));
    const LONG originX = haveClientGeometry ? std::max<LONG>(0, clientGeometry[0]) : 0;
    const LONG originY = haveClientGeometry ? std::max<LONG>(0, clientGeometry[1]) : 0;

    std::vector<RoiSlot> slots;
    UINT widest = 0, totalRows = 0;
    const auto regions = DirectionHud::Vision::TrackingRegions(layout,
        haveClientGeometry && DirectionHud::Vision::requested.load(std::memory_order_relaxed));
    for (const auto& box : regions)
    {
        if (box.empty()) continue;
        const LONG left = originX + box.x;
        const LONG top = originY + box.y;
        const LONG right = left + box.width;
        const LONG bottom = top + box.height;
        const LONG clampedLeft = std::max<LONG>(0, std::min<LONG>(left, static_cast<LONG>(desc.Width)));
        const LONG clampedTop = std::max<LONG>(0, std::min<LONG>(top, static_cast<LONG>(desc.Height)));
        const LONG clampedRight = std::max<LONG>(clampedLeft, std::min<LONG>(right, static_cast<LONG>(desc.Width)));
        const LONG clampedBottom = std::max<LONG>(clampedTop, std::min<LONG>(bottom, static_cast<LONG>(desc.Height)));
        RoiSlot slot;
        slot.x = static_cast<UINT>(clampedLeft);
        slot.y = static_cast<UINT>(clampedTop);
        slot.width = static_cast<UINT>(clampedRight - clampedLeft);
        slot.height = static_cast<UINT>(clampedBottom - clampedTop);
        slot.rowOffset = totalRows;
        if (slot.width == 0 || slot.height == 0) continue;
        widest = std::max(widest, slot.width);
        totalRows += slot.height;
        slots.push_back(slot);
    }
    if (slots.empty() || widest == 0 || totalRows == 0) return false;

    if (m_roiStaging && m_roiStagingWidth == widest && m_roiStagingHeight == totalRows &&
        m_roiStagingFormat == desc.Format && m_roiSlots == slots &&
        m_roiSlotsClientWidth == clientWidth && m_roiSlotsClientHeight == clientHeight &&
        m_roiSlotsOriginX == static_cast<int>(originX) && m_roiSlotsOriginY == static_cast<int>(originY)) return true;

    m_roiStaging = nullptr;
    m_roiStagingWidth = 0; m_roiStagingHeight = 0; m_roiStagingFormat = DXGI_FORMAT_UNKNOWN;
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Width = widest;
    stagingDesc.Height = totalRows;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    const auto hr = m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, m_roiStaging.put());
    if (FAILED(hr))
    {
        RecordFrameDiagnostic("capture-wgc-roi-fallback", "staging hr=" + std::to_string(hr));
        m_roiStaging = nullptr;
        return false;
    }
    m_roiStagingWidth = widest; m_roiStagingHeight = totalRows; m_roiStagingFormat = desc.Format;
    m_roiSlots = std::move(slots);
    m_roiSlotsClientWidth = clientWidth; m_roiSlotsClientHeight = clientHeight;
    m_roiSlotsOriginX = static_cast<int>(originX); m_roiSlotsOriginY = static_cast<int>(originY);
    m_roiSlotsLayoutWidth = haveClientGeometry ? clientWidth : static_cast<int>(desc.Width);
    m_roiSlotsLayoutHeight = haveClientGeometry ? clientHeight : static_cast<int>(desc.Height);

    return true;
}

void SimpleCapture::VerifyRoiAgainstFullFrame(ID3D11Texture2D* source, const D3D11_MAPPED_SUBRESOURCE& probed)
{
    if (!EnsureStaging(source))
    {
        RecordFrameDiagnostic("capture-roi-verify-failed", "full staging unavailable");
        return;
    }
    CopyForReadback(source, m_stagingTexture.get(), false);
    m_d3dContext->Flush();
    D3D11_MAPPED_SUBRESOURCE whole{};
    const auto hr = m_d3dContext->Map(m_stagingTexture.get(), 0, D3D11_MAP_READ, 0, &whole);
    if (FAILED(hr))
    {
        RecordFrameDiagnostic("capture-roi-verify-failed", "map hr=" + std::to_string(hr));
        return;
    }

    std::uint64_t compared = 0, mismatched = 0;
    int worst = 0;
    std::string firstMismatch;
    for (const auto& slot : m_roiSlots)
    {
        for (UINT row = 0; row < slot.height; ++row)
        {
            const std::uint8_t* expected = static_cast<const std::uint8_t*>(whole.pData) +
                static_cast<std::size_t>(slot.y + row) * whole.RowPitch + static_cast<std::size_t>(slot.x) * 4;
            const std::uint8_t* actual = static_cast<const std::uint8_t*>(probed.pData) +
                static_cast<std::size_t>(slot.rowOffset + row) * probed.RowPitch;
            for (UINT column = 0; column < slot.width * 4; ++column)
            {
                ++compared;
                const int difference = std::abs(static_cast<int>(expected[column]) - static_cast<int>(actual[column]));
                if (difference != 0)
                {
                    ++mismatched;
                    if (difference > worst) worst = difference;
                    if (firstMismatch.empty())
                        firstMismatch = " box=" + std::to_string(slot.x) + "," + std::to_string(slot.y) +
                            " row=" + std::to_string(row) + " col=" + std::to_string(column / 4) +
                            " channel=" + std::to_string(column % 4);
                }
            }
        }
    }
    m_d3dContext->Unmap(m_stagingTexture.get(), 0);
    StructuredLogger::Record("info", "capture", "capture-roi-verify",
        "boxes=" + std::to_string(m_roiSlots.size()) + " bytes=" + std::to_string(compared) +
        " mismatches=" + std::to_string(mismatched) + " maxDiff=" + std::to_string(worst) + firstMismatch);
}

bool SimpleCapture::EnsureStaging(ID3D11Texture2D* source){
    if (source == nullptr) return false;
    D3D11_TEXTURE2D_DESC desc = {};
    source->GetDesc(&desc);
    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) desc.Format = WgcHdr::Converter::OutputFormat;
    if (m_stagingTexture && m_stagingWidth == desc.Width && m_stagingHeight == desc.Height && m_stagingFormat == desc.Format) return true;
    m_stagingTexture = nullptr;
    m_stagingWidth = 0; m_stagingHeight = 0; m_stagingFormat = DXGI_FORMAT_UNKNOWN;
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    if (FAILED(m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, m_stagingTexture.put())))
    {
        m_stagingTexture = nullptr;
        return false;
    }
    m_stagingWidth = desc.Width; m_stagingHeight = desc.Height; m_stagingFormat = desc.Format;
    return true;
}

ImTextureID SimpleCapture::GetImTextureFromMat(const cv::Mat& inputMat)
{
    try {
        if (inputMat.empty())
            return NULL;

        // 确保是 4 通道
        cv::Mat matBGRA;
        if (inputMat.type() == CV_8UC4) {
            matBGRA = inputMat; 
        }
        else if (inputMat.type() == CV_8UC3) {
            cv::cvtColor(inputMat, matBGRA, cv::COLOR_BGR2BGRA); // BGR -> BGRA
        }
        else if (inputMat.type() == CV_8UC1) {
            cv::cvtColor(inputMat, matBGRA, cv::COLOR_GRAY2BGRA);
        }
        else {
            return NULL;
        }

        int width = inputMat.size().width;
        int height = inputMat.size().height;

        std::lock_guard<std::mutex> lock(m_imguiTexMutex);

        // 如果尺寸不匹配，则创建新的纹理 & SRV
        if (!m_imguiTexture || width != m_imguiTexWidth || height != m_imguiTexHeight)
        {
            if (width != m_imguiTexWidth or height != m_imguiTexHeight) {
                isChnageWinSize = true;
            }
            else {
                isChnageWinSize = false;
            }

            m_imguiSRV = nullptr;
            m_imguiTexture = nullptr;

            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(width);
            desc.Height = static_cast<UINT>(height);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            // OpenCV CV_8UC4 is BGRA -> use B8G8R8A8_UNORM
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT; // so we can UpdateSubresource
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = 0;
            desc.MiscFlags = 0;

            D3D11_SUBRESOURCE_DATA initData{};
            initData.pSysMem = matBGRA.data;
            initData.SysMemPitch = static_cast<UINT>(matBGRA.step);

            ID3D11Texture2D* tex = nullptr;
            HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, &initData, &tex);
            if (FAILED(hr) || !tex) {
                return NULL;
            }
            m_imguiTexture.attach(tex); // CreateTexture2D already returns an owned reference.

            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = desc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;
            srvDesc.Texture2D.MostDetailedMip = 0;

            ID3D11ShaderResourceView* srv = nullptr;
            hr = m_d3dDevice->CreateShaderResourceView(m_imguiTexture.get(), &srvDesc, &srv);
            if (FAILED(hr) || !srv) {
                m_imguiTexture = nullptr;
                return NULL;
            }
            m_imguiSRV.attach(srv);

            m_imguiTexWidth = width;
            m_imguiTexHeight = height;
           
        }
        else
        {
            // 尺寸匹配：更新纹理内存
            m_d3dContext->UpdateSubresource(m_imguiTexture.get(), 0, nullptr, matBGRA.data, static_cast<UINT>(matBGRA.step), 0);
            isChnageWinSize = false;
        }

        // ImGui DX11 backend treats ImTextureID as void* 指向 ID3D11ShaderResourceView*
        return reinterpret_cast<ImTextureID>(m_imguiSRV.get());
    }
    catch (const std::exception& e) {
        std::cout << "SimpleCapture::GetImTextureFromMat: " << e.what() << std::endl;
    }
    return ImTextureID{};
}
