// Production service dispatcher and authenticated pipe, replacing only
// the entry point. No live game, system tray or user desktop interaction.
#include <windows.h>
#include <atomic>
#include <psapi.h>
// No real desktop focus on the fixture desktop. Observe the active window
// of the private child thread used by the matching C# probe.
static std::atomic<DWORD> fixtureThread=0;
static HWND WINAPI FixtureForeground() {
    GUITHREADINFO info{sizeof(info)};
    return fixtureThread && GetGUIThreadInfo(fixtureThread,&info) ? info.hwndActive : nullptr;
}
#define GetForegroundWindow FixtureForeground
#define wmain OriginalHostMain
#include "../../IMao-Core/src/CoreHost/CoreHostMain.cpp"
#undef wmain
#undef GetForegroundWindow

namespace {
void ExpectService(bool ok,const char* reason) {
    if (!ok) throw std::runtime_error(reason);
    std::cout<<"PASS "<<reason<<std::endl;
}
}
int wmain(int argc,wchar_t** argv) try {
    const auto profile=StructuredLogger::ApplicationDataDirectory();
    if ((argc!=3 && argc!=4) || profile.parent_path()!=std::filesystem::path(argv[2]) ||
        !std::filesystem::exists(profile.parent_path()/"isolated.flag")) return 3;
    // Assign the process desktop before any IPC reader or worker thread starts.
    if (argc==3) {
        auto name=L"IMaoProbe-"+std::to_wstring(GetCurrentProcessId());
        auto desk=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
        ExpectService(desk!=nullptr,"private host desktop");
        STARTUPINFOW si{sizeof(si)};
        si.lpDesktop=name.data();
        PROCESS_INFORMATION process{};
        std::wstring args=std::wstring(GetCommandLineW())+L" "+name;
        if (!CreateProcessW(argv[0],args.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&process)) return 5;
        CloseHandle(process.hThread);
        if (WaitForSingleObject(process.hProcess,60000)!=WAIT_OBJECT_0) {TerminateProcess(process.hProcess,6);return 6;}
        DWORD code=1;
        GetExitCodeProcess(process.hProcess,&code);
        CloseHandle(process.hProcess);
        CloseDesktop(desk);
        return static_cast<int>(code);
    }
    const std::wstring desktopName=argv[3];
    if (!desktopName.starts_with(L"IMaoProbe-")) return 7;
    static std::ofstream observations(profile.parent_path()/"pipe.log");
    std::cout.rdbuf(observations.rdbuf());
    std::cerr.rdbuf(observations.rdbuf());
    const std::filesystem::path assets=argv[1];
    ResourceSnapshotContext::Initialize({{"bundled",true},{"baselineRoot",assets.string()},
        {"mapDataRoot",(assets/"KuroMap").string()},{"mapIconRoot",(assets/"KuroMapIcons").string()}});
    DrawItemBase::Initi();
    auto shutdown=wil::scope_exit([]{ DrawItemBase::Shutdown(); });
    auto profileId=DrawItemBase::MarkerProfile();
    ExpectService(profileId=="local","isolated ledger");
    auto owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,1,1,HWND_MESSAGE,nullptr,nullptr,nullptr);
    if (!owner) return 4;
    auto release=wil::scope_exit([&]{DestroyWindow(owner);});
    auto requests=std::make_shared<BackgroundSession::Requests>();
    BackgroundSession::Tray tray;
    SessionRecorder recorder;
    auto native=std::make_shared<guide::NativeGuide>(owner,[requests](const auto& item){requests->Capture(item);},
        []{return json::object();});
    GameToolInbox inbox(owner,false);
    ExpectService(!inbox.Pending() && !inbox.Receive({{"type","markerSelected"}}) &&
        inbox.Receive({{"type","routePlanningChanged"},{"data",{{"active",nullptr}}}}) && !inbox.Pending(),
        "passive exploration has no tool process demand");
    inbox.Receive({{"type","routePlanningChanged"},{"data",{{"active",json::object()},{"navigationStatus","navigating"}}}});
    ExpectService(inbox.Take().size()==1 && !inbox.Idle(),"living route retains filter owner");
    inbox.Receive({{"type","routePlanningChanged"},{"data",{{"active",json::object()},{"navigationStatus","finished"}}}});
    ExpectService(inbox.Take().size()==1 && inbox.Idle(),"finished route delivered once before idle");
    ExpectService(!ToolRouteCommand({{"action","import"}}) && ToolRouteCommand({{"action","handStart"}}),
        "game commands exclude desktop-only import");
    for(bool enabled:{true,false}) {
        BackgroundWorker worker(tray,requests);
        ExpectService(worker.Prepare({{"gamepad",false},{"tools",true},{"sync",nullptr}},recorder),
            "start independent service, no pad or sync");
        worker.Begin(native);
        json mode={{"type","markerGapFillRequested"},{"enabled",enabled},{"expectedEnabled",!enabled}};
        inbox.Receive(mode);
        inbox.Receive(mode);
        inbox.Receive({{"type","markerAutoReplanRequested"},{"profileId",profileId},{"enabled",enabled},{"expectedEnabled",!enabled}});
        auto messages=inbox.Take();
        ExpectService(messages.size()==2,"coalesced requests");
        for(auto& event:messages) worker.Tool(event);
        auto until=GetTickCount64()+5000;
        while (GetTickCount64()<until) {
            auto state=RoutePlanningService::Snapshot();
            if (state.at("autoReplanEnabled")==enabled && state.at("gapFillModeEnabled")==enabled) break;
            Sleep(40);
        }
        auto state=RoutePlanningService::Snapshot();
        ExpectService(state.at("autoReplanEnabled")==enabled && state.at("gapFillModeEnabled")==enabled,
            "persist both switches and apply them in the real core");
        worker.Tool({{"type","markerAutoReplanRequested"},{"profileId","other"},{"enabled",!enabled},{"expectedEnabled",enabled}});
        worker.Tool({{"type","markerGapFillRequested"},{"enabled",!enabled},{"expectedEnabled",!enabled}});
        worker.Tool({{"type","routePlanningChanged"},{"data",state}});
        Sleep(450);
        state=RoutePlanningService::Snapshot();
        ExpectService(state.at("autoReplanEnabled")==enabled && state.at("gapFillModeEnabled")==enabled,
            "stale toggle and wrong notebook refused");
        ExpectService(!worker.CanRetire(GetTickCount64()) && worker.CanRetire(GetTickCount64()+9000),
            "tool-only service retires after quiet interval");
        worker.Stop();
        ExpectService(!worker.Result().at("failed").get<bool>() && WaitForSingleObject(requests->wake.get(),0)==WAIT_TIMEOUT,
            "clean stop without WinUI wake");
    }
    {
        BackgroundWorker worker(tray,requests);
        ExpectService(worker.Prepare({{"gamepad",true},{"device",""},{"index",-1},{"sync",nullptr}},recorder),
            "start controller service without desktop");
        worker.Begin(native);
        worker.Input();
        Sleep(300);
        ExpectService(!worker.CanRetire(GetTickCount64()+60000),"controller stays available while idle");
        worker.Stop();
        ExpectService(!worker.Result().at("failed").get<bool>() && WaitForSingleObject(requests->wake.get(),0)==WAIT_TIMEOUT,
            "controller stops without WinUI wake");
    }
    {
        RuntimeStatus::SetCoreState("running");
        BackgroundWorker worker(tray,requests);
        ExpectService(SetEnvironmentVariableW(L"IMAO_PROBE_DESKTOP",desktopName.c_str()),"fixture desktop inherited");
        const bool prepared=worker.Prepare({{"gamepad",false},{"tools",true},{"sync",nullptr}},recorder);
        SetEnvironmentVariableW(L"IMAO_PROBE_DESKTOP",nullptr);
        ExpectService(prepared,"prepare real tool request");
        worker.Begin(native);
        uintptr_t game=0;
        std::ifstream(profile.parent_path()/"game.hwnd")>>game;
        DWORD pid=0;
        fixtureThread=GetWindowThreadProcessId(reinterpret_cast<HWND>(game),&pid);
        ExpectService(game && pid && fixtureThread && FixtureForeground()==reinterpret_cast<HWND>(game),
            "verified private game HWND");
        wil::unique_handle child(OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ|SYNCHRONIZE,FALSE,pid));
        auto measure=[&](const char* phase) {
            PROCESS_MEMORY_COUNTERS_EX sample{sizeof(sample)};
            if (!child || !GetProcessMemoryInfo(child.get(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&sample),sizeof(sample)))
                throw std::runtime_error("Cannot measure fixture service");
            std::cout<<"isolated service "<<phase<<" workingSetKiB="<<sample.WorkingSetSize/1024
                <<" privateCommitKiB="<<sample.PrivateUsage/1024<<std::endl;
        };
        measure("ready");
        auto& context=GamepadContextSnapshot::Shared();
        context.Begin(7,game,pid);
        auto observe=[&] {
            // Do not rely on evaluation order between capture and default "now".
            const auto captured=GamepadContextSnapshot::Clock::now();
            context.ObserveUi(7,profileId,true,true,false,true,captured,std::chrono::seconds(2));
        };
        observe();
        auto generation=context.Read(profileId).generation;
        auto ready=ReadGamepadContext();
        ExpectService(ready.data.at("bigMap") && ready.data.at("gameFocused") && ready.view.generation==generation,
            "fresh map evidence on private desktop");
        json request={{"type","markerMapToolsRequested"},{"gameHwnd",game},{"profileId",profileId},{"contextGeneration",generation}};
        worker.Tool(request);
        auto& bridge=MapToolsBridge::Shared();
        auto wait=[&](auto condition){
            auto until=GetTickCount64()+4000;
            do {
                observe();
                auto state=bridge.Read(profileId);
                if (condition(state)) return true;
                Sleep(20);
            } while (GetTickCount64()<until);
            return false;
        };
        ExpectService(wait([](auto& s){return s.registered && s.interactive && s.page=="route";}),
            "pipe to service, real window registered directly on route workbench");
        measure("route");
        auto host=reinterpret_cast<HWND>(bridge.Read(profileId).hostHwnd);
        ExpectService(bridge.FocusedHost(reinterpret_cast<HWND>(game),profileId) &&
            !worker.CanRetire(GetTickCount64()+60000),"open tool keeps the correct owner");
        PostMessageW(host,WM_KEYDOWN,VK_ESCAPE,0);
        ExpectService(wait([&](auto& s){return !s.registered && !IsWindow(host) &&
            FixtureForeground()==reinterpret_cast<HWND>(game);}),"return to game and unregister directly from route");
        measure("closed");
        auto expired=request;
        expired["contextGeneration"]=generation-1;
        worker.Tool(expired);
        Sleep(150);
        ExpectService(!bridge.HasSession() && FixtureForeground()==reinterpret_cast<HWND>(game),
            "expired context never opens a tool");
        observe();
        worker.Tool(request);
        ExpectService(wait([](auto& s){return s.registered && s.interactive && s.page=="route";}),
            "reopen in same process");
        host=reinterpret_cast<HWND>(bridge.Read(profileId).hostHwnd);
        // 点击顶栏「路线列表」页签（无活跃导航时为第 2 签），再进入「新建手绘路线」验证 hand 页真实管道同步
        observe();
        RECT hostRect{};
        GetClientRect(host, &hostRect);
        const double uiScale = hostRect.right / 1020.;
        auto routesTab = MAKELPARAM(int(161 * uiScale), int(22 * uiScale));
        SendMessageW(host, WM_LBUTTONDOWN, MK_LBUTTON, routesTab);
        SendMessageW(host, WM_LBUTTONUP, 0, routesTab);
        ExpectService(wait([](auto& s){return s.interactive && s.page=="routes";}),"routes page via top header tab click");
        // 点击路线列表右下角「新建手绘路线」进入 hand 页并验证核心接受 hand 页面协议
        observe();
        GetClientRect(host, &hostRect);
        const double routesScale = hostRect.right / 1020.;
        auto handBtn = MAKELPARAM(int(950 * routesScale), int(hostRect.bottom - 22 * routesScale));
        SendMessageW(host, WM_LBUTTONDOWN, MK_LBUTTON, handBtn);
        SendMessageW(host, WM_LBUTTONUP, 0, handBtn);
        ExpectService(wait([](auto& s){return s.interactive && s.page=="hand";}),"hand workbench page accepted over real IPC");
        observe();
        PostMessageW(host, WM_KEYDOWN, VK_ESCAPE, 0);
        ExpectService(wait([](auto& s){return s.interactive && s.page=="routes";}),"Esc from hand returns to routes");
        // 再点击顶栏「点位筛选」页签（无活跃导航时为第 3 签）；使用 PostMessageW 避免冷盘加载目录时阻塞测试心跳。
        observe();
        auto filterTab = MAKELPARAM(int(261 * routesScale), int(22 * routesScale));
        PostMessageW(host, WM_LBUTTONDOWN, MK_LBUTTON, filterTab);
        PostMessageW(host, WM_LBUTTONUP, 0, filterTab);
        ExpectService(wait([](auto& s){return s.interactive && s.page=="filter";}),"filter page via top header tab click");
        Sleep(150);
        measure("filter");
        PostMessageW(host,WM_CLOSE,0,0);
        ExpectService(wait([&](auto& s){return !s.registered && !IsWindow(host);}),"close filter");
        // Keep the same process alive across idle intervals, as when a pad
        // or auto-sync owns the worker. A full restart would hide retention.
        for (int cycle=1;cycle<=3;++cycle) {
            const auto until=GetTickCount64()+10200;
            while (GetTickCount64()<until) { observe(); Sleep(40); }
            measure(("idle"+std::to_string(cycle)).c_str());
            if (cycle==3) break;
            const auto opening=GetTickCount64();
            worker.Tool(request);
            ExpectService(wait([](auto& s){return s.interactive && s.page=="filter";}),
                "idle reopen retains the last page in the same process");
            std::cout<<"idle reopen ms="<<(GetTickCount64()-opening)<<std::endl;
            host=reinterpret_cast<HWND>(bridge.Read(profileId).hostHwnd);
            Sleep(150);
            measure(("reopened"+std::to_string(cycle)).c_str());
            PostMessageW(host,WM_CLOSE,0,0);
            ExpectService(wait([&](auto& s){return !s.registered && !IsWindow(host);}),"idle cycle clean close");
        }
        ExpectService(worker.CanRetire(GetTickCount64()+9000),"tool release enables idle exit");
        worker.Stop();
        ExpectService(WaitForSingleObject(child.get(),0)==WAIT_OBJECT_0,"owner process released");
        context.End(7);
        fixtureThread=0;
        RuntimeStatus::SetCoreState("stopped");
        ExpectService(!worker.Result().at("failed").get<bool>() && WaitForSingleObject(requests->wake.get(),0)==WAIT_TIMEOUT,
            "end-to-end tool interaction without desktop wake");
    }
    ExpectService(recorder.StartCapture(1,false),"isolated recorder launched");
    Sleep(1900);
    recorder.Finish();
    ExpectService(std::filesystem::exists(profile/"Performance"),"recorder wrote into isolated profile");
    return 0;
} catch (const std::exception& exception) {
    std::cerr<<"FAILED "<<exception.what()<<std::endl;
    return 1;
}
