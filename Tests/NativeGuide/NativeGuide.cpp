#include "Card.h"

namespace guide {
double Now() {
    LARGE_INTEGER ticks, rate;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart*1000./rate.QuadPart;
}

void Pump(Card* card, DWORD delay = 0) {
    const double end = Now() + (delay ? delay : 8000);
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            Require(msg.message != WM_QUIT, "unexpected shutdown");
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (card) Require(card->error.empty(), "window failure");
        if (!delay && card && !card->loading) return;
        auto left = end - Now();
        if (left <= 0) { Require(delay != 0, "image timeout"); return; }
        MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(std::ceil(left)), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

void Benchmark(const fs::path& dir, std::vector<Entry>& items) {
    Require(items.size()==100 && !items[0].files.empty(), "incomplete workload");
    std::ofstream log(dir / "native.csv");
    log << "cycle,index,stage,ms,working,commit,handles,gdi,user,tick_ms,pixels\n" << std::fixed << std::setprecision(3);
    auto sample = [&](int cycle, int i, const char* event, Card* card, double start=0.) {
        const double now = Now();
        auto process = GetCurrentProcess();
        PROCESS_MEMORY_COUNTERS_EX info{};
        DWORD handles = 0;
        Require(GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof(info)) &&
            GetProcessHandleCount(process,&handles), "memory query failed");
        log << cycle << ',' << i << ',' << event << ',' << (start ? now-start : 0.) << ','
            << info.WorkingSetSize << ',' << info.PrivateUsage << ',' << handles << ','
            << GetGuiResources(process,0) << ',' << GetGuiResources(process,1) << ',' << now << ','
            << (card ? card->PixelBytes() : 0) << std::endl;
        Require(log.good(), "cannot write benchmark trace");
    };
    sample(0,-1,"ready",nullptr);
    auto start = Now();
    {
        Card card(items,true);
        for (int cycle=1; cycle<=2; ++cycle) {
            for (int i=0; i<int(items.size()); ++i) {
                if (i || cycle != 1) start = Now();
                card.Select(i);
                Pump(&card);
                bool photo = !items[i].files.empty();
                Require(bool(card.thumb)==photo && card.index==i && card.buffer && IsWindowVisible(card.window),
                        "wrong guide or photo");
                sample(cycle,i,photo ? "photo" : "text",&card,start);
                Pump(&card,40);
                if (i==0) {
                    if (items[0].files.size()>1) {
                        start = Now();
                        card.Key(VK_RIGHT);
                        Pump(&card);
                        Require(card.page==1 && card.thumb, "page failed");
                        sample(cycle,i,"page",&card,start);
                    }
                    start = Now();
                    card.Key(VK_RETURN);
                    Pump(&card);
                    Require(card.expanded && card.large, "large failed");
                    sample(cycle,i,"large",&card,start);
                    Pump(&card,160);
                    card.Key(VK_ESCAPE);
                    Require(!card.expanded && !card.large.data.capacity(), "large retained");
                    sample(cycle,i,"return",&card);
                }
            }
            card.Hide();
            Require(!card.PixelBytes() && !card.buffer, "guide hidden with a buffer");
            sample(cycle,-1,"hidden",&card);
            Pump(&card,1000);
            sample(cycle,-1,"idle",&card);
        }
    }
    Pump(nullptr,1000);
    sample(2,-1,"closed",nullptr);
}

// A stale decode could carry the correct title. Check the actual thumbnail pixels as well.
void CheckPhoto(Card& card, const Pixels& expected) {
    Require(card.thumb && card.thumb.width==expected.width && card.thumb.height==expected.height &&
        card.thumb.data==expected.data, "stale image shown");
}

void Test(const fs::path& dir, std::vector<Entry>& items) {
    Require(items.size()>=3 && items[0].files.size()>=2 && !items[1].files.empty(), "need two pages and a second card");
    Card card(items,true);
    card.Select(0);
    Pump(&card);
    Require(card.thumb && card.thumb.width<=UINT(card.S(400)) && card.thumb.height<=UINT(card.S(225)), "preview size");
    auto first = card.thumb;
    card.buffer->Save(dir / "card.bmp");
    card.Key(VK_PRIOR);
    Require(card.page==0, "page underflow");
    card.Key(VK_NEXT);
    Pump(&card);
    Require(card.page==1 && card.thumb && card.thumb.data!=first.data, "wrong second photo");
    card.Key(VK_RIGHT);
    Require(card.page==1, "page overflow");
    card.Key(VK_RETURN);
    Pump(&card);
    Require(card.large && card.large.width>card.thumb.width, "large image incorrectly scaled");
    card.buffer->Save(dir / "picture.bmp");
    card.Scroll(120);
    Require(card.zoom>1, "zoom");
    card.Key(VK_LEFT);
    Pump(&card);
    Require(card.page==0 && card.expanded && card.zoom==1 && card.large, "large view paging");
    card.Key(VK_RETURN);
    Pump(&card);
    CheckPhoto(card, first);
    Require(!card.large && !card.expanded, "return");
    card.Key('Z');
    card.Key('Z');
    card.Key('N');
    Require(items[0].done && !items[1].done, "mark leaked to another point");
    card.Key('P');
    card.Act(Action::Toggle);
    Require(!items[0].done, "undo");
    const auto stale = card.interaction;
    card.Select(1);
    card.Select(0);
    Pump(&card);
    Require(!card.Pad(stale,"Complete") && !items[0].done, "stale action on same point");
    Require(card.Pad(card.interaction,"NextPage"),"pad page");
    Pump(&card);
    Require(card.page==1 && card.Pad(card.interaction,"ExpandImage"),"pad expand");
    Pump(&card);
    Require(card.Pad(card.interaction,"ZoomIn") && card.Pad(card.interaction,"ScrollRight") &&
            card.zoom>1 && card.panX<0, "pad zoom and pan");
    Require(!card.Pad(card.interaction,"Complete") && card.Pad(card.interaction,"Back") &&
            !card.expanded && !card.large && card.page==1, "pad image return");
    for (int i=0;i<100;i++) card.Select(i%2);
    card.Select(0);
    Pump(&card);
    CheckPhoto(card, first);
    card.Key(VK_RETURN);
    card.Hide();
    Pump(&card,180);
    Require(!card.buffer && !card.PixelBytes() && !IsWindowVisible(card.window), "late large while hidden");
    const auto original = items[0].files[0];
    items[0].files[0] = dir / "guides.json"; // invalid image
    card.Select(0);
    Pump(&card);
    Require(!card.thumb && FAILED(card.thumb.error), "corrupt photo accepted");
    items[0].files[0] = original;
    card.Key('R');
    Pump(&card);
    CheckPhoto(card, first);
    Entry empty;
    empty.title = L"离线自由点";
    for (int i=0;i<80;++i) empty.text += L"长说明可滚动，不能遮挡下方操作。\n";
    items.push_back(std::move(empty));
    card.Select(int(items.size()-1));
    card.Scroll(-120);
    Require(card.scroll>0 && !card.thumb && !card.loading, "text-only scrolling");
    card.buffer->Save(dir / "text.bmp");
    for (auto [w,h,dpi] : std::initializer_list<std::array<int,3>>{
            {1280,720,144}, {1920,1080,96}, {2560,1440,144}, {3840,2160,192}}) {
        const RECT screen{0,0,w,h};
        card.Resize(false,&screen,dpi);
        items.back().files = {original};
        card.Select(int(items.size()-1));
        Pump(&card);
        Require(card.limit>0 && card.thumb && card.buffer->w<=w && card.buffer->h<=h*3/4,
                "layout clipped on simulated monitor");
        card.Scroll(-120);
        Require(card.scroll > 0 && card.scroll%card.lineHeight==0, "partial text line");
        for (auto [rect, action] : card.buttons) {
            Require(rect.left>=0 && rect.right<=card.buffer->w && rect.top>=0 && rect.bottom<=card.buffer->h &&
                rect.right>rect.left && rect.bottom>rect.top &&
                card.Hit({(rect.left+rect.right)/2,(rect.top+rect.bottom)/2})==action,"button bounds");
        }
        card.buffer->Save(dir / ("layout-"+std::to_string(w)+".bmp"));
    }
    card.Resize(false);
    card.Hide();
    Require(!card.Pad(card.interaction,"NextPage"), "input accepted while hidden");
    DWORD gdi = GetGuiResources(GetCurrentProcess(),0);
    for (int i=0;i<100;++i) {
        card.Select(0);
        card.Hide();
    }
    Pump(&card,250);
    Require(!card.buffer && !card.PixelBytes() && !card.loading &&
        GetGuiResources(GetCurrentProcess(),0)<=gdi+1, "close leaked buffers/handles");
    card.Select(0); // tear down the window while an image is still outstanding
}
}

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int count;
    auto argv = CommandLineToArgvW(GetCommandLineW(),&count);
    if (!argv || count!=3) return 2;
    const std::wstring mode = argv[1];
    const guide::fs::path dir = argv[2];
    LocalFree(argv);
    try {
        auto entries = guide::Read(dir);
        if (mode == L"--guide-benchmark") guide::Benchmark(dir,entries);
        else if (mode == L"--self-test") guide::Test(dir,entries);
        else if (mode == L"--preview") {
            guide::Card card(entries,false);
            card.Select(0);
            MSG msg;
            while (GetMessageW(&msg,nullptr,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            if (!card.error.empty()) throw std::runtime_error(card.error);
        } else return 2;
        return 0;
    } catch (const std::exception& ex) {
        std::ofstream(dir / "native-error.log") << ex.what() << std::endl;
        return 1;
    }
}
