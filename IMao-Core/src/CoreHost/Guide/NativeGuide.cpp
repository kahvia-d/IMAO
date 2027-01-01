#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "NativeGuide.h"
#include "GuideWindow.h"
#include "GameChoices.h"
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
bool IsChoice(const Json& event) {
    const auto type=Text(event,"type");
    return (type=="serviceOpen" && Text(event,"action")=="OpenAssistant") ||
        (type=="markerCandidates" && event.contains("selectionRevision") && event.contains("candidates") &&
         !event.at("candidates").empty() && !(event.value("total",0)==1 && event.value("gamepad",false) &&
         Text(event,"intent")=="guide"));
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
    bool final=true, failed=false, preview=false;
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
    void Picture(std::string url,bool original=false) {
        Reset([url=std::move(url),original](Content& content,std::stop_token token,const Publish&) {
            if (original || !DisplayLanguage::English()) return Reply{{},content.Image(url,token)};
            auto image=content.Preview(url,token);
            return Reply{{},std::move(image.file),true,false,image.preview};
        });
    }
    void Warm(std::string url) {
        Reset([url=std::move(url)](Content& content,std::stop_token token,const Publish&) {
            content.Prefetch(url,token);
            return Reply{};
        });
    }
    void WarmTarget(Json target) {
        Reset([target=std::move(target)](Content& content,std::stop_token token,const Publish&) {
            auto detail=content.Resolve(target,false,token,[](const Detail&){},true);
            if (DisplayLanguage::English() && !token.stop_requested() && !detail.pictures.empty())
                content.Prefetch(detail.pictures.front(),token);
            return Reply{};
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
    FocusApi focus;
    mutable std::mutex fallbackMutex;
    Fallback fallback;
    std::function<Json()> context;
    std::mutex mutex;
    std::deque<Json> queue;
    bool suspended=false;
    // 线程安全的手柄上下文快照：UI 线程在 Pump/Suspend 更新，任意 IPC 线程读取。
    struct PadSnapshot {
        bool active = false;
        bool isList = false;
        uint64_t token = 0;
        uint64_t hwnd = 0;
        uint64_t gameHwnd = 0;
        std::string profileId;
        bool bigMapRequired = false;
        uint64_t contextGeneration = 0;
        bool collect = false, assistant = false;
        bool picture = false, canSkip = false, completed = false;
    };
    mutable std::mutex padSnapshotMutex;
    PadSnapshot padSnapshot;
    ContentJobs jobs, nextPhoto, targetPhoto;
    std::string nextUrl;
    uint64_t warmAt=0;
    std::optional<uint64_t> warmRevision;
    std::string warmKey;
    std::unique_ptr<Window> card;
    std::unique_ptr<GameChoices> list;
    std::function<Json(const Json&)> targets;
    bool Listing() const { return list && !card; }
    enum class Return { Passive, Close };
    struct Handoff { HWND source; Return action; ULONGLONG started; bool retried; };
    std::optional<Handoff> returning;
    Json point, route;
    uint64_t generation=0, interaction=0, checkAt=0;
    uint64_t routeRevision=0;
    HWND game{};
    DWORD gamePid=0;
    bool closing=false, playStation=false;
    // 手柄长按完成/跳过已在 600ms 瞬间落盘保存；窗口短暂多留 ~150ms 等待该键松开再关窗还焦点，防 A/Y 漏进游戏。
    bool awaitingPadRelease=false;
    ULONGLONG awaitingPadReleaseAt=0;
    State(HWND owner,Fallback f,std::function<Json()> c):
        owner(owner),fallback(std::move(f)),context(std::move(c)),jobs(owner),nextPhoto(owner),targetPhoto(owner) {}

    bool LiveGame() const {
        DWORD pid=0;
        return game && IsWindowVisible(game) && !IsIconic(game) &&
            GetWindowThreadProcessId(game,&pid) && pid==gamePid;
    }
    bool Focused() const {
        auto fg=focus.current();
        return card && (fg==card->hwnd || (fg==game && LiveGame()));
    }
    // Match the foreground controller's focus handoff. Never attach across an
    // unrelated application or wait for a renderer while the queues are joined.
    void Focus(HWND destination, HWND source=nullptr) const {
        if (!LiveGame()) return;
        if (!source) source=destination==game?(card?card->hwnd:list?list->window.hwnd:nullptr):game;
        if (focus.current()!=source || focus.activate(destination)) return;
        DWORD_PTR reply{};
        const auto caller=GetCurrentThreadId(), other=GetWindowThreadProcessId(game,nullptr);
        if (other && caller!=other && SendMessageTimeoutW(game,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,100,&reply)
            && focus.current()==source && LiveGame() && AttachThreadInput(caller,other,TRUE)) {
            bool accepted=LiveGame() && focus.current()==source && focus.activate(destination);
            if (!AttachThreadInput(caller,other,FALSE)) Note("guide-focus-detach-failed");
            if (accepted) return;
        }
        if (destination!=game && focus.current()!=destination) Note("guide-focus-denied");
    }
    void DropList() {
        if (!list) return;
        if (!card) DrawItemBase::SetGuideWindow(nullptr);
        list.reset();
        ++interaction;
    }
    // SetForegroundWindow may finish on the game queue after we return. Keep
    // the source alive, invalidate its input token, and let the host keep pumping.
    void ReturnGame(HWND source,Return action) {
        ++interaction;
        closing=false;
        returning=Handoff{source,action,GetTickCount64(),false};
        // The normal path never joins queues. Only retry through Focus's
        // guarded fallback if the source still owns the foreground later.
        if (LiveGame() && focus.current()==source) focus.activate(game);
        PollReturn();
    }
    void PollReturn() {
        auto& hand=*returning;
        const auto fg=focus.current();
        if (!LiveGame() || !IsWindow(hand.source) || (fg && fg!=game && fg!=hand.source) ||
            RuntimeStatus::Snapshot().coreState!="running" ||
            (list && !list->Current(context())) ||
            (card && hand.action==Return::Passive && !Current())) {
            Note("guide-return-interrupted");
            Close(false);
            return;
        }
        const auto elapsed=GetTickCount64()-hand.started;
        if (fg!=game && elapsed<400) {
            if (!hand.retried && elapsed>=100 && fg==hand.source) {
                hand.retried=true;
                Focus(game,hand.source);
            }
            return;
        }
        const auto done=*returning;
        returning.reset();
        if (fg!=game) Note("guide-return-timeout");
        if (done.action==Return::Close) { Close(false); return; }
        if (fg==game) {
            if (list) DropList();
            return;
        }
        // A denied handoff must not discard the accepted point. Leave a
        // usable foreground card, and never redirect another application's focus.
        if (list) {
            if (fg==done.source) Focus(card->hwnd,fg);
            DropList();
        }
        Notification::AddError(NotificationDatas(Choose("未能切回游戏，已保留攻略。可按左摇杆重试。","The guide is still open. Press the left stick to return to the game."),4));
    }
    void Close(bool restore=true) {
        awaitingPadRelease=false;
        awaitingPadReleaseAt=0;
        if (restore && returning) { returning->action=Return::Close; closing=false; return; }
        returning.reset();
        const auto source=Listing()?list->window.hwnd:card?card->hwnd:nullptr;
        if (restore && source && LiveGame() && focus.current()==source) {
            ReturnGame(source,Return::Close);
            return;
        }
        DropList();
        if (!card) return;
        jobs.Reset();
        nextPhoto.Reset();
        DrawItemBase::SetGuideWindow(nullptr);
        card.reset();
        point=nullptr; route=nullptr; closing=false;
        ++interaction;
        StructuredLogger::Record("info","guide","native-close");
    }
    // A detail opened from the map assistant returns to the same registered
    // list. Re-read fresh evidence before accepting another selection.
    void BackToList() {
        awaitingPadRelease=false;
        awaitingPadReleaseAt=0;
        if (!card || !list || !Focused() || !list->Current(context())) { Close(); return; }
        jobs.Reset();
        nextPhoto.Reset();
        list->window.ShowImmediate();
        list->Register();
        Focus(list->window.hwnd,card->hwnd);
        card.reset();
        closing=false;
        point=nullptr;
        route=nullptr;
        ++interaction;
        if (focus.current()!=list->window.hwnd) { Close(); return; }
        list->Refresh();
    }
    void Finish() {
        if (card && list && list->assistant) {
            try { BackToList(); } catch (...) { Close(); Note("choices-return-failed"); }
        } else Close();
    }
    void UpdatePadSnapshot() {
        PadSnapshot next{};
        if (!returning) {
            if (Listing() && list->pad && LiveGame()) {
                next.active = true;
                next.isList = true;
                next.token = interaction;
                next.hwnd = Handle(list->window.hwnd);
                next.gameHwnd = list->request.value("gameHwnd", uint64_t{});
                next.profileId = Text(list->request, "profileId");
                next.bigMapRequired = list->assistant;
                next.contextGeneration = list->request.value("contextGeneration", uint64_t{});
                next.collect = list->collect;
                next.assistant = list->assistant;
            } else if (card && card->pad && !closing && LiveGame()) {
                next.active = true;
                next.isList = false;
                next.token = interaction;
                next.hwnd = Handle(card->hwnd);
                next.gameHwnd = Handle(game);
                next.profileId = Text(point, "profileId");
                next.picture = card->expanded;
                next.canSkip = card->skip;
                next.completed = card->completed;
                next.assistant = card->assistant;
            }
        }
        std::scoped_lock lock(padSnapshotMutex);
        padSnapshot = std::move(next);
    }
    void InvokeFallback(const Json& request) const {
        Fallback cb;
        { std::scoped_lock lock(fallbackMutex); cb = fallback; }
        if (cb) cb(request);
    }
    void Recover(Json request) {
        Close();
        Note("native-fallback");
        Fallback cb;
        { std::scoped_lock lock(fallbackMutex); cb = fallback; }
        if (IsGuideRequest(request) && cb) cb(request);
        else if (IsGuideRequest(request))
            Notification::AddError(NotificationDatas(Choose("攻略窗口暂时不可用，请重新打开点位重试。", "Guide window unavailable. Please select the marker again."), 4));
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
        if (awaitingPadRelease) return;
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
    void Open(Json selection, bool pad, bool fromList=false) {
        awaitingPadRelease=false;
        awaitingPadReleaseAt=0;
        if (!fromList) Close(false);
        if (Text(selection,"profileId")!=DrawItemBase::MarkerProfile()) return;
        Need(selection.at("stateId").get<int>()>0 && !Text(selection,"pointId").empty() &&
             (Text(selection,"stopKind")=="free" || Digits(Text(selection,"pointId"))));
        auto current=context();
        game=reinterpret_cast<HWND>(current.value("gameHwnd",uint64_t{}));
        gamePid=0;
        if (game) GetWindowThreadProcessId(game,&gamePid);
        if ((pad || fromList) && (!LiveGame() || focus.current()!=(fromList?list->window.hwnd:game))) return;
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
        card->iconPath=card->free ? std::string{} : DrawItemBase::GetExternalIconPath(Text(point,"nameId"));
        card->pad=pad;
        card->padLabels.playStation=playStation;
        card->detail.description=Choose(L"正在读取点位说明…",L"Reading marker details…");
        card->detail.status=Choose(L"正在加载",L"Loading…");
        card->loading=true;
        card->Show(bounds);
        Register();
        if (fromList) {
            // Nearby controller selection opens the same passive card as a
            // single target. Only RB assistant and mouse details take focus.
            if (pad && !list->assistant) {
                ReturnGame(list->window.hwnd,Return::Passive);
                if (!card) return;
            } else {
                Focus(card->hwnd,list->window.hwnd);
                if (focus.current()!=card->hwnd) { Note("choice-detail-focus-denied"); Finish(); return; }
                if (list->assistant) {
                    card->assistant=true;
                    ShowWindow(list->window.hwnd,SW_HIDE);
                } else DropList();
            }
        } else if (!pad) Focus(card->hwnd);
        UpdateRoute();
        checkAt=GetTickCount64()+500;
        jobs.Load(point,false);
        StructuredLogger::Record("info","guide","native-open",pad?"gamepad":"desktop");
    }
    void Choices(Json event) {
        const auto current=context();
        if (!event.contains("gameHwnd")) event["gameHwnd"]=current.at("gameHwnd");
        if (Text(event,"profileId")!=DrawItemBase::MarkerProfile() ||
            event.at("gameHwnd")!=Handle(focus.current()) || event.at("gameHwnd")!=current.at("gameHwnd")) return;
        Close(false);
        game=focus.current();
        GetWindowThreadProcessId(game,&gamePid);
        if (!LiveGame()) return;
        list=std::make_unique<GameChoices>(event,++generation,targets,focus.current);
        if (!list->Current(current)) { DropList(); return; }
        list->window.padLabels.playStation=playStation;
        list->Read();
        RECT bounds{};
        Need(GetClientRect(game,&bounds)!=FALSE);
        MapWindowPoints(game,nullptr,reinterpret_cast<POINT*>(&bounds),2);
        auto h=list->window.hwnd;
        list->window.Place(bounds);
        if (!LiveGame() || focus.current()!=game || !list->Current(context())) { DropList(); return; }
        list->window.BeginEnterMotion();
        list->Register();
        Focus(h);
        if (focus.current()!=h) {
            DropList();
            Note("native-choices-focus-denied");
            Notification::AddError(NotificationDatas(Choose("点位列表未能取得焦点，请切回游戏重试。","Could not focus the marker list. Return to the game and try again."),4));
            return;
        }
        ++interaction;
        StructuredLogger::Record("info","guide","native-choices-open",list->assistant?"assistant":list->collect?"collect":"guide");
    }
    void TickList() {
        auto& panel=list->window;
        if (!LiveGame() || !list->Current(context()) || panel.failed ||
            RuntimeStatus::Snapshot().coreState!="running" ||
            Handle(panel.hwnd)!=DrawItemBase::VisibleGuideWindow().value("hwnd",uint64_t{})) { Close(); return; }
        if (focus.current()!=panel.hwnd) { Close(false); return; }
        auto op=panel.Take();
        try {
            if (op.empty()) {
                if (list->Retry()) ++interaction;
                return;
            }
            ++interaction;
            Json selection=list->Act(op);
            if (list->close) { Close(); return; }
            if (selection.is_object() && list->Current(context())) Open(std::move(selection),list->pad,true);
        } catch (...) {
            if (!Listing()) throw;
            list->StopRetry();
            panel.Notice(Choose(L"画面或点位已变化，操作未确认。请返回游戏重新选择。",L"The view or marker changed. Return to the game and select again."));
            panel.Draw();
            Note("native-choices-command-rejected");
        }
    }
    void Request(const Json& event) {
        const auto type=Text(event,"type");
        if (Text(event,"profileId")!=DrawItemBase::MarkerProfile()) return;
        if (type=="markerSelected") { Open(event,false); return; }
        // 按 F8 再次触发时，无论当前前台是详情卡、多候选窗还是点位助手，均先统一关闭并释放旧候选会话。
        if (type=="markerGuideShortcut" && (card || list)) { Close(); return; }
        const bool pad=event.value("gamepad",false);
        if (pad && event.value("gameHwnd",uint64_t{})!=Handle(focus.current())) return;
        if (!pad || type=="markerCandidates") {
            auto reply=DrawItemOnMinMap::HandlePlayerNearbyAction(true,false,0,false);
            if (reply.contains("selection") && Text(reply,"profileId")==Text(event,"profileId")) {
                if (type=="markerCandidates" && !Same(reply.at("selection"),event.at("candidates").front())) {
                    DrawItemBase::NotifyNearby(Choose("附近点位或位置已变化，请重新操作。","Nearby markers or your position changed. Please try again."),"guide-single-changed");
                    return;
                }
                Open(reply.at("selection"),pad);
                return;
            }
            // A miss is a normal result, including the first seconds after a
            // teleport. A stale single choice must never reopen in another UI
            // as a different point, nor silently become a route target.
            if (Text(reply,"outcome")=="position-unavailable") {
                DrawItemBase::NotifyNearby(Choose("当前位置暂不可用，请等小地图定位恢复后重试。","Wait for minimap tracking to resume and try again."),"position-unavailable");
                return;
            }
            if (reply.empty()) return; // ResolveNearbyGuide already notified a rejected single.
            if (type=="markerCandidates") {
                DrawItemBase::NotifyNearby(Choose("附近点位或位置已变化，请重新操作。","Nearby markers or your position changed. Please try again."),"guide-single-changed");
                return;
            }
            if (IsChoice(reply)) { Choices(reply); return; }
            if (Text(reply,"outcome")!="guide-empty") {
                DrawItemBase::NotifyNearby(Choose("附近点位暂不可用，请重新操作。","Nearby markers are unavailable. Please try again."),"guide-unavailable");
                return;
            }
        }
        auto target=Target(event);
        if (Guiding(target) && Text(target,"profileId")==Text(event,"profileId"))
            Open(target.at("selection"),pad);
        else if (CanReportEmptyRoute(target,event) && Text(event,"profileId")==DrawItemBase::MarkerProfile() &&
                 RuntimeStatus::Snapshot().coreState=="running") {
            // Keyboard: verified guide-empty above. Controller: the foreground
            // shortcut comes from the core's empty-range route fallback.
            Notification::AddError(NotificationDatas(Choose("附近没有未完成点位，也没有正在导航的路线目标。","No unfinished markers nearby or active route target."),4));
            StructuredLogger::Record("info","guide","native-empty-route",pad?"gamepad":"desktop");
        } else {
            Note("native-route-unavailable");
            Notification::AddError(NotificationDatas(Choose("暂时无法确认路线目标，请稍后重试。","Could not verify the route target. Please try again."),4));
        }
    }
    void Save(bool value, bool deferCloseForPadRelease=false) {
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
            card->detail.status=value?Choose(L"已标记完成",L"Marked as done"):Choose(L"已撤销完成",L"Marked as incomplete");
            if (value) {
                if (deferCloseForPadRelease) {
                    card->padCommitted=true;
                    card->padProgress=1.0;
                    card->padHoldAction="Complete";
                    awaitingPadRelease=true;
                    awaitingPadReleaseAt=GetTickCount64();
                } else {
                    closing=true;
                }
            } else {
                card->padCommitted=false;
                card->padProgress=0;
                card->padHoldAction.clear();
            }
        } catch (...) {
            card->padCommitted=false;
            card->padProgress=0;
            card->padHoldAction.clear();
            Note("native-completion-rejected");
            card->detail.status=Choose(L"完成状态未保存，请重试",L"Could not save. Please try again.");
        }
        card->Draw();
    }
    void Skip(bool deferCloseForPadRelease=false) {
        if (!Current() || !card->skip || card->expanded || !Focused()) return;
        const auto approved=route;
        UpdateRoute();
        if (route.is_null() || route!=approved) { card->detail.status=Choose(L"目标已变化，请重新操作",L"The target changed. Try again."); card->Draw(); return; }
        const auto id=Text(point,"stateId")+":"+
            (card->free ? "free-route:"+Text(point,"routeId")+":" : "")+Text(point,"pointId");
        auto result=RoutePlanningService::Command({{"action","skip"},{"profileId",point.at("profileId")},
            {"routeId",route.at("routeId")},{"key",id},{"expectedRevision",route.at("revision")}});
        if (result.value("accepted",false)) {
            if (deferCloseForPadRelease) {
                card->padCommitted=true;
                card->padProgress=1.0;
                card->padHoldAction="SkipGuideStop";
                awaitingPadRelease=true;
                awaitingPadReleaseAt=GetTickCount64();
                card->detail.status=Choose(L"已跳过当前目标",L"Target skipped");
                card->Draw();
            } else {
                closing=true;
            }
        } else {
            card->padCommitted=false;
            card->padProgress=0;
            card->padHoldAction.clear();
            Note("native-skip-rejected");
            card->detail.status=Choose(L"跳过未成功，请重试",L"Could not skip. Try again.");
            card->Draw();
        }
    }
    void Photo() {
        card->ClearPhoto();
        ++interaction;
        const auto& urls=card->detail.pictures;
        if (card->page>=int(urls.size())) { nextPhoto.Reset(); nextUrl.clear(); return; }
        // A page turn promotes the prefetch to a foreground request. Leave
        // that transfer alive until the foreground worker sees its cached file.
        if (nextUrl!=urls.at(card->page)) nextPhoto.Reset();
        nextUrl.clear();
        jobs.Picture(urls.at(card->page),card->expanded);
    }
    void Act(Action op) {
        if (!Current()) return;
        switch (op) {
        case Action::Translate: card->ToggleTranslation(); break;
        case Action::Dismiss:
            if (card->expanded) {
                if (card->HasPreview() && !card->loading) jobs.Reset();
                card->Expand(false); Register();
            }
            else closing=true;
            break;
        case Action::Enlarge: if (card->Expand(true)) Register(); break;
        case Action::Original:
            if (!card->loading && card->page<int(card->detail.pictures.size()))
                jobs.Picture(card->detail.pictures.at(card->page),true);
            break;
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
                card->detail.status=Choose(L"正在刷新攻略…",L"Refreshing guide…");
                card->Draw();
                jobs.Load(point,true);
            }
            break;
        case Action::Source: case Action::Link: {
            const auto url=op==Action::Source?card->detail.source:card->detail.link;
            if (Https(url,false) && reinterpret_cast<INT_PTR>(ShellExecuteW(card->hwnd,L"open",Wide(url).c_str(),
                    nullptr,nullptr,SW_SHOWNORMAL))<=32) {
                card->detail.status=Choose(L"无法打开链接，请稍后重试",L"Could not open the link. Try again."); card->Draw();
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
        bool focused=focus.current()==card->hwnd;
        if (list && focused && !card->expanded && (op=="Back" || op=="CloseGuide")) closing=true;
        else if (list && op=="ToggleGuideFocus") return;
        else if (op=="CloseGuide") closing=true;
        else if (op=="FinishCommittedHold") {
            if (awaitingPadRelease) { awaitingPadRelease=false; closing=true; }
        }
        else if (op=="ToggleGuideFocus" || (op=="Back" && !card->expanded && focused)) {
            if (awaitingPadRelease) { awaitingPadRelease=false; closing=true; return; }
            if (focused) ReturnGame(card->hwnd,Return::Passive);
            else Focus(card->hwnd);
            if (!card) return;
            card->padCommitted=false;
            card->padProgress=0;
            card->padHoldAction.clear();
            card->Draw();
            ++interaction;
        } else if (!focused) return;
        else if (op=="Hold") {
            if (awaitingPadRelease) return;
            card->padProgress=std::clamp(event.value("progress",0.),0.,1.);
            card->padHoldAction=card->padProgress > 0.001 ? Text(event,"holdAction") : std::string{};
            card->Draw();
        }
        else if (op=="Complete") Save(!card->completed, !card->completed);
        else if (op=="SkipGuideStop") Skip(true);
        else if (op=="Back") Act(Action::Dismiss);
        else if (op=="ExpandImage") Act(Action::Enlarge);
        else if (op=="PreviousPage") Act(Action::Back);
        else if (op=="NextPage") Act(Action::Forward);
        else if (op=="ZoomIn" && card->expanded) card->Zoom(1.4);
        else if (op=="ZoomOut" && card->expanded) card->Zoom(1./1.4);
        else if (op=="Up" || op=="ScrollUp") card->ScrollPad(0,-90);
        else if (op=="Down" || op=="ScrollDown") card->ScrollPad(0,90);
        else if (op=="Left" || op=="ScrollLeft") card->ScrollPad(-80,0);
        else if (op=="Right" || op=="ScrollRight") card->ScrollPad(80,0);
    }
    void Event(const Json& event) {
        const auto eventType = Text(event, "type");
        // 控制事件：取消未完成长按跳过，或手柄断连/禁用时立即撤回手柄打开的助手/候选/进度。
        if (eventType == "serviceCancelSkip") {
            if (card) card->Hold(false);
            return;
        }
        if (eventType == "serviceCancelPad") {
            if (awaitingPadRelease) {
                awaitingPadRelease = false;
                closing = true;
                return;
            }
            if (card && card->pad) {
                card->padCommitted = false;
                card->padProgress = 0;
                card->padHoldAction.clear();
            }
            if ((list && list->pad) || (card && card->pad && card->assistant)) {
                Close(true);
            } else if (card && card->pad) {
                card->Draw();
            }
            return;
        }
        if (returning && eventType == "serviceGuide") return;
        if (Text(event,"type")=="servicePadLayout") {
            playStation=event.at("playStation").get<bool>();
            if (card) { card->padLabels.playStation=playStation; card->Draw(); }
            if (list) { list->window.padLabels.playStation=playStation; list->window.Draw(); }
            return;
        }
        if (Text(event,"type")=="serviceRouteGuide") {
            const auto target=Target(event);
            const auto current=context();
            if (!Guiding(target) || Text(target,"profileId")!=Text(event,"profileId") ||
                Text(target,"routeId")!=Text(event,"routeId") || target.at("revision")!=event.at("revision") ||
                current.at("gameHwnd")!=event.at("gameHwnd") || Handle(focus.current())!=event.at("gameHwnd")) {
                Notification::AddError(NotificationDatas(Choose("路线目标已变化，请重新选择。","The route target changed. Select again."),4));
                return;
            }
            const auto& p=target.at("selection");
            const auto key=Text(p,"stateId")+":"+(Text(p,"stopKind")=="free"?"free-route:"+Text(p,"routeId")+":" : "")+Text(p,"pointId");
            if (key!=Text(event,"key")) { Note("route-target-changed"); return; }
            Open(p,event.value("gamepad",false));
            return;
        }
        if (IsChoice(event)) { Choices(event); return; }
        if (list) {
            const auto kind=Text(event,"type");
            if (kind=="markerProfileChanged" || (kind=="markerSelectionCleared" && !list->assistant && !card &&
                Text(event,"reason")=="candidates-invalidated" && Text(event,"profileId")==Text(list->request,"profileId") &&
                event.contains("selectionRevision") && event.at("selectionRevision")==list->request.at("selectionRevision"))) {
                Close(false); return;
            }
            if (kind=="serviceGuide" && Listing()) {
                if (list->pad && interaction==event.value("token",uint64_t{}) && focus.current()==list->window.hwnd &&
                    Text(event,"profileId")==Text(list->request,"profileId") && Handle(game)==event.at("gameHwnd")) {
                    if (Text(event,"action")=="Hold") {
                        list->window.progress=std::clamp(event.value("progress",0.),0.,1.);
                        list->window.Draw();
                    } else list->Input(Text(event,"action"));
                }
                return;
            }
        }
        if (IsGuideRequest(event)) { Request(event); return; }
        if (!card || closing) return;
        const auto type=Text(event,"type");
        if (type=="markerProfileChanged") { Close(); return; }
        if (type=="markerSelectionCleared") {
            const auto reason=Text(event,"reason");
            if (card->pad || (reason!="map-blank" && reason!="map-wheel" && reason!="map-exit" && reason!="escape")) return;
            const auto id=event.value("mapSelectionId",uint64_t{});
            if (id ? id==point.value("mapSelectionId",uint64_t{}) :
                reason!="map-exit" && Same(event,point) && Text(event,"profileId")==Text(point,"profileId") &&
                event.value("hwnd",uint64_t{})==Handle(card->hwnd) && event.value("selectionGeneration",uint64_t{})==generation)
                Close();
            return;
        }
        if (!Current() || Text(event,"profileId")!=Text(point,"profileId")) return;
        if (type=="serviceGuide") { Pad(event); return; }
        if (type.ends_with("CompletionChanged")) {
            if (event.contains("guideSelectionGeneration") &&
                (event.at("guideSelectionGeneration")!=generation || event.value("guideWindowHwnd",uint64_t{})!=Handle(card->hwnd))) return;
            const Json* change=event.contains("point")?&event.at("point"):&event;
            if (change->contains("pointId") && Same(*change,point)) {
                // 手柄长按 600ms 已落盘并等待松键归还焦点期间，忽略本地完成回显避免提前关窗漏键或改写 token。
                if (awaitingPadRelease && change->at("completed").get<bool>()) return;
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
    void StopPrefetch() {
        targetPhoto.Reset();
        warmRevision.reset();
        warmKey.clear();
    }
    void WarmNavigation() {
        if (GetTickCount64()<warmAt) return;
        warmAt=GetTickCount64()+500;
        if (suspended || RuntimeStatus::Snapshot().coreState!="running") {
            if (warmRevision) StopPrefetch();
            return;
        }
        const auto revision=RoutePlanningService::GuideRevision();
        if (warmRevision==revision) return;
        warmRevision=revision;
        const auto view=RoutePlanningService::View();
        if (view.active && (view.navigationStatus=="navigating" || view.navigationStatus=="waitingForLocation") &&
            view.currentTargetIndex>=0 && view.currentTargetIndex<int(view.active->stops.size())) {
            const auto& item=view.active->stops[view.currentTargetIndex];
            if (!AutoRoute::IsFreeStop(item) && Digits(item.itemId) && item.layer.stateId>0) {
                auto key=view.profileId+":"+std::to_string(item.layer.stateId)+":"+item.itemId;
                if (key!=warmKey) {
                    warmKey=std::move(key);
                    targetPhoto.WarmTarget({{"pointId",item.itemId},{"stateId",item.layer.stateId},{"nameId",item.nameId}});
                }
                return;
            }
        }
        if (!warmKey.empty()) { targetPhoto.Reset(); warmKey.clear(); }
    }
    void Tick() {
        try { WarmNavigation(); } catch (...) { Note("route-preview-unavailable"); }
        if (returning) { PollReturn(); if (returning) return; }
        if (Listing()) { list->window.SyncScale(); TickList(); return; }
        if (!card) return;
        card->SyncScale();
        if (list && !list->Current(context())) { Close(false); return; }
        if (!Current() || (game && !IsWindow(game)) || RuntimeStatus::Snapshot().coreState!="running") {
            Close(); return;
        }
        if (card->failed) { Recover(point); return; }
        // 兜底保护：若已提交完成/跳过但超过 1.5s 仍未收到松键收尾事件（如断连/IPC 异常），自动安全关窗。
        if (awaitingPadRelease && GetTickCount64() - awaitingPadReleaseAt >= 1500) {
            awaitingPadRelease = false;
            closing = true;
            return;
        }
        if (!Focused()) card->Hold(false);
        if (GetTickCount64()>=checkAt) {
            if (!checkAt || RoutePlanningService::GuideRevision()!=routeRevision) UpdateRoute();
            checkAt=GetTickCount64()+500;
        }
        if (auto reply=jobs.Take()) {
            if (reply->failed && card->loading) { Recover(point); return; }
            if (reply->detail) {
                card->detail=std::move(*reply->detail);
                if (DisplayLanguage::English() && !card->free && card->detail.translatedText.empty() &&
                    std::any_of(card->detail.description.begin(),card->detail.description.end(),
                        [](wchar_t c) {return c>=0x3400 && c<=0x9fff;}))
                    card->detail.metadata+=L" · Original Chinese";
                if (card->detail.description.empty()) card->detail.description=Choose(L"该点位暂未提供文字攻略。",L"No written guide is available for this marker.");
                card->loading=!reply->final;
                if (card->page>=int(card->detail.pictures.size())) card->page=0;
                if (reply->final) Photo();
                card->Draw();
            } else {
                card->ShowPhoto(std::move(reply->file),reply->preview);
                if (DisplayLanguage::English() && !reply->failed && nextUrl.empty() && card->page+1<int(card->detail.pictures.size())) {
                    nextUrl=card->detail.pictures.at(card->page+1);
                    nextPhoto.Warm(nextUrl);
                }
            }
        }
    }
};
NativeGuide::NativeGuide(HWND owner,Fallback f,std::function<Json()> context,std::function<Json(const Json&)> targets,FocusApi focus)
    :state(std::make_unique<State>(owner,std::move(f),std::move(context))) { state->focus=focus; state->targets=std::move(targets); }
NativeGuide::~NativeGuide() { state->Close(false); }
bool NativeGuide::Enqueue(const Json& event) {
    const auto type=Text(event,"type");
    const bool isControl = type == "serviceCancelSkip" || type == "serviceCancelPad" ||
        type == "servicePadLayout" || type == "markerProfileChanged" ||
        type == "markerSelectionCleared" ||
        (type == "markerGuideSkip" && !event.value("down", true));
    if (!isControl && !IsGuideRequest(event) && !IsChoice(event) && type!="serviceRouteGuide" &&
        !type.starts_with("markerGuide") && type!="serviceGuide" && !type.ends_with("CompletionChanged")) return false;
    std::scoped_lock lock(state->mutex);
    // 松键、取消与状态清理等控制事件免受普通队列上限截断，避免长按松键丢失。
    if (state->suspended || (!isControl && state->queue.size()>=128)) return false;
    state->queue.push_back(event);
    PostMessageW(state->owner,WM_NULL,0,0);
    return true;
}
void NativeGuide::CancelPendingSkip() {
    Enqueue(Json{{"type", "serviceCancelSkip"}});
}
void NativeGuide::Pump() {
    std::deque<Json> pending;
    { std::scoped_lock lock(state->mutex); pending.swap(state->queue); }
    for (const auto& event : pending) {
        try { state->Event(event); }
        catch (...) {
            if (IsChoice(event)) {
                state->Close();
                Note("native-choices-expired");
                Notification::AddError(NotificationDatas(Choose("列表已变化，请在游戏中重新选择。","The list changed. Return to the game and select again."),4));
            } else state->Recover(IsGuideRequest(event)?event:state->point);
        }
        if (state->closing) state->Finish();
    }
    if (state->closing) state->Finish();
    try { state->Tick(); }
    catch (...) { state->Recover(state->point); }
    state->UpdatePadSnapshot();
}
void NativeGuide::Suspend(bool value) {
    std::deque<Json> pending;
    {
        std::scoped_lock lock(state->mutex);
        state->suspended=value;
        if (value) pending.swap(state->queue);
    }
    if (value) { state->StopPrefetch(); state->Close(false); }
    state->UpdatePadSnapshot();
    for (const auto& event:pending) if (IsGuideRequest(event)) state->InvokeFallback(event);
}
void NativeGuide::SetFallback(std::function<void(const Json&)> fallback) {
    std::scoped_lock lock(state->fallbackMutex);
    state->fallback = std::move(fallback);
}
void NativeGuide::AppendPadContext(Json& data) const {
    State::PadSnapshot snap;
    {
        std::scoped_lock lock(state->padSnapshotMutex);
        snap = state->padSnapshot;
    }
    if (!snap.active) return;
    if (Text(data, "profileId") != snap.profileId || data.value("gameHwnd", uint64_t{}) != snap.gameHwnd) return;
    if (snap.isList) {
        if (snap.bigMapRequired && (!data.value("bigMap", false) || data.value("contextGeneration", uint64_t{}) != snap.contextGeneration))
            return;
        data["nativeGuide"] = {{"token", snap.token}, {"hwnd", snap.hwnd},
            {"list", true}, {"collect", snap.collect}, {"assistant", snap.assistant}};
    } else {
        data["nativeGuide"] = {{"token", snap.token}, {"hwnd", snap.hwnd},
            {"picture", snap.picture}, {"canSkip", snap.canSkip}, {"completed", snap.completed}, {"assistant", snap.assistant}};
    }
}
} // namespace guide
