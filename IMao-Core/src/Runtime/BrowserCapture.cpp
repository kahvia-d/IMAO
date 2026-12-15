#include "UiLanguage.h"
#include "../pch.h"
#include "BrowserCapture.h"
#include "BrowserFrame.h"
#include "BrowserPreview.h"
#include "CaptureStartup.h"
#include "CaptureApartment.h"
#include "../Diagnostics/Diagnostics.h"
#include "../WindowsCapture/BitBltCapture/BitBltCapture.h"
#include "../WindowsCapture/WindowsGraphicsCapture/CaptureSnapshot.h"
#include "../WindowsCapture/ClientCaptureGeometry.h"
#include <charconv>
#include <future>

namespace BrowserCapture {
namespace {
std::uint64_t Decimal(const nlohmann::json& value) {
    const auto text=value.get<std::string>();std::uint64_t parsed=0;
    const auto result=std::from_chars(text.data(),text.data()+text.size(),parsed);
    if(result.ec!=std::errc{} || result.ptr!=text.data()+text.size() || !parsed)
        throw std::invalid_argument(DisplayLanguage::Choose("窗口标识无效，请重新选择窗口", "Invalid window. Select again."));
    return parsed;
}
std::string Base64(const std::vector<unsigned char>& input) {
    constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;output.reserve((input.size()+2)/3*4);
    for(std::size_t i=0;i<input.size();i+=3) {
        const unsigned number=(unsigned(input[i])<<16)|(i+1<input.size()?unsigned(input[i+1])<<8:0)|(i+2<input.size()?input[i+2]:0);
        output.push_back(alphabet[number>>18]);output.push_back(alphabet[(number>>12)&63]);
        output.push_back(i+1<input.size()?alphabet[(number>>6)&63]:'=');output.push_back(i+2<input.size()?alphabet[number&63]:'=');
    }
    return output;
}
}
GameCaptureTarget::Selection Parse(const nlohmann::json& value) {
    if(value.at("version")!=1 || value.at("kind")!="cloudBrowser") throw std::invalid_argument(DisplayLanguage::Choose("不支持的窗口来源", "Unsupported window source"));
    const auto handle=Decimal(value.at("hwnd"));
    if(handle>UINTPTR_MAX) throw std::invalid_argument(DisplayLanguage::Choose("窗口句柄超出范围", "Window handle out of range"));
    GameCaptureTarget::Selection target;
    target.window=reinterpret_cast<HWND>(static_cast<std::uintptr_t>(handle));
    const auto pid=Decimal(value.at("pid"));if(pid>MAXDWORD) throw std::invalid_argument(DisplayLanguage::Choose("进程标识超出范围", "Process ID out of range"));
    target.process=static_cast<DWORD>(pid);target.created=Decimal(value.at("processCreatedAt"));
    if(!GameCaptureTarget::Matches(target) || !GameCaptureTarget::Browser(target.window) ||
        GameCaptureTarget::ProcessCreated(target.process)!=target.created)
        throw std::invalid_argument(DisplayLanguage::Choose("云鸣潮窗口或游戏区域已变化，请重新选择窗口", "Cloud game area changed. Select the window again."));
    std::string error;
    if(!GameCaptureTarget::ResolveBrowserSurface(target,error)) throw std::runtime_error(error);
    return target;
}
nlohmann::json Preview(const nlohmann::json& request, bool preferGraphics) {
    const auto target=Parse(request);
    // Keep capture objects and the worker apartment in the same scope.
    return std::async(std::launch::async,[target,preferGraphics] {
        const auto validate = [&] {
            auto current = target;
            std::string error;
            if (!GameCaptureTarget::ResolveBrowserSurface(current,error) || current.width != target.width ||
                current.height != target.height || current.dpi != target.dpi || !EqualRect(&current.surface,&target.surface))
                throw std::runtime_error(DisplayLanguage::Choose("窗口变化，请刷新预览", "Window changed. Refresh the preview."));
            return true;
        };
        cv::Mat preview;
        bool usedGraphics = false;
        const auto attempt = [&](bool graphics) {
            cv::Mat client;
            std::optional<RECT> content;
            if (graphics) {
                CaptureApartment apartment;
                CaptureSnapshot capture(target.window);
                cv::Mat frame;
                if (!capture.WaitForFirstFrame(frame,std::chrono::milliseconds(2000)) || frame.empty()) return false;
                ClientCapture::Geometry geometry;
                std::string error;
                if (!ClientCapture::Query(target.window,geometry,error)) throw std::runtime_error(error);
                const auto crop = ClientCapture::Resolve(geometry,frame.cols,frame.rows,target.width,target.height,error);
                if (!crop) throw std::runtime_error(error);
                client = frame(cv::Rect(crop->x,crop->y,crop->width,crop->height));
                if (!BrowserFrame::Inspect(client,target,content)) return false;
            } else {
                BitBltCapture capture(target.window);
                if (!BrowserFrame::ReadPrintWindow(capture,target,true,client,content)) return false;
            }
            preview = BrowserFrame::View(client,target.surface);
            if (content) preview = BrowserFrame::View(preview,*content);
            usedGraphics = graphics;
            return true;
        };
        const auto report = [](bool graphics, const std::string& reason) {
            Diagnostics::Record("browser-preview-failed", std::string("capture=") +
                (graphics ? "wgc" : "printwindow") + " " + reason);
        };
        const bool captured = CaptureStartup::Run(preferGraphics,attempt,report,validate);
        validate();
        if (!captured)
            throw std::runtime_error(DisplayLanguage::Choose("未能获取有效游戏画面，请保持云鸣潮标签页可见，等游戏画面出现后刷新重试", "Keep the cloud game tab visible and refresh once the game appears."));
        const auto png = BrowserPreview::Encode(preview);
        Diagnostics::Record("browser-preview-ready", usedGraphics ? "capture=wgc" : "capture=printwindow");
        return nlohmann::json{{"width",preview.cols},{"height",preview.rows},{"png",Base64(png)},
            {"captureMethod",usedGraphics ? "wgc" : "printWindow"},{"fallback",preferGraphics && !usedGraphics}};
    }).get();
}
}
