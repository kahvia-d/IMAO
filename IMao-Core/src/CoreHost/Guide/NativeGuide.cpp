#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "NativeGuide.h"
#include "GuideWindow.h"
#include "../../DLL_API.h"
#include "../../ImguiDraw/Items/DrawItemBase.h"
#include "../../ImguiDraw/InteractiveInterface/Notification.h"
#include "../../ImguiDraw/Items/DrawItemOnMinMap.h"
#include "../../Runtime/MarkerGuideProtocol.h"
#include "../../Runtime/RoutePlanningService.h"
#include "../../Runtime/RuntimeStatus.h"
#include <deque>

namespace guide {
namespace {
using Fallback=std::function<void(const Json&)>;
uint64_t Handle(HWND h) { return reinterpret_cast<uintptr_t>(h); }
bool Same(const Json& a,const Json& b) {
    return Text(a,"stateId")==Text(b,"stateId") && Text(a,"pointId")==Text(b,"pointId") &&
        (Text(a,"stopKind")=="free")==(Text(b,"stopKind")=="free") &&
        (Text(a,"stopKind")!="free" || Text(a,"routeId")==Text(b,"routeId"));
}
bool Guiding(const Json& target) {
    auto status=Text(target,"navigationStatus");
    return (status=="navigating" || status=="waitingForLocation") && target.contains("selection") &&
           target.at("selection").is_object() && !target.at("selection").value("completed",true);
}
bool IsGuideRequest(const Json& event) {
    const auto type=Text(event,"type");
    return type=="markerSelected" || type=="markerGuideShortcut" ||
        (type=="markerCandidates" && Text(event,"intent")=="guide" && event.value("gamepad",false) &&
         event.value("total",0)==1 && event.contains("candidates") && event.at("candidates").size()==1);
}

// One bounded producer and one mailbox per background session. The old message
// cannot be applied to a re-opened point, including a second view of the same ID.
struct Reply {
    std::optional<Detail> detail;
    fs::path file;
    bool final=true, failed=false;
};
class ContentJobs {
    using Publish=std::function<void(Reply)>;
    using Job=std::function<Reply(Content&,std::stop_token,const Publish&)>;
    std::mutex mutex;
    std::condition_variable cv;
    std::stop_source cancel;
    Job pending;
    std::optional<Reply> result;
    HWND owner;
    bool stop=false;
    std::thread worker;
    void Run() {
        Content content(ResourceSnapshotContext::MapDataRoot(),StructuredLogger::ApplicationDataDirectory()/"GuideCache");
        while (true) {
            std::unique_lock lock(mutex);
            cv.wait(lock,[&]{return stop || bool(pending);});
            if (stop) return;
            auto job=std::exchange(pending,{});
            auto token=cancel.get_token();
            lock.unlock();
            auto publish=[&](Reply value) {
                std::scoped_lock guard(mutex);
                if (token.stop_requested()) return;
                result.emplace(std::move(value));
                PostMessageW(owner,WM_NULL,0,0);
            };
            try { publish(job(content,token,publish)); }
            catch (...) {
                if (!token.stop_requested()) Note("content-job-failed");
                publish({{}, {},true,true});
            }
        }
    }
public:
    explicit ContentJobs(HWND owner):owner(owner) {}
    void Reset(Job job={}) {
        std::scoped_lock guard(mutex);
        cancel.request_stop();
        result.reset();
        pending=std::move(job);
        if (!pending) return;
        cancel=std::stop_source{};
        if (!worker.joinable()) worker=std::thread([this] {
            try { Run(); }
            catch (...) {
                Note("content-worker-failed");
                std::scoped_lock guard(mutex);
                result.emplace(Reply{{},{},true,true});
                PostMessageW(owner,WM_NULL,0,0);
            }
        });
        cv.notify_one();
    }
    ~ContentJobs() {
        { std::scoped_lock guard(mutex); stop=true; cancel.request_stop(); }
        cv.notify_one();
        if (worker.joinable()) worker.join();
    }
    void Load(Json point,bool refresh) {
        Reset([point=std::move(point),refresh](Content& content,std::stop_token token,const Publish& publish) {
            return Reply{content.Resolve(point,refresh,token,[&](const Detail& d) { publish({d,{},false}); })};
        });
    }
    void Picture(std::string url) {
        Reset([url=std::move(url)](Content& content,std::stop_token token,const Publish&) {
            return Reply{{},content.Image(url,token)};
        });
    }
    std::optional<Reply> Take() {
        std::scoped_lock guard(mutex);
        return std::exchange(result,std::nullopt);
    }
};
}

bool CanReportEmptyRoute(const Json& target, const Json& request) {
    const auto profile=Text(request,"profileId");
    if (profile.empty() || Text(target,"profileId")!=profile || !target.contains("selection")) return false;
    const auto status=Text(target,"navigationStatus");
    return status=="paused" || status=="finished";
}

struct NativeGuide::State {
    HWND owner;
    Fallback fallback;
    std::function<Json()> context;
    std::mutex mutex;
    std::deque<Json> queue;
    bool suspended=false;
    ContentJobs jobs;
    std::unique_ptr<Window> card;
    Json point, route;
    uint64_t generation=0, interaction=0, checkAt=0;
    uint64_t routeRevision=0;
    HWND game{};
    DWORD gamePid=0;
    bool closing=false;
    State(HWND owner,Fallback f,std::function<Json()> c):
        owner(owner),fallback(std::move(f)),context(std::move(c)),jobs(owner) {}

    bool LiveGame() const {
        DWORD pid=0;
        return game && IsWindowVisible(game) && !IsIconic(game) &&
            GetWindowThreadProcessId(game,&pid) && pid==gamePid;
    }
    bool Focused() const {
        auto fg=GetForegroundWindow();
        return card && (fg==card->hwnd || (fg==game && LiveGame()));
    }
    // Match the foreground controller's focus handoff. Never attach across an
    // unrelated application or wait for a renderer while the queues are joined.
    void Focus(HWND destination) const {
        if (!card || !LiveGame()) return;
        const auto source=destination==game?card->hwnd:game;
        if (GetForegroundWindow()!=source || SetForegroundWindow(destination)) return;
        DWORD_PTR reply{};
        const auto caller=GetCurrentThreadId(), other=GetWindowThreadProcessId(game,nullptr);
        if (other && caller!=other && SendMessageTimeoutW(game,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,100,&reply)
            && GetForegroundWindow()==source && LiveGame() && AttachThreadInput(caller,other,TRUE)) {
            bool accepted=LiveGame() && GetForegroundWindow()==source && SetForegroundWindow(destination);
            if (!AttachThreadInput(caller,other,FALSE)) Note("guide-focus-detach-failed");
            if (accepted) return;
        }
        if (GetForegroundWindow()!=destination) Note("guide-focus-denied");
    }
    void Close(bool restore=true) {
        if (!card) return;
        jobs.Reset();
        DrawItemBase::SetGuideWindow(nullptr);
        if (restore) Focus(game);
        card.reset();
        point=nullptr; route=nullptr; closing=false;
        ++interaction;
        StructuredLogger::Record("info","guide","native-close");
    }
    void Recover(Json request) {
        Close();
        Note("native-fallback");
        if (IsGuideRequest(request)) fallback(request);
    }
    bool Current() const {
        if (!card || closing || DrawItemBase::MarkerProfile()!=Text(point,"profileId")) return false;
        const auto reg=DrawItemBase::VisibleGuideWindow();
        return reg.value("hwnd",uint64_t{})==Handle(card->hwnd) &&
            reg.value("selectionGeneration",uint64_t{})==generation;
    }
    void Register() {
        const Json cmd={{"hwnd",Handle(card->hwnd)},{"profileId",point.at("profileId")},
            {"pointId",point.at("pointId")},{"stateId",point.at("stateId")},
            {"selectionGeneration",generation},{"picture",card->expanded}};
        DrawItemBase::SetGuideWindow(card->hwnd,MarkerGuideProtocol::Registration(cmd,DrawItemBase::MarkerProfile()));
        ++interaction;
    }
    Json Target(const Json& request) const {
        auto response=RoutePlanningService::GuideTarget(request);
        return response.value("accepted",false)?response.at("data"):Json::object();
    }
    void UpdateRoute() {
        auto fresh=Target(point);
        routeRevision=fresh.value("revision",uint64_t{});
        const bool canSkip=!card->completed && Guiding(fresh) && !Text(fresh,"routeId").empty() &&
            Text(fresh,"profileId")==Text(point,"profileId") && Same(fresh.at("selection"),point);
        if (!canSkip) fresh=nullptr;
        if (route!=fresh || card->skip!=canSkip) {
            card->Hold(false);
            card->padProgress=0;
            card->skip=canSkip;
            route=std::move(fresh);
            ++interaction;
            card->Draw();
        }
    }
    void Open(Json selection, bool pad) {
        Close(false);
        if (Text(selection,"profileId")!=DrawItemBase::MarkerProfile()) return;
        Need(selection.at("stateId").get<int>()>0 && !Text(selection,"pointId").empty() &&
             (Text(selection,"stopKind")=="free" || Digits(Text(selection,"pointId"))));
        auto current=context();
        game=reinterpret_cast<HWND>(current.value("gameHwnd",uint64_t{}));
        gamePid=0;
        if (game) GetWindowThreadProcessId(game,&gamePid);
        if (pad && (!LiveGame() || GetForegroundWindow()!=game)) return;
        RECT bounds{};
        if (!TryGetGameWindowClientBounds(&bounds)) {
            POINT cursor{LONG(selection.value("screenX",0.)),LONG(selection.value("screenY",0.))};
            MONITORINFO info{sizeof(info)};
            Need(GetMonitorInfoW(MonitorFromPoint(cursor,MONITOR_DEFAULTTONEAREST),&info)!=FALSE);
            bounds=info.rcMonitor;
        }
        point=std::move(selection);
        point["type"]="markerSelected";
        if (!point.contains("screenX")) point["screenX"]=0;
        if (!point.contains("screenY")) point["screenY"]=0;
        ++generation;
        card=std::make_unique<Window>();
        card->action=[this](Action op) { Act(op); };
        card->completed=point.value("completed",false);
        card->free=Text(point,"stopKind")=="free";
        card->pad=pad;
        card->detail.description=L"正在读取点位说明…";
        card->detail.status=L"正在加载";
        card->loading=true;
        card->Show(bounds);
        Register();
        if (!pad) Focus(card->hwnd);
        UpdateRoute();
        checkAt=GetTickCount64()+500;
        jobs.Load(point,false);
        StructuredLogger::Record("info","guide","native-open",pad?"gamepad":"desktop");
    }
    void Request(const Json& event) {
        const auto type=Text(event,"type");
        if (Text(event,"profileId")!=DrawItemBase::MarkerProfile()) return;
        if (type=="markerSelected") { Open(event,false); return; }
        if (type=="markerGuideShortcut" && card) { Close(); return; }
        const bool pad=event.value("gamepad",false);
        if (pad && event.value("gameHwnd",uint64_t{})!=Handle(GetForegroundWindow())) return;
        if (!pad || type=="markerCandidates") {
            auto reply=DrawItemOnMinMap::HandlePlayerNearbyAction(true,false,0,false);
            if (reply.contains("selection") && Text(reply,"profileId")==Text(event,"profileId")) {
                if (type=="markerCandidates" && !Same(reply.at("selection"),event.at("candidates").front())) {
                    fallback(event);
                    return;
                }
                Open(reply.at("selection"),pad);
                return;
            }
            if (type=="markerCandidates") { fallback(event); return; }
            if (reply.contains("candidates")) { fallback(reply); return; }
            if (Text(reply,"outcome")!="guide-empty") { fallback(event); return; }
        }
        auto target=Target(event);
        if (Guiding(target) && Text(target,"profileId")==Text(event,"profileId"))
            Open(target.at("selection"),pad);
        else if (CanReportEmptyRoute(target,event) && Text(event,"profileId")==DrawItemBase::MarkerProfile() &&
                 RuntimeStatus::Snapshot().coreState=="running") {
            // Keyboard: verified guide-empty above. Controller: the foreground
            // shortcut comes from the core's empty-range route fallback.
            Notification::AddError(NotificationDatas("附近没有未完成点位，也没有正在导航的路线目标。",4));
            StructuredLogger::Record("info","guide","native-empty-route",pad?"gamepad":"desktop");
        } else fallback(event);
    }
    void Save(bool value) {
        if (!Current() || card->expanded || card->completed==value) return;
        auto cmd=point;
        cmd["type"]="markerSetCompletion";
        cmd["completed"]=value;
        cmd["guideSelectionGeneration"]=generation;
        cmd["guideWindowHwnd"]=Handle(card->hwnd);
        try {
            auto result=DrawItemBase::HandleMarkerCommand(cmd);
            Need(result.value("accepted",false));
            card->completed=value;
            card->detail.status=value?L"已标记完成":L"已撤销完成";
            if (value) closing=true;
        } catch (...) { Note("native-completion-rejected"); card->detail.status=L"完成状态未保存，请重试"; }
        card->Draw();
    }
    void Skip() {
        if (!Current() || !card->skip || card->expanded || !Focused()) return;
        const auto approved=route;
        UpdateRoute();
        if (route.is_null() || route!=approved) { card->detail.status=L"目标已变化，请重新操作"; card->Draw(); return; }
        const auto id=Text(point,"stateId")+":"+
            (card->free ? "free-route:"+Text(point,"routeId")+":" : "")+Text(point,"pointId");
        auto result=RoutePlanningService::Command({{"action","skip"},{"profileId",point.at("profileId")},
            {"routeId",route.at("routeId")},{"key",id},{"expectedRevision",route.at("revision")}});
        if (result.value("accepted",false)) closing=true;
        else { Note("native-skip-rejected"); card->detail.status=L"跳过未成功，请重试"; card->Draw(); }
    }
    void Photo() {
        card->ClearPhoto();
        ++interaction;
        if (card->page<int(card->detail.pictures.size())) jobs.Picture(card->detail.pictures.at(card->page));
    }
    void Act(Action op) {
        if (!Current()) return;
        switch (op) {
        case Action::Dismiss:
            if (card->expanded) { card->Expand(false); Register(); }
            else closing=true;
            break;
        case Action::Enlarge: if (card->Expand(true)) Register(); break;
        case Action::Back: case Action::Forward: {
            int n=card->page+(op==Action::Back?-1:1);
            if (n>=0 && n<int(card->detail.pictures.size()) && !card->loading) { card->page=n; Photo(); }
            break;
        }
        case Action::Reset: card->Zoom(0); break;
        case Action::Retry: Photo(); break;
        case Action::Complete: Save(!card->completed); break;
        case Action::Skip: Skip(); break;
        case Action::Refresh:
            if (!card->free && !card->loading) {
                card->loading=true;
                card->detail.status=L"正在刷新攻略…";
                card->Draw();
                jobs.Load(point,true);
            }
            break;
        case Action::Source: case Action::Link: {
            const auto url=op==Action::Source?card->detail.source:card->detail.link;
            if (Https(url,false) && reinterpret_cast<INT_PTR>(ShellExecuteW(card->hwnd,L"open",Wide(url).c_str(),
                    nullptr,nullptr,SW_SHOWNORMAL))<=32) {
                card->detail.status=L"无法打开链接，请稍后重试"; card->Draw();
            }
            break;
        }
        default: break;
        }
    }

    void Pad(const Json& event) {
        if (!card->pad || interaction!=event.value("token",uint64_t{}) || !Focused() || !LiveGame() ||
            event.value("gameHwnd",uint64_t{})!=Handle(game) || Text(event,"profileId")!=Text(point,"profileId")) return;
        const auto op=Text(event,"action");
        bool focused=GetForegroundWindow()==card->hwnd;
        if (op=="CloseGuide") closing=true;
        else if (op=="ToggleGuideFocus" || (op=="Back" && !card->expanded && focused)) {
            Focus(focused?game:card->hwnd);
            card->padProgress=0;
            card->Draw();
            ++interaction;
        } else if (!focused) return;
        else if (op=="Hold") {
            card->padProgress=std::clamp(event.value("progress",0.),0.,1.);
            card->Draw();
        }
        else if (op=="Complete") Act(Action::Complete);
        else if (op=="SkipGuideStop") Act(Action::Skip);
        else if (op=="Back") Act(Action::Dismiss);
        else if (op=="ExpandImage") Act(Action::Enlarge);
        else if (op=="PreviousPage") Act(Action::Back);
        else if (op=="NextPage") Act(Action::Forward);
        else if (op=="ZoomIn" && card->expanded) card->Zoom(1.4);
        else if (op=="ZoomOut" && card->expanded) card->Zoom(1./1.4);
        else if (op=="Up" || op=="ScrollUp") card->Scroll(0,-48);
        else if (op=="Down" || op=="ScrollDown") card->Scroll(0,48);
        else if (op=="Left" || op=="ScrollLeft") card->Scroll(-48,0);
        else if (op=="Right" || op=="ScrollRight") card->Scroll(48,0);
    }
    void Event(const Json& event) {
        if (IsGuideRequest(event)) { Request(event); return; }
        if (!card || closing) return;
        const auto type=Text(event,"type");
        if (type=="markerProfileChanged" || (type=="markerSelectionCleared" && !card->pad)) { Close(); return; }
        if (!Current() || Text(event,"profileId")!=Text(point,"profileId")) return;
        if (type=="serviceGuide") { Pad(event); return; }
        if (type.ends_with("CompletionChanged")) {
            if (event.contains("guideSelectionGeneration") &&
                (event.at("guideSelectionGeneration")!=generation || event.value("guideWindowHwnd",uint64_t{})!=Handle(card->hwnd))) return;
            const Json* change=event.contains("point")?&event.at("point"):&event;
            if (change->contains("pointId") && Same(*change,point)) {
                card->completed=change->at("completed").get<bool>();
                if (card->completed && Text(event,"source")=="local") closing=true;
                ++interaction;
                card->Draw();
            } else if (!change->contains("pointId") && !card->free && type=="markerCompletionChanged" &&
                       !DrawItemBase::IsRefreshablePointId(Text(point,"pointId"))) {
                auto cmd=point;
                cmd["type"]="markerGetSnapshot";
                cmd["limit"]=1;
                auto result=DrawItemBase::HandleMarkerCommand(cmd);
                if (result.value("accepted",false)) {
                    const auto& rows=result.at("data").at("points");
                    card->completed=std::any_of(rows.begin(),rows.end(),[&](const Json& row) {
                        return Same(row,point) && row.value("completed",false);
                    });
                    ++interaction;
                    card->Draw();
                } else Note("native-completion-read-failed");
            }
            checkAt=0;
            return;
        }
        if (event.value("hwnd",uint64_t{})!=Handle(card->hwnd) ||
            event.value("selectionGeneration",uint64_t{})!=generation ||
            Text(point,"pointId")!=Text(event,"pointId") || Text(point,"stateId")!=Text(event,"stateId")) return;
        if (type=="markerGuideSkip" && !event.at("down").get<bool>()) { card->Hold(false); return; }
        if (!Focused()) return;
        if (type=="markerGuidePageRequested") Act(event.at("direction")==1?Action::Forward:Action::Back);
        else if (type=="markerGuideCompleteRequested") Act(Action::Complete);
        else if (type=="markerGuideSkip" && !card->pad) card->Hold(true);
        else if (type=="markerGuidePictureKey" && event.value("picture",false)==card->expanded) {
            if (card->expanded) Act(Action::Dismiss);
            else if (event.at("key")==VK_RETURN) Act(Action::Enlarge);
        }
    }
    void Tick() {
        if (!card) return;
        if (!Current() || (game && !IsWindow(game)) || RuntimeStatus::Snapshot().coreState!="running") {
            Close(); return;
        }
        if (card->failed) { Recover(point); return; }
        if (!Focused()) card->Hold(false);
        if (GetTickCount64()>=checkAt) {
            if (!checkAt || RoutePlanningService::GuideRevision()!=routeRevision) UpdateRoute();
            checkAt=GetTickCount64()+500;
        }
        if (auto reply=jobs.Take()) {
            if (reply->failed && card->loading) { Recover(point); return; }
            if (reply->detail) {
                card->detail=std::move(*reply->detail);
                if (card->detail.description.empty()) card->detail.description=L"该点位暂未提供文字攻略。";
                card->loading=!reply->final;
                if (card->page>=int(card->detail.pictures.size())) card->page=0;
                if (reply->final) Photo();
                card->Draw();
            } else card->ShowPhoto(std::move(reply->file));
        }
    }
};
NativeGuide::NativeGuide(HWND owner,Fallback f,std::function<Json()> context)
    :state(std::make_unique<State>(owner,std::move(f),std::move(context))) {}
NativeGuide::~NativeGuide() { state->Close(false); }
bool NativeGuide::Enqueue(const Json& event) {
    const auto type=Text(event,"type");
    if (!IsGuideRequest(event) && !type.starts_with("markerGuide") && type!="serviceGuide" &&
        type!="markerProfileChanged" && type!="markerSelectionCleared" && !type.ends_with("CompletionChanged")) return false;
    std::scoped_lock lock(state->mutex);
    if (state->suspended || state->queue.size()>=128) return false;
    state->queue.push_back(event);
    PostMessageW(state->owner,WM_NULL,0,0);
    return true;
}
void NativeGuide::Pump() {
    std::deque<Json> pending;
    { std::scoped_lock lock(state->mutex); pending.swap(state->queue); }
    for (const auto& event : pending) {
        try { state->Event(event); }
        catch (...) { state->Recover(IsGuideRequest(event)?event:state->point); }
        if (state->closing) state->Close();
    }
    try { state->Tick(); }
    catch (...) { state->Recover(state->point); }
}
void NativeGuide::Suspend(bool value) {
    std::deque<Json> pending;
    {
        std::scoped_lock lock(state->mutex);
        state->suspended=value;
        if (value) pending.swap(state->queue);
    }
    if (value) state->Close(false);
    for (const auto& event:pending) if (IsGuideRequest(event)) state->fallback(event);
}
void NativeGuide::AppendPadContext(Json& data) const {
    const auto& s=*state;
    if (s.card && s.card->pad && !s.closing && s.LiveGame() &&
        data.value("gameHwnd",uint64_t{})==Handle(s.game) && Text(data,"profileId")==Text(s.point,"profileId")) {
        data["nativeGuide"]={{"token",s.interaction},{"hwnd",Handle(s.card->hwnd)},
            {"picture",s.card->expanded},{"canSkip",s.card->skip}};
    }
}
} // namespace guide
