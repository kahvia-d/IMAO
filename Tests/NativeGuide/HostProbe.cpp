// Link to the production marker store, route service, guide, WIC worker and window.
// The only substitutes are the game context, a private desktop and a temporary LOCALAPPDATA.
#define NOMINMAX
#include "../../IMao-Core/src/CoreHost/Guide/NativeGuide.h"
#include "../../IMao-Core/src/CoreHost/Guide/GuideWindow.h"
#include "../../IMao-Core/src/CoreHost/BackgroundSession.h"
#include "../../IMao-Core/src/ImguiDraw/Items/DrawItemBase.h"
#include "../../IMao-Core/src/Runtime/RuntimeStatus.h"
#include "../../IMao-Core/src/Runtime/GamepadContext.h"
#include "../../IMao-Core/src/Runtime/DisplayLanguage.h"
#include <iostream>
#include <psapi.h>
#include <imm.h>
#pragma comment(lib,"imm32.lib")
#include "../../IMao-Core/src/CoreHost/Guide/GameChoices.h"

using Json = nlohmann::json;
void CheckMapInput(HWND reader);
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
    // This private desktop has no input-method service. Do not start its text
    // monitor on the probe thread when a gallery window receives focus.
    ImmDisableIME(0);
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
    if (DisplayLanguage::English()) {
        Check(ResourceSnapshotContext::ExecutableDirectory()==out && out.filename()=="english","isolated English fixture");
        auto pack=out/"Languages"/"en-US";
        guide::WriteFileAtomic(pack/"terms.json",Json{{"精密奇藏箱","Premium Supply Chest"}}.dump());
        guide::WriteFileAtomic(pack/"guides.json",Json{{guide::HashName("可直接采集").substr(0,64),"Collect it directly."}}.dump());
        Json response={{"data",{{"id",point["pointId"]},{"stateId",912},{"name","精密奇藏箱"},
            {"content",{{"description","可直接采集"}}}}}};
        auto cache=out/"IMao-WinUI"/"GuideCache"/"details"/"912-1554458354592505856.json";
        auto openEnglish=[&] {
            guide::WriteFileAtomic(cache,Json{{"savedAt",guide::NowUtc()},{"response",response}}.dump());
            native.Enqueue(point); pump(250);
            auto h=reinterpret_cast<HWND>(DrawItemBase::VisibleGuideWindow().value("hwnd",uint64_t{}));
            auto card=reinterpret_cast<guide::Window*>(GetWindowLongPtrW(h,GWLP_USERDATA));
            Check(card && !card->loading,"English card ready");
            return card;
        };
        auto card=openEnglish();
        Check(card->DisplayedName()==L"Premium Supply Chest" && card->DisplayedText()==L"Collect it directly.",
            "display translated official text");
        Capture(card->hwnd,out/"translated.bmp");
        Click(card->hwnd,160,103); pump(50);
        Check(card->DisplayedName()==L"精密奇藏箱" && card->DisplayedText()==L"可直接采集",
            "one click restores the original text");
        Click(card->hwnd,160,103); pump(50);
        Check(card->DisplayedText()==L"Collect it directly.","one click returns to English");
        response["data"]["content"]["description"]="攻略已更新";
        card=openEnglish();
        Check(card->DisplayedText()==L"攻略已更新" && card->detail.metadata.find(L"Original Chinese")!=std::wstring::npos,
            "a changed source can never inherit a stale translation");
        auto custom=point;
        custom["stopKind"]="free"; custom["localName"]="精密奇藏箱";
        guide::Content content(assets/"KuroMap",out/"local");
        auto free=content.Resolve(custom,false,{},[](const guide::Detail&){});
        Check(free.name==L"精密奇藏箱" && free.status==L"Custom point","custom point names remain verbatim");
        guide::GameChoices choices({{"action","OpenAssistant"},{"profileId","local"}},71,{},GetActiveWindow);
        Json route={{"accepted",true},{"data",{{"profileId","local"},{"active",{{"name","精密奇藏箱"}}},
            {"navigationStatus","paused"},{"currentTarget",{{"name","精密奇藏箱"}}}}}};
        Check(choices.BeginMenu(route) && choices.window.title==L"Route actions" &&
            choices.window.notice.starts_with(L"精密奇藏箱") && choices.window.rows[1].meta==L"Premium Supply Chest",
            "English route actions preserve custom names and localize official targets");
        native.Suspend(true);
        DrawItemBase::Shutdown();
        DestroyWindow(owner);
        std::cout<<"PASS English guide, original toggle, changed source, custom names and route menu"<<std::endl;
        return 0;
    }
    // With the network cancelled, a missing cache must still resolve the same local entry.
    guide::Content uncached(assets/"KuroMap",out/"empty");
    std::stop_source stopped;
    stopped.request_stop();
    auto text=uncached.Resolve(point,false,stopped.get_token(),[](const guide::Detail&) {});
    Check(text.name==L"精密奇藏箱" && !text.description.empty(),"local point lookup");
    Check(!guide::Https("https://kurobbs.com.example.org/image.png",true) &&
          !guide::Https("file:///image.png",false),"image origin");
    const std::string image="https://prod-alicdn-community.kurobbs.com/forum/test.JPEG";
    const std::string transform="?x-oss-process=image/resize,w_640/quality,q_80/format,webp";
    Check(guide::PreviewUrl(image)==image+transform && guide::PreviewUrl(image+"?sig=123").empty() &&
        guide::PreviewUrl(image+"#x").empty() && guide::PreviewUrl(image+".gif").empty() &&
        guide::PreviewUrl("https://static.kurobbs.com/file.jpg").empty(),"public CDN transform eligibility");
    static std::vector<std::string> requestsMade;
    guide::Content thumbnails(assets/"KuroMap",out/"preview",[](const guide::Address& address,std::stop_token,
        const std::string&,int) {
        requestsMade.push_back(address.path);
        if (address.preview && address.path.starts_with("/offline")) throw std::runtime_error("offline");
        if (address.preview && !address.path.starts_with("/wrong")) return std::string("RIFF....WEBP....");
        return std::string("\xff\xd8\xff............");
    });
    const auto thumb=thumbnails.Preview(image,{});
    Check(thumb.preview && requestsMade==std::vector<std::string>{"/forum/test.JPEG"+transform},
        "no eager original on a preview hit");
    const auto original=thumbnails.Image(image,{});
    Check(original!=thumb.file && thumbnails.Preview(image,{}).file==original && requestsMade.size()==2,
        "preview and full resolution have separate cache entries and prefer an existing original");
    for (const std::string file:{"offline","wrong"}) {
        const auto url="https://prod-alicdn-community.kurobbs.com/"+file+".png";
        const auto recovered=thumbnails.Preview(url,{});
        Check(!recovered.preview && requestsMade.back()=="/"+file+".png","network and format fallback");
    }
    requestsMade.clear();
    thumbnails.Prefetch(image+"?signed",{});
    thumbnails.Prefetch(image+".jpg",{});
    Check(requestsMade.size()==1 && requestsMade[0].ends_with(transform),"only preview URLs are prefetched");
    {
        // An incomplete RIFF file passes the signature check but cannot decode.
        // Use the fixture's local PNG/JPEG in place of a network full-resolution response.
        guide::Window viewer;
        int originals=0;
        const auto first=std::filesystem::directory_iterator(out/"IMao-WinUI"/"GuideCache"/"images")->path();
        viewer.action=[&](guide::Action action) {
            if (action==guide::Action::Original) { ++originals; viewer.ShowPhoto(first); }
        };
        auto waitForDecode=[&] {
            const auto until=GetTickCount64()+5000;
            while (!viewer.HasPreview() && !viewer.failed && GetTickCount64()<until) pump(15);
            if (!viewer.HasPreview()) std::cerr<<"WIC original requests="<<originals<<" window error="<<viewer.failed<<std::endl;
        };
        viewer.ShowPhoto(thumb.file,true);
        waitForDecode();
        Check(viewer.HasPreview() && originals==1,"failed WIC preview decode retries the original exactly once");
        viewer.ClearPhoto();
        viewer.ShowPhoto(first,true);
        waitForDecode();
        Check(viewer.HasPreview() && originals==1,"a decoded preview never eagerly loads the original");
        viewer.action=[&](guide::Action action) {
            if (action==guide::Action::Original) {
                Check(!viewer.DisplayedPhoto(),"no blurry placeholder while waiting for the original");
                ++originals;
                viewer.ShowPhoto({});
            }
        };
        Check(viewer.Expand(true) && originals==2 && viewer.HasPreview(),"failed enlargement retains the preview");
        Check(bool(viewer.DisplayedPhoto()),"failed enlargement displays the retained preview");
        viewer.ClearPhoto();
        Check(!viewer.DisplayedPhoto(),"a different page never inherits a failed page's preview");
    }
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
    CheckMapInput(h);
    pump(60);
    Check(IsWindowVisible(h),"temporary map loss leaves the guide readable");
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
    auto staleClear=delayed;
    staleClear["type"]="markerSelectionCleared";
    staleClear["reason"]="map-blank";
    native.Enqueue(staleClear);
    native.Enqueue({{"type","markerSelectionCleared"}});
    pump(60);
    Check(IsWindowVisible(h),"an unbound or late clear cannot close a reopened guide");
    native.Enqueue(delayed); pump(80);
    Check(updates==0 && IsWindow(h),"stale event");
    Click(h,210,560); pump(120);
    Check(updates==1 && !IsWindow(h),"store completion and close");
    h=open();
    Check(window(h)->completed,"reopening reads the saved completion from the ledger");
    Click(h,210,560); pump(120);
    Check(updates==2 && IsWindow(h) && !window(h)->completed,"undo completion");
    auto explicitClear=DrawItemBase::VisibleGuideWindow();
    explicitClear["type"]="markerSelectionCleared";
    explicitClear["reason"]="map-blank";
    native.Enqueue(explicitClear); pump(80);
    Check(!IsWindow(h),"current map dismissal still closes the guide");
    h=open();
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
    Check(native.Enqueue({{"type","markerGuideShortcut"},{"profileId",DrawItemBase::MarkerProfile()}}),
        "guide shortcut during localization");
    pump(50);
    Check(WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT && requests.Take().empty() &&
        DrawItemBase::VisibleGuideWindow().empty(),"an unavailable fix must not invoke WinUI or open a route");
    // Synthetic window and cursor feed on an isolated desktop. All other
    // registration, lookup guards, gallery and dispatch paths are production.
    auto game=CreateWindowExW(0,L"STATIC",L"Map",WS_POPUP|WS_VISIBLE,20,20,1280,720,nullptr,nullptr,nullptr,nullptr);
    SetActiveWindow(game);
    Check(game && GetActiveWindow()==game,"private game foreground");
    {
        guide::Canvas sample(44,44);
        sample.Box({0,0,44,44},RGB(0,0,0));
        IntersectClipRect(sample.dc,0,0,44,30);
        sample.Box({2,2,42,42},RGB(255,255,255),12);
        // GetPixel outside an active clip returns CLR_INVALID.
        SelectClipRgn(sample.dc,nullptr);
        int transitions=0;
        for (int y=2;y<14;++y) for (int x=2;x<14;++x) {
            auto v=GetRValue(GetPixel(sample.dc,x,y));
            transitions+=v>0 && v<255;
        }
        Check(transitions>=10 && GetPixel(sample.dc,21,14)==RGB(255,255,255) &&
            GetPixel(sample.dc,36,40)==RGB(0,0,0),"fractional corners respect scroll clipping");
    }
    const auto gameId=reinterpret_cast<uintptr_t>(game);
    Json context={{"gameHwnd",gameId},{"bigMap",true},{"available",true},{"profileId",DrawItemBase::MarkerProfile()},
        {"contextGeneration",12}};
    // Older payloads filled localName even for catalog points.
    point["stopKind"]="catalog";
    point["localName"]="自由点 · 数字";
    int queries=0, resolves=0;
    bool ringMoved=false;
    auto ring=[&](const Json& request) -> Json {
        if (request.at("type")=="resolve") {
            ++resolves;
            Check(request.at("cursorRevision")==19 && request.at("assistantHwnd")==reinterpret_cast<uintptr_t>(GetActiveWindow()),
                "ring binding");
            if (ringMoved) throw std::runtime_error("ring moved");
            return {{"accepted",true},{"data",{{"selection",point}}}};
        }
        ++queries;
        auto other=point; other["pointId"]="789"; other["stopKind"]="free"; other["routeId"]="route";
        other["localName"]="风鸣遗迹 · 补给";
        return {{"accepted",true},{"data",{{"profileId",context.at("profileId")},{"contextGeneration",12},
            {"cursorAvailable",queries>1},{"cursorRevision",19},{"cursorMessage","定位尚未确认"},
            {"cursorCandidates",queries>1?Json::array({point}):Json::array()},{"nearbyAvailable",true},
            {"candidates",Json::array({point,other})},{"routeTarget",point},{"routeId","route"}}}};
    };
    static HWND delayedGame=nullptr;
    static bool rejectReturn=false;
    static ULONGLONG deliverAt=0;
    guide::NativeGuide map(owner,[&](const Json& value){ requests.Capture(value); },[&]{return context;},ring,
        {GetActiveWindow,[](HWND h)->BOOL {
            if (delayedGame && h==delayedGame) {
                if (rejectReturn) return FALSE;
                if (!deliverAt) deliverAt=GetTickCount64()+55;
                return TRUE;
            }
            SetActiveWindow(h); return GetActiveWindow()==h;
        }});
    auto tick=[&](unsigned ms) {
        const auto until=GetTickCount64()+ms;
        do {
            pump(5);
            if (deliverAt && GetTickCount64()>=deliverAt) {
                SetActiveWindow(delayedGame);
                deliverAt=0;
            }
            map.Pump();
        } while (GetTickCount64()<until);
    };
    auto input=[&](const char* action) {
        auto session=context; map.AppendPadContext(session);
        return Json{{"type","serviceGuide"},{"token",session.at("nativeGuide").at("token")},{"gameHwnd",gameId},
            {"profileId",context.at("profileId")},{"action",action}};
    };
    auto show=context;
    show["type"]="serviceOpen"; show["action"]="OpenAssistant";
    Check(map.Enqueue(show),"accept native RB"); tick(200);
    auto menu=GetActiveWindow();
    auto choices=reinterpret_cast<guide::ChoiceWindow*>(GetWindowLongPtrW(menu,GWLP_USERDATA));
    Check(menu!=game && choices && queries==2 && choices->rows.size()==2,"fresh retry and deduplicated list");
    Capture(menu,out/"assistant.bmp");
    Check(choices->rows[0].label==L"精密奇藏箱" && choices->rows[1].label==L"风鸣遗迹 · 补给",
        "ignore stale catalog localName while preserving a real free point");
    Check(choices->rows[0].meta.find(L"505856")!=std::wstring::npos,"six digit suffix");
    Check(choices->supplement.find(L"开图前")!=std::wstring::npos,"explain independent nearby list");
    auto layout=[&](bool ps) {
        Check(map.Enqueue({{"type","servicePadLayout"},{"playStation",ps}}),"dispatch layout");
        tick(32);
    };
    layout(true);
    Check(choices->padLabels.Format(choices->hint).find(L"× 查看攻略")!=std::wstring::npos &&
        choices->padLabels.Format(L"LB+X LS RT A2") == L"L1+□ L3 R2 A2","PlayStation labels and boundaries");
    Capture(menu,out/"assistant-ps.bmp");
    auto accept=input("Accept");
    ringMoved=true;
    map.Enqueue(accept); tick(30);
    Check(resolves==1 && GetActiveWindow()==menu,"reject moved ring");
    ringMoved=false;
    map.Enqueue(accept); tick(25);
    Check(resolves==1,"reject previous token");
    map.Enqueue(input("Accept")); tick(180);
    auto detailWindow=GetActiveWindow();
    Check(resolves==2 && detailWindow!=menu && detailWindow!=game && window(detailWindow)->assistant,"assistant into gallery");
    Check(window(detailWindow)->padLabels.playStation,"detail inherits controller layout");
    Capture(detailWindow,out/"detail-ps.bmp");
    map.Enqueue(input("OpenRouteMenu")); tick(45);
    Check(GetActiveWindow()==detailWindow && window(detailWindow)->detail.status==L"当前没有活动路线。",
        "no route leaves assistant detail open");
    layout(false);
    Check(!window(detailWindow)->padLabels.playStation && !choices->padLabels.playStation,"live controller change");
    map.Enqueue(input("Back")); tick(65);
    Check(GetActiveWindow()==menu && !IsWindow(detailWindow),"back to list");
    RECT menuArea{};
    GetClientRect(menu,&menuArea);
    auto clickButton=[&](int x) {
        auto scale=menuArea.right/430.;
        auto pos=MAKELPARAM(int(x*scale),menuArea.bottom-int(80*scale));
        SendMessageW(menu,WM_LBUTTONDOWN,MK_LBUTTON,pos);
        SendMessageW(menu,WM_LBUTTONUP,0,pos);
        tick(45);
    };
    clickButton(192);
    Check(GetActiveWindow()==menu && choices->notice==L"当前没有活动路线。","mouse route operation");
    map.Enqueue(input("Back")); tick(45);
    Check(GetActiveWindow()==game && !IsWindow(menu),"back to game");
    map.Enqueue(show); tick(45);
    context["contextGeneration"]=13; tick(50);
    Check(GetActiveWindow()==game && DrawItemBase::VisibleGuideWindow().empty(),"map change dismisses assistant");
    Check(WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT,"normal list events must not wake WinUI");
    auto another=point;
    another["pointId"]="1409980210964264704";
    another["nameId"]="sx";
    auto choicesBefore=queries;
    Json published;
    relay.Switch([&](const Json& event) { if (event.at("type")=="markerCandidates") published=event; });
    DrawItemBase::PublishMarkerCandidates(DrawItemBase::MarkerProfile(),"MengshuTianluo",Json::array({point,another}));
    Check(map.Enqueue(published),"local multi-point entry");
    tick(40);
    const auto chooser=GetActiveWindow();
    Check(chooser!=game && DrawItemBase::VisibleGuideWindow().value("hwnd",uint64_t{})==reinterpret_cast<uintptr_t>(chooser),
        "register multi-point chooser");
    Capture(chooser,out/"chooser.bmp");
    auto picker=reinterpret_cast<guide::ChoiceWindow*>(GetWindowLongPtrW(chooser,GWLP_USERDATA));
    Check(picker->rows.size()==2 && picker->rows[0].label.find(L"精密奇藏箱")!=std::wstring::npos &&
        picker->rows[1].label.find(L"声匣")!=std::wstring::npos,"catalog names in multi-point chooser");
    SendMessageW(chooser,WM_KEYDOWN,VK_RETURN,0);
    tick(120);
    Check(!IsWindow(chooser) && GetActiveWindow()!=game && !window(GetActiveWindow())->assistant && queries==choicesBefore,
        "opening a local choice keeps point lookup separate from a map cursor");
    SendMessageW(GetActiveWindow(),WM_CLOSE,0,0);
    tick(50);
    Check(WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT && GetActiveWindow()==game,"chooser returns without wake");
    // Exercise the same list-to-card transition with a controller after local resolution.
    {
        guide::GameChoices routeList(show,731,ring,GetActiveWindow);
        routeList.Read();
        auto& view=routeList.window;
        RECT bounds{};
        GetWindowRect(game,&bounds);
        view.Place(bounds);
        view.Select(1);
        const Json state={{"accepted",true},{"data",{{"profileId",context.at("profileId")},
            {"active",{{"name","沿岸巡游 A"}}},{"navigationStatus","waitingForLocation"},
            {"currentTarget",{{"name","精密奇藏箱"}}}}}};
        Check(routeList.BeginMenu(state) && view.notice==L"沿岸巡游 A\n等待同场景有效定位" && view.routeMenu,
            "route details and back control");
        Capture(view.hwnd,out/"route-menu.bmp");
        routeList.Act("check");
        Check(view.rows[0].action=="Back" && view.notice.find(L"不修改点位完成记录")!=std::wstring::npos,
            "skip confirms with safe default");
        Capture(view.hwnd,out/"skip-confirm.bmp");
        routeList.Act("Back");
        Check(routeList.InMenu() && view.rows.size()==3,"cancel skip keeps menu");
        routeList.Act("Back");
        Check(!routeList.InMenu() && view.selected==1,"route menu keeps previous selection");
        auto standalone=show;
        standalone["action"]="GuideRouteMenu";
        guide::GameChoices direct(standalone,732,{},GetActiveWindow);
        auto gameplay=context; gameplay["bigMap"]=false;
        Check(direct.Current(gameplay) && direct.BeginMenu(state),"standalone menu outside big map");
        direct.Act("check"); direct.Act("Back");
        Check(!direct.returnToDetail,"cancel skip first");
        direct.Act("Back");
        Check(direct.returnToDetail,"standalone route returns without a ring lookup");
    }
    auto viaPad=published;
    viaPad["gamepad"]=true;
    viaPad["intent"]="guide";
    viaPad["gameHwnd"]=gameId;
    Check(map.Enqueue(viaPad),"gamepad chooser request");tick(75);
    auto padList=GetActiveWindow();
    Check(padList!=game && IsWindow(padList),"pad list open");
    delayedGame=game;
    map.Enqueue(input("Accept")); tick(140);
    auto shown=reinterpret_cast<HWND>(DrawItemBase::VisibleGuideWindow().value("hwnd",uint64_t{}));
    Check(IsWindow(shown) && shown!=padList && shown!=game && window(shown)->pad,"pad detail open");
    Check(GetActiveWindow()==game && !window(shown)->assistant && IsWindowVisible(shown),"pad detail starts passive");
    map.Enqueue(input("ToggleGuideFocus")); tick(50);
    Check(GetActiveWindow()==shown,"left stick focuses a passive guide");
    map.Enqueue(input("OpenRouteMenu")); tick(50);
    Check(GetActiveWindow()==shown && window(shown)->detail.status==L"当前没有活动路线。",
        "short Y acknowledges unavailable route on standalone card");
    rejectReturn=true;
    map.Enqueue(input("Back")); tick(600);
    Check(GetActiveWindow()==shown && IsWindowVisible(shown),"denied return keeps interactive card");
    rejectReturn=false;
    delayedGame=nullptr;
    map.Enqueue(input("Back")); tick(55);
    Check(GetActiveWindow()==game && IsWindowVisible(shown),"back leaves the card visible");
    map.Enqueue(input("CloseGuide")); tick(65);
    Check(!IsWindow(shown) && GetActiveWindow()==game && WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT,
        "close passive guide without desktop");
    Check(map.Enqueue(viaPad),"second controller choice");
    tick(60);
    delayedGame=game;
    rejectReturn=true;
    map.Enqueue(input("Accept")); tick(500);
    const auto retained=GetActiveWindow();
    Check(retained!=game && IsWindowVisible(retained) &&
        DrawItemBase::VisibleGuideWindow().value("hwnd",uint64_t{})==reinterpret_cast<uintptr_t>(retained) &&
        window(retained)->pad,"refused handoff preserves the selected foreground card");
    map.Enqueue(input("Back")); tick(20);
    auto unrelated=CreateWindowExW(0,L"STATIC",L"Other",WS_POPUP|WS_VISIBLE,0,0,120,120,nullptr,nullptr,nullptr,nullptr);
    SetActiveWindow(unrelated);
    rejectReturn=false;
    delayedGame=nullptr;
    tick(450);
    Check(GetActiveWindow()==unrelated && !IsWindow(retained) && DrawItemBase::VisibleGuideWindow().empty(),
        "never pull focus back after switching applications");
    DestroyWindow(unrelated);
    SetActiveWindow(game);
    relay.Switch([&](const Json& event) {
        if (event.at("type")=="markerCompletionChanged") ++updates;
        if (!native.Enqueue(event)) requests.Capture(event);
    });
    auto& snapshot=GamepadContextSnapshot::Shared();
    snapshot.Begin(77,gameId,GetCurrentProcessId());
    auto observation=snapshot.ReadNearby(DrawItemBase::MarkerProfile());
    observation.sceneName="MengshuTianluo";
    for (const auto& candidate:{point,another}) {
        ItemDatas item;
        item.nameId=candidate.at("nameId");
        item.itemId=candidate.at("pointId");
        item.layer.stateId=912;
        observation.candidates.push_back({item,1,1});
    }
    for (auto intent:{NearbySelection::Intent::Guide,NearbySelection::Intent::Complete}) {
        auto event=DrawItemBase::PublishNearbyCandidates(observation,intent,true,false);
        Check(event.at("total")==2 && event.at("candidates")[0].at("localName")=="","catalog wire labels");
        Check(map.Enqueue(event),"nearby multi-select");
        tick(65);
        auto dialog=GetActiveWindow();
        Check(dialog!=game && IsWindow(dialog),"nearby list foreground");
        auto list=reinterpret_cast<guide::ChoiceWindow*>(GetWindowLongPtrW(dialog,GWLP_USERDATA));
        const bool complete=intent==NearbySelection::Intent::Complete;
        Check(list && list->rows.size()==(complete?3:2) && list->rows[0].label.find(L"精密奇藏箱")!=std::wstring::npos &&
            list->rows[1].label.find(L"声匣")!=std::wstring::npos,"native nearby names");
        if (complete) Check(list->rows.back().action=="CompleteAll","batch completion entry");
        if (complete) {
            list->rows[1].enabled=false;
            list->Input("Down");
            Check(list->selected==2,"pad skips disabled choices");
            list->Input("Up");
            Check(list->selected==0,"pad skips disabled choices on return");
            list->rows[1].enabled=true;
        }
        Capture(dialog,out/(complete?"collect.bmp":"nearby.bmp"));
        map.Enqueue(input("Back")); tick(60);
        Check(GetActiveWindow()==game && WaitForSingleObject(requests.wake.get(),0)==WAIT_TIMEOUT,"dismiss without desktop");
    }
    for (int n=2;n<103;++n) {
        auto candidate=observation.candidates.front();
        candidate.item.itemId=std::to_string(n);
        observation.candidates.push_back(candidate);
    }
    auto pages=DrawItemBase::PublishNearbyCandidates(observation,NearbySelection::Intent::Guide,true,false);
    Check(map.Enqueue(pages),"paged guide"); tick(60);
    auto dialog=GetActiveWindow();
    auto longList=reinterpret_cast<guide::ChoiceWindow*>(GetWindowLongPtrW(dialog,GWLP_USERDATA));
    Check(dialog!=game && longList && longList->rows.size()==101 && longList->rows.back().action=="more",
        "first 100 choices and load more");
    longList->Select(100);
    map.Enqueue(input("Accept")); tick(60);
    Check(GetActiveWindow()==dialog && longList->rows.size()==103 && longList->selected==100 &&
        longList->summary.find(L"103 / 103")!=std::wstring::npos,"load remaining points without losing focus");
    map.Enqueue(input("Back")); tick(50);
    snapshot.End(77);
    DestroyWindow(game);
    std::cout<<"PASS native map assistant, ring retry, stale selection, focus return and no wake"<<std::endl;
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
