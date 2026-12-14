// Link to the production marker store, route service, guide, WIC worker and window.
// The only substitutes are the game context, a private desktop and a temporary LOCALAPPDATA.
#define NOMINMAX
#include "../../IMao-Core/src/CoreHost/Guide/NativeGuide.h"
#include "../../IMao-Core/src/CoreHost/Guide/GuideWindow.h"
#include "../../IMao-Core/src/CoreHost/BackgroundSession.h"
#include "../../IMao-Core/src/ImguiDraw/Items/DrawItemBase.h"
#include "../../IMao-Core/src/Runtime/RuntimeStatus.h"
#include <iostream>
#include <psapi.h>

using Json = nlohmann::json;
static void Check(bool valid, const char* reason) {
    if (!valid) throw std::runtime_error(reason);
}
static SIZE_T Memory() {
    PROCESS_MEMORY_COUNTERS_EX stats{sizeof(stats)};
    Check(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&stats),sizeof(stats)), "memory");
    return stats.PrivateUsage/1024;
}
static void Capture(HWND hwnd, const std::filesystem::path& path) {
    RECT rect{};
    GetClientRect(hwnd,&rect);
    guide::Canvas image(rect.right,rect.bottom);
    SendMessageW(hwnd,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(image.dc),PRF_CLIENT);
    image.Save(path);
}
static void Click(HWND hwnd,int x,int y) {
    RECT rect{};
    GetClientRect(hwnd,&rect);
    const double scale=rect.right/440.;
    auto pos=MAKELPARAM(int(x*scale),int(y*scale));
    SendMessageW(hwnd,WM_LBUTTONDOWN,MK_LBUTTON,pos);
    SendMessageW(hwnd,WM_LBUTTONUP,0,pos);
}
int wmain(int argc, wchar_t** argv) try {
    Check(argc==3 || (argc==4 && std::wstring(argv[3])==L"--check-online"),"assets and scratch directory required");
    const std::filesystem::path out=argv[2], assets=argv[1];
    Check(StructuredLogger::ApplicationDataDirectory()==out/"IMao-WinUI" &&
        !std::filesystem::exists(out/"IMao-WinUI"/"SavedPoints"),"refusing to touch an existing profile");
    auto desk=CreateDesktopW((L"IMao-Guide-"+std::to_wstring(GetCurrentProcessId())).c_str(),
        nullptr,nullptr,0,GENERIC_ALL,nullptr);
    Check(desk && SetThreadDesktop(desk),"private desktop");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ResourceSnapshotContext::Initialize({{"bundled",true},{"baselineRoot",assets.string()},
        {"mapDataRoot",(assets/"KuroMap").string()},{"mapIconRoot",(assets/"KuroMapIcons").string()}});
    DrawItemBase::Initi();
    RuntimeStatus::SetCoreState("running");
    auto owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,1,1,HWND_MESSAGE,nullptr,nullptr,nullptr);
    Check(owner!=nullptr,"owner");
    int updates=0;
    BackgroundSession::MarkerRelay relay;
    BackgroundSession::Requests requests;
    guide::NativeGuide native(owner,[&](const Json& value) { requests.Capture(value); },[] { return Json::object(); });
    DrawItemBase::SetMarkerEventCallback([&](const Json& event) { relay.Publish(event); });
    relay.Switch([&](const Json& event) {
        if (event.at("type")=="markerCompletionChanged") ++updates;
        if (!native.Enqueue(event)) requests.Capture(event);
    });
    auto pump=[&](unsigned ms) {
        const auto until=GetTickCount64()+ms;
        do {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            native.Pump();
            Sleep(5);
        } while (GetTickCount64()<until);
    };
    Json point={{"type","markerSelected"},{"profileId",DrawItemBase::MarkerProfile()},
        {"sceneName","MengshuTianluo"},{"pointId","1554458354592505856"},{"stateId",912},
        {"countryId",1},{"floorId",""},{"level","0"},{"nameId","qzx_03"},{"completed",false}};
    // With the network cancelled, a missing cache must still resolve the same local entry.
    guide::Content uncached(assets/"KuroMap",out/"empty");
    std::stop_source stopped;
    stopped.request_stop();
    auto text=uncached.Resolve(point,false,stopped.get_token(),[](const guide::Detail&) {});
    Check(text.name==L"精密奇藏箱" && !text.description.empty(),"local point lookup");
    Check(!guide::Https("https://kurobbs.com.example.org/image.png",true) &&
          !guide::Https("file:///image.png",false),"image origin");
    ItemDatas chest;
    chest.nameId="qzx_03"; chest.itemId="1554458354592505856"; chest.layer={912,1,"","0"};
    auto open=[&] {
        DrawItemBase::SelectMarker("MengshuTianluo",chest,{0,0});
        pump(100);
        auto value=DrawItemBase::VisibleGuideWindow();
        Check(value.contains("hwnd"),"native window missing");
        return reinterpret_cast<HWND>(value.at("hwnd").get<uint64_t>());
    };
    auto window=[](HWND h) { return reinterpret_cast<guide::Window*>(GetWindowLongPtrW(h,GWLP_USERDATA)); };
    auto warm=Memory();
    auto h=open();
    pump(350);
    auto card=window(h);
    Check(card && card->detail.name==L"精密奇藏箱" && card->detail.pictures.size()==2,"cached gallery");
    std::cout<<"private KiB before="<<warm<<" open="<<Memory()<<std::endl;
    Capture(h,out/"native.bmp");
    Click(h,220,310);
    pump(350);
    Check(card->expanded && DrawItemBase::VisibleGuideWindow().value("picture",false),"enlarge");
    std::cout<<"private KiB expanded="<<Memory()<<std::endl;
    Capture(h,out/"native-large.bmp");
    SendMessageW(h,WM_CLOSE,0,0); pump(60);
    Check(!card->expanded,"back to detail");
    Click(h,272,502); pump(220);
    Check(card->page==1,"next page");
    Capture(h,out/"native-page2.bmp");
    auto delayed=DrawItemBase::VisibleGuideWindow();
    delayed["type"]="markerGuideCompleteRequested";
    h=open();
    native.Enqueue(delayed); pump(80);
    Check(updates==0 && IsWindow(h),"stale event");
    Click(h,210,560); pump(120);
    Check(updates==1 && !IsWindow(h),"store completion and close");
    h=open();
    Check(window(h)->completed,"reopening reads the saved completion from the ledger");
    Click(h,210,560); pump(120);
    Check(updates==2 && IsWindow(h) && !window(h)->completed,"undo completion");
    SendMessageW(h,WM_CLOSE,0,0); pump(100);
    const auto gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    const auto user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
    std::cout<<"private KiB closed="<<Memory()<<std::endl;
    for (int n=0;n<12;n++) {
        h=open();
        SendMessageW(h,WM_CLOSE,0,0); pump(40);
        Check(!IsWindow(h) && DrawItemBase::VisibleGuideWindow().empty(),"orphaned window");
    }
    auto dg=int(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS))-int(gdi);
    auto du=int(GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS))-int(user);
    std::cout<<"private KiB closed12="<<Memory()<<" GDI delta="<<dg<<" USER delta="<<du<<std::endl;
    Check(dg<=1 && du<=1 && WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT,
        "repeated openings leaked handles or woke shell");
    const Json shortcut={{"type","markerGuideShortcut"},{"profileId","one"}};
    Json target={{"profileId","one"},{"navigationStatus","paused"},{"selection",nullptr}};
    Check(guide::CanReportEmptyRoute(target,shortcut),"empty route after verified nearby miss");
    target["selection"]=point;
    Check(guide::CanReportEmptyRoute(target,shortcut),"paused target cannot open a guide");
    for (auto status : {"waitingForLocation","navigating","unknown"}) {
        target["navigationStatus"]=status;
        Check(!guide::CanReportEmptyRoute(target,shortcut),"never mask live or unrecognized navigation");
    }
    target["navigationStatus"]="finished"; target["selection"]=nullptr;
    Check(guide::CanReportEmptyRoute(target,shortcut),"finished empty route");
    target["profileId"]="two";
    Check(!guide::CanReportEmptyRoute(target,shortcut) && !guide::CanReportEmptyRoute(Json::object(),shortcut),
        "stale notebook and failed lookups must not produce a route notice");
    DrawItemBase::NotifyNearby("完成范围内没有符合当前筛选的未完成点位。","complete-empty");
    pump(40);
    Check(WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT && requests.Take().empty(),
        "diagnostic notice must not wake the shell or replay later");
    relay.Publish({{"type","markerCandidates"},{"intent","guide"},{"total",2}});
    Check(WaitForSingleObject(requests.wake.get(),0)==WAIT_OBJECT_0 && requests.Take().size()==1,"multiple choices");
    h=open();
    native.Suspend(true);
    Check(!IsWindow(h) && !native.Enqueue(point),"shell handoff");
    native.Suspend(false);
    h=open();
    RuntimeStatus::SetCoreState("stopped"); pump(50);
    Check(!IsWindow(h),"stop exploration");
    auto offline=[](const guide::Address&,std::stop_token,const std::string&,int)->std::string {
        throw std::runtime_error("simulated transport failure");
    };
    guide::Content stale(assets/"KuroMap",out/"IMao-WinUI"/"GuideCache",offline);
    auto copy=stale.Resolve(point,true,{},[](const auto&){});
    Check(copy.name==text.name && copy.pictures.size()==2 && copy.status.find(L"缓存")!=std::wstring::npos,
        "offline refresh must retain the gallery");
    guide::Content cold(assets/"KuroMap",out/"empty",offline);
    copy=cold.Resolve(point,false,{},[](const auto&){});
    Check(copy.description==text.description && copy.status.find(L"本地")!=std::wstring::npos,
        "offline first opening must show the local instructions");
    if (argc==4) {
        // An explicit online smoke reads only the public JSON (2 MiB limit). Do
        // not make any new photo requests or write back to the real cache.
        guide::Content online(assets/"KuroMap",out/"IMao-WinUI"/"GuideCache");
        bool cached=false;
        auto detail=online.Resolve(point,true,{},[&](const guide::Detail& item) {
            cached=item.name==text.name && item.pictures.size()==2;
        });
        Check(cached && detail.name==text.name && !detail.pictures.empty(),"refresh lost cached content");
        std::cout<<"refresh="<<(detail.status==L"攻略来源：库街区"?"online":"cached-fallback")<<std::endl;
    }
    DrawItemBase::Shutdown();
    DestroyWindow(owner);
    std::cout<<"PASS cached guide, gallery, stale selection, completion, undo, reopen, handoff, stop"<<std::endl;
    return 0;
} catch (const std::exception& error) {
    std::cerr<<"FAILED "<<error.what()<<std::endl;
    return 1;
}
