#include "Measurement.h"
#include "Replay.h"
#include "ZoomCapture.h"
#include "ZoomReplay.h"

namespace {
using namespace camera;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Shared {
    std::mutex gate;
    Trial trial;
    std::atomic_int failed=0;
    Trial Read() {
        std::lock_guard lock(gate);
        return trial;
    }
};

void Sample(std::stop_token stop, Shared& shared, const fs::path& root) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        SceneLog log(root);
        std::unique_ptr<CameraFrames> capture;
        int current=0;
        Tick last=0, flush=0;
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(20ms);
            auto state=shared.Read();
            if (!state.Foreground() || shared.failed==state.id) {
                if (capture) { capture.reset(); log.Flush(); }
                continue;
            }
            try {
                if (!capture || current!=state.id) {
                    capture=std::make_unique<CameraFrames>(state.window);
                    current=state.id;
                    last=Now();
                }
                auto frame=capture->Next();
                if (!frame) {
                    if (Now()-last>2500000) throw std::runtime_error("no WGC frames for 2.5 seconds");
                    continue;
                }
                const auto when=frame.SystemRelativeTime().count()/10;
                if (when<state.begin || when-state.begin>=maxTrial) {
                    if (Now()-last>2500000) throw std::runtime_error("invalid frame timestamps");
                    continue;
                }
                const auto client=capture->Client(frame);
                auto box=hud::MapBox(client.size(),hud::kMinimap);
                auto ring=capture->Read(frame,box+client.tl(),0);
                auto latest=shared.Read();
                if (!latest.Foreground() || state.id!=latest.id) continue;
                last=Now();
                log.Add(latest,when,client.size(),ring,[&](cv::Rect r) {
                    return capture->Read(frame,r+client.tl(),1);
                });
                if (last-flush>300000) { log.Flush(); flush=last; }
            } catch (const winrt::hresult_error& e) {
                std::cerr<<"trial "<<state.id<<" WGC "<<e.code().value<<' '<<winrt::to_string(e.message())<<'\n';
                shared.failed=state.id;
            } catch (const std::exception& e) {
                std::cerr<<"trial "<<state.id<<" capture: "<<e.what()<<'\n';
                shared.failed=state.id;
            }
        }
        log.Flush();
    } catch (const winrt::hresult_error& e) {
        std::cerr<<"sampling init "<<e.code().value<<'\n';
        shared.failed=-1;
    } catch (const std::exception& e) {
        std::cerr<<"sampling: "<<e.what()<<'\n';
        shared.failed=-1;
    }
}

// Only request the image name. No process memory, hooks or simulated input.
Trial ForegroundGame() {
    Trial t{};
    t.window=GetForegroundWindow();
    if (!t.window || !GetWindowThreadProcessId(t.window,&t.pid)) return {};
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,t.pid);
    if (!process) { std::cerr<<"cannot identify foreground process "<<GetLastError()<<'\n'; return {}; }
    wchar_t path[32768]{};
    DWORD length=32768;
    const bool ok=QueryFullProcessImageNameW(process,0,path,&length)!=0;
    const auto error=GetLastError();
    CloseHandle(process);
    if (!ok) { std::cerr<<"cannot verify foreground process "<<error<<'\n'; return {}; }
    if (_wcsicmp(fs::path(path).filename().c_str(),L"Client-Win64-Shipping.exe") || !t.Foreground()) return {};
    RECT bounds{};
    if (!GetClientRect(t.window,&bounds) || bounds.right<900 || bounds.bottom<480) {
        std::cerr<<"game area unavailable or too small\n";
        return {};
    }
    return t;
}

bool MouseRegistered(HWND window) {
    UINT count=0;
    if (GetRegisteredRawInputDevices(nullptr,&count,sizeof(RAWINPUTDEVICE))==UINT(-1) || !count)
        return false;
    std::vector<RAWINPUTDEVICE> list(count);
    const UINT found=GetRegisteredRawInputDevices(list.data(),&count,sizeof(RAWINPUTDEVICE));
    if (found==UINT(-1)) return false;
    return std::any_of(list.begin(),list.begin()+found,[&](const RAWINPUTDEVICE& d) {
        return d.usUsagePage==1 && d.usUsage==2 && (d.dwFlags&RIDEV_INPUTSINK) && d.hwndTarget==window;
    });
}

int Record(const fs::path& dir, bool nextFocus, bool countOnly=false) {
    auto mutex=CreateMutexW(nullptr,FALSE,countOnly?L"Local\\IMaoMouseCameraCount":L"Local\\IMaoMouseCameraV1");
    if (!mutex || GetLastError()==ERROR_ALREADY_EXISTS) throw std::runtime_error("cannot start a second camera probe");
    if (!fs::create_directories(dir)) throw std::runtime_error("output directory must be new");
    std::ofstream mouse;
    if (!countOnly) mouse=Table(dir/"mouse.csv","trial,us,dx,dy");
    auto events=Table(dir/"events.csv","trial,us,event");
    auto diag=Table(dir/"diagnostic.log","mouse probe");
    auto window=CreateWindowExW(0,L"STATIC",L"IMaoMouseCamera",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!window) throw std::runtime_error("message window failed");
    RAWINPUTDEVICE device{1,2,RIDEV_INPUTSINK,window};
    if (!RegisterRawInputDevices(&device,1,sizeof(device))) throw std::runtime_error("raw mouse registration failed");
    if (!MouseRegistered(window)) throw std::runtime_error("mouse sink registration not retained");
    diag<<"raw mouse sink verified pid="<<GetCurrentProcessId()<<std::endl;
    Shared shared;
    std::jthread worker;
    if (!countOnly) worker=std::jthread(Sample,std::ref(shared),std::cref(dir));
    int trial=0;
    std::optional<HANDLE> source;
    unsigned reports=0;
    auto begin=[&](Trial t, Tick now, const char* why) {
        t.id=++trial;
        t.begin=t.last=now;
        // A remapped middle button can be reported by a different HID.
        // Associate the trial with the first device that actually moves.
        source.reset();
        reports=0;
        events<<trial<<",0,"<<why<<std::endl;
        diag<<"begin trial="<<trial<<" via="<<why<<" registered="<<MouseRegistered(window)<<std::endl;
        std::cout<<"begin trial="<<trial<<" via="<<why<<'\n';
        std::lock_guard lock(shared.gate);
        shared.trial=t;
    };
    auto end=[&](const char* reason) {
        std::lock_guard lock(shared.gate);
        auto& t=shared.trial;
        if (!t.window) return;
        events<<t.id<<','<<Now()-t.begin<<','<<reason<<std::endl;
        if (!countOnly) mouse.flush();
        std::cout<<"end trial="<<t.id<<" "<<reason<<" raw_reports="<<reports<<" packets="<<t.packets<<'\n';
        diag<<"end trial="<<t.id<<" "<<reason<<" raw_reports="<<reports<<" packets="<<t.packets
            <<" registered="<<MouseRegistered(window)<<std::endl;
        if (!reports) std::cerr<<"trial "<<t.id<<" did not receive any raw mouse reports\n";
        t={};
    };
    const auto start=Now();
    auto poll=start;
    bool middleHeld=false;
    Tick middleAt=-1000000;
    std::cout<<"ready pid="<<GetCurrentProcessId()<<(nextFocus?" waiting for game focus (one session)\n":
        " waiting for middle button in game\n");
    while (Now()-start<3600000000LL && trial<=100) {
        auto now=Now();
        if (nextFocus) {
            auto active=shared.Read();
            if (trial && !active.window) break;
            if (active.window && !active.Foreground()) { end("focus_lost"); break; }
            if (!trial && now>=poll) {
                auto game=ForegroundGame();
                if (game.window) begin(game,Now(),"focus");
            }
            // Only poll the middle button while the verified game is active.
            // A button transition is a reset hint, never evidence of displacement.
            if (!countOnly && active.Foreground()) {
                const bool down=(GetAsyncKeyState(VK_MBUTTON)&0x8000)!=0;
                if (down && !middleHeld && now-middleAt>150000) {
                    Trial reset{};
                    reset.window=active.window;
                    reset.pid=active.pid;
                    end("reset");
                    begin(reset,now,"middle_poll");
                    middleAt=now;
                }
                middleHeld=down;
            }
        }
        if (now>=poll) {
            poll=now+150000;
            if (!countOnly) mouse.flush();
            if (fs::exists(dir/"STOP")) break;
            if (shared.failed==-1) throw std::runtime_error("sampler unavailable");
            if (auto t=shared.Read(); t.window) {
                if (shared.failed==t.id) end("capture_failed");
                else if (!t.Foreground()) end("focus_lost");
                else if (now-t.begin>=maxTrial) end("timeout");
            }
            if (trial && !shared.Read().window && trial>=100) break;
            if (nextFocus && trial && !shared.Read().window) break;
        }
        MsgWaitForMultipleObjectsEx(0,nullptr,nextFocus && trial?12:40,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        MSG msg{};
        for (int budget=256;budget>0 && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE);--budget) {
            if (msg.message!=WM_INPUT) { DispatchMessageW(&msg); continue; }
            if (nextFocus && !shared.Read().window) {
                DefWindowProcW(msg.hwnd,msg.message,msg.wParam,msg.lParam);
                continue;
            }
            RAWINPUT input{};
            UINT bytes=sizeof(input);
            const auto received=GetRawInputData(reinterpret_cast<HRAWINPUT>(msg.lParam),RID_INPUT,&input,&bytes,sizeof(RAWINPUTHEADER));
            DefWindowProcW(msg.hwnd,msg.message,msg.wParam,msg.lParam);
            if (received==UINT(-1)) {
                if (shared.Read().window) {
                    std::cerr<<"raw input read failed, required bytes="<<bytes<<'\n';
                    end("input_failed");
                    if (nextFocus) break;
                }
                continue;
            }
            if (input.header.dwType!=RIM_TYPEMOUSE) continue;
            auto& m=input.data.mouse;
            now=Now();
            auto active=shared.Read();
            if (active.window && !active.Foreground()) {
                end("focus_lost");
                if (nextFocus) break;
                continue;
            }
            if (active.window && ++reports==1) std::cout<<"trial="<<trial<<" raw mouse available\n";
            // Independent control process. Count only verified in-game mouse reports.
            if (countOnly) continue;
            if (m.usButtonFlags&RI_MOUSE_MIDDLE_BUTTON_DOWN) {
                if (nextFocus && now-middleAt<=150000) continue;
                end("reset");
                auto t=ForegroundGame();
                if (!t.window) continue;
                begin(t,now,"middle");
                middleAt=now;
                continue;
            }
            if (!active.window) continue;
            if (now-active.begin>=maxTrial) { end("timeout"); continue; }
            if (m.usButtonFlags&RI_MOUSE_WHEEL) { end("zoom"); continue; }
            if (!m.lLastX && !m.lLastY) continue;
            if (m.usFlags&MOUSE_MOVE_ABSOLUTE) { end("absolute_device"); continue; }
            if (!source) source=input.header.hDevice;
            if (input.header.hDevice!=*source) { end("mouse_changed"); continue; }
            {
                std::lock_guard lock(shared.gate);
                shared.trial.Move(now,m.lLastX,m.lLastY);
            }
            mouse<<active.id<<','<<now-active.begin<<','<<m.lLastX<<','<<m.lLastY<<'\n';
        }
    }
    end("stop");
    if (worker.joinable()) {
        worker.request_stop();
        worker.join();
    }
    diag<<"finished sampler_error_trial="<<shared.failed.load()<<std::endl;
    DestroyWindow(window);
    CloseHandle(mutex);
    std::cout<<"finished\n";
    return shared.failed<0?1:0;
}
}

int wmain(int argc, wchar_t** argv) {
    std::cout.setf(std::ios::unitbuf);
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        cv::setNumThreads(2);
        if (argc==2 && std::wstring_view(argv[1])==L"--zoom-self-test") return camera::zoom::SelfTest();
        if (argc==5 && std::wstring_view(argv[1])==L"--zoom-check") return camera::zoom::CheckImages(argv+2);
        if (argc==3 && std::wstring_view(argv[1])==L"--zoom-sweep") return camera::zoom::Run(argv[2],ForegroundGame);
        if (argc==2 && std::wstring_view(argv[1])==L"--self-test") return camera::SelfTest();
        if (argc==2 && std::wstring_view(argv[1])==L"--check-capture") return camera::CheckCapture();
        if (argc==3 && std::wstring_view(argv[1])==L"--image") return camera::CheckImage(argv[2]);
        if (argc==3 && std::wstring_view(argv[1])==L"--simulate") return camera::Simulate(argv[2]);
        if (argc==3 && std::wstring_view(argv[1])==L"--record") return Record(argv[2],false);
        if (argc==3 && std::wstring_view(argv[1])==L"--next-focus") return Record(argv[2],true);
        if (argc==3 && std::wstring_view(argv[1])==L"--count-focus") return Record(argv[2],true,true);
        std::cerr<<"Use --record NEW_DIRECTORY, --next-focus NEW_DIRECTORY, --count-focus NEW_DIRECTORY, --self-test, --check-capture, --simulate NEW_DIRECTORY or --image PNG\n"
                 <<"Zoom: --zoom-check FAR_PNG MID_PNG NEAR_PNG, --zoom-self-test or --zoom-sweep NEW_DIRECTORY (active wheel input after F7)\n";
    } catch (const winrt::hresult_error& e) { std::cerr<<"WGC "<<e.code().value<<' '<<winrt::to_string(e.message())<<'\n'; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; }
    return 1;
}
