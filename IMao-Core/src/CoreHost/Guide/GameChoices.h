#pragma once
#include "ChoiceWindow.h"
#include <unordered_set>
#include "Content.h"
#include "../../ImguiDraw/Items/DrawItemBase.h"
#include "../../Runtime/RoutePlanningService.h"

namespace guide {
// One active list, scoped to a registered window and the game that opened it.
// No persisted location or second point/route database.
class GameChoices {
    enum class Origin { Cursor, Route, Nearby, Choice };
    struct Entry { Origin origin; Json point; };
    std::vector<Entry> entries;
    // The core can complete points beyond the loaded page. Remember those
    // identities only until this chooser closes.
    std::unordered_set<std::string> completed;
    Json data, route;
    std::uint64_t registration=0, retryAt=0;
    unsigned retries=0;
    std::function<Json(const Json&)> query;
    decltype(&GetForegroundWindow) foreground;
    std::string profile;
    bool confirm=false;
    int listIndex=0;
    static std::string Key(const Json& p) {
        return Text(p,"stateId")+":"+(Text(p,"stopKind")=="free"?"free-route:"+Text(p,"routeId")+":" : "")+Text(p,"pointId");
    }
    static std::wstring Name(const Json& p) {
        if (Text(p,"stopKind")=="free") {
            const auto local=Text(p,"localName");
            return local.empty()?Choose(L"自由点",L"Custom point"):Wide(local);
        }
        const auto name=RoutePlanningService::PointName(Text(p,"nameId"));
        return name.empty()?Choose(L"点位",L"Marker"):Wide(DisplayLanguage::Term(name));
    }
    void Add(const Json& p,Origin source,const wchar_t* tag) {
        if (!p.is_object() || Text(p,"profileId")!=profile || Text(p,"pointId").empty()) return;
        if (source!=Origin::Cursor && source!=Origin::Choice && p.value("completed",true)) return;
        const auto key=Key(p);
        if (std::any_of(entries.begin(),entries.end(),[&](const Entry& row){return Key(row.point)==key;})) return;
        std::wstring meta=tag;
        const auto level=Text(p,"level");
        if (!level.empty() && level!="0") {
            const auto floor=FloorName(ResourceSnapshotContext::MapDataRoot(),level,!assistant);
            if (assistant) meta+=Choose(L"  ·  图层 ",L"  ·  Layer ")+(floor.empty()?Wide(level):floor+L" ("+Wide(level)+L")");
            else meta=floor.empty()?Wide(level):floor;
        } else if (!assistant) meta.clear();
        auto id=Text(p,"pointId");
        auto suffix=Wide(id.size()>6?id.substr(id.size()-6):id);
        const bool done=p.value("completed",false);
        std::wstring label=(done?Choose(L"已完成  ·  ",L"Done  ·  "):L"")+Name(p);
        if (assistant) meta+=Choose(L"  ·  点位 ",L"  ·  Marker ")+suffix;
        else {
            if (!meta.empty()) label+=L"  ·  "+meta;
            label+=L"  ·  "+suffix;
            meta.clear();
        }
        window.rows.push_back({label,meta,"point"+std::to_string(entries.size()),!done || !collect});
        entries.push_back({source,p});
    }
    Json Nearby(const char* type,Json cmd=Json::object()) const {
        cmd["type"]=type;
        cmd["profileId"]=profile;
        cmd["selectionRevision"]=request.at("selectionRevision");
        cmd["chooserHwnd"]=reinterpret_cast<uintptr_t>(window.hwnd);
        cmd["chooserGeneration"]=registration;
        const auto result=DrawItemBase::HandleMarkerCommand(cmd);
        if (!result.value("accepted",false)) {
            StructuredLogger::Record("info","guide","choice-rejected",Text(result,"message"));
            throw std::runtime_error("selection changed");
        }
        return result.at("data");
    }
    Json Page(size_t offset) const {
        return Nearby("markerGetCandidates",{{"offset",offset},{"limit",100}});
    }
    void Render(int index=0) {
        window.Reset();
        entries.clear();
        route=nullptr;
        confirm=false;
        if (assistant) {
            window.assistantControls=true;
            window.title=Choose(L"地图助手",L"Map assistant");
            window.hint=Choose(L"↑ ↓ 选择     A 查看攻略     Y 路线     B 返回游戏",L"↑ ↓ Select     A Guide     Y Route     B Game");
            for (auto& p:data.at("cursorCandidates")) Add(p,Origin::Cursor,Choose(L"光圈内",L"In cursor"));
            const auto count=entries.size();
            const bool available=data.value("cursorAvailable",false);
            window.prompt=available || Text(data,"cursorMessage").empty();
            window.notice=!window.prompt?Wide(Text(data,"cursorMessage")):
                !available?Choose(L"未识别到可用的游戏手柄光标，请返回大地图对准标记后再按 RB。",L"No controller cursor detected. Aim at a marker on the map and press RB."):
                count?Choose(L"光圈内有 ",L"Markers in cursor: ")+std::to_wstring(count)+Choose(L" 个点位。选择后按 A 查看攻略，详情页按住 A 0.6 秒标记完成或取消完成。",L". Press A to open the guide. Hold A for 0.6 s there to mark or undo."):
                Choose(L"光圈内没有当前筛选下的标记。返回地图对准标记后，再按 RB。",L"No matching markers in the cursor. Aim at a marker and press RB.");
            if (data.value("nearbyAvailable",false) && !data.at("candidates").empty())
                window.supplement=Choose(L"\n附近列表依据开图前的玩家位置，独立于光标圈选。",L"\nNearby uses your position before opening the map.");
            if (!available && !Text(data,"message").empty())
                window.supplement+=L"\n"+Wide(Text(data,"message"));
            Add(data.at("routeTarget"),Origin::Route,Choose(L"当前路线目标",L"Route target"));
            if (data.value("nearbyAvailable",false))
                for (auto& p:data.at("candidates")) Add(p,Origin::Nearby,Choose(L"开图前附近",L"Nearby"));
            if (entries.empty()) window.rows.push_back({Choose(L"当前没有可查看的点位",L"No markers to view"),Choose(L"可返回地图重新对准光圈",L"Return to the map and move the cursor"),"",false});
        } else {
            window.compact=true;
            window.title=Choose(L"选择点位",L"Select a marker");
            window.hint=!pad?Choose(L"滚轮选择     单击确认     Esc 返回游戏",L"Scroll to select     Click to confirm     Esc to return"):
                collect?Choose(L"A 收集     长按 X 一键收集     B 返回游戏",L"A Collect     Hold X for all     B Game"):Choose(L"↑ ↓ 选择     A 查看攻略     B 返回游戏",L"↑ ↓ Select     A Guide     B Game");
            window.notice=collect?Choose(L"选择一个点位并确认完成，每次只保存所选的一个点。",L"Select a marker to mark it as done."):
                nearby?Choose(L"选择附近点位查看攻略。",L"Select a nearby marker to view its guide."):Choose(L"选择地图点位查看攻略。",L"Select a map marker to view its guide.");
            for (auto& p:data.at("candidates")) {
                if (collect) {
                    if (p.value("completed",false)) completed.insert(Key(p));
                    else if (completed.contains(Key(p))) p["completed"]=true;
                }
                Add(p,Origin::Choice,L"");
            }
            if (data.value("hasMore",false)) window.rows.push_back({Choose(L"加载更多点位",L"Load more markers"),L"","more"});
            const auto total=data.at("total").get<size_t>();
            window.summary=Choose(L"已显示 ",L"Showing ")+std::to_wstring(entries.size())+L" / "+std::to_wstring(total)+Choose(L" 个点位",L" markers");
            if (collect) {
                const auto remaining=total-std::min(total,completed.size());
                window.rows.push_back({remaining?Choose(L"一键收集本组全部点位（还有 ",L"Collect all (")+std::to_wstring(remaining)+Choose(L" 个）",L" left)"):
                    Choose(L"本组点位已全部完成",L"All markers collected"),L"","CompleteAll",remaining>0});
            }
        }
        window.Select(index);
    }
    void Menu(bool check) {
        retryAt=0;
        confirm=check;
        window.Reset();
        window.assistantControls=window.routeMenu=true;
        window.title=check?Choose(L"确认跳过",L"Confirm skip"):Choose(L"路线操作",L"Route actions");
        const auto state=Text(route,"navigationStatus");
        const auto status=state=="navigating"?Choose(L"导航中",L"Navigating"):state=="waitingForLocation"?Choose(L"等待同场景有效定位",L"Waiting for a position on this map"):
            state=="finished"?Choose(L"路线目标已处理完毕",L"Route complete"):Choose(L"已暂停",L"Paused");
        window.notice=Wide(Text(route.at("active"),"name"))+L"\n"+
            (check?Choose(L"仅跳过本路线的这个目标，不修改点位完成记录。",L"Skip this target on this route. Completion stays unchanged."):status);
        const auto& current=route.at("currentTarget");
        auto name=Text(current,"name");
        if (Text(current,"stopKind")!="free") name=DisplayLanguage::Term(name);
        if (name.empty()) name=Text(current,"nameId");
        if (name.empty()) name=Text(current,"pointId");
        window.hint=Choose(L"↑ ↓ 选择     A 确认     B 返回",L"↑ ↓ Select     A Confirm     B Return");
        if (check) {
            window.rows.push_back({Choose(L"返回，不跳过",L"Return without skipping"),L"","Back"});
            window.rows.push_back({Choose(L"确认跳过 · ",L"Skip · ")+Wide(name),Choose(L"保留点位完成记录",L"Keep completion unchanged"),"skip",current.is_object()});
        } else {
            const bool live=state=="navigating" || state=="waitingForLocation";
            window.rows.push_back({live?Choose(L"暂停导航",L"Pause navigation"):Choose(L"继续导航",L"Resume navigation"),L"",live?"pause":"resume"});
            window.rows.push_back({Choose(L"跳过当前目标…",L"Skip current target…"),Wide(name),"check",current.is_object()});
            window.rows.push_back({Choose(L"撤销上一次跳过",L"Undo last skip"),L"","undoSkip"});
        }
    }
    void RouteAction(const std::string& action) {
        Json cmd={{"action",action},{"profileId",profile},{"routeId",route.at("active").at("id")},
            {"expectedRevision",route.at("revision")}};
        if (action=="skip") cmd["key"]=route.at("currentTarget").at("key");
        auto result=RoutePlanningService::Command(cmd);
        if (!result.value("accepted",false)) {
            window.Notice(Choose(L"操作未完成。",L"Action failed. ")+Wide(Text(result,"message")));
            window.Draw();
            return;
        }
        if (standalone) returnToDetail=true;
        else Refresh();
    }
    void Mark(const Json& keys) {
        const auto index=window.selected;
        for (const auto& key:keys) completed.insert(key.get<std::string>());
        Render(index);
    }
public:
    ChoiceWindow window;
    Json request;
    bool assistant=false, standalone=false, pad=false, collect=false, nearby=false, close=false, returnToDetail=false;
    bool InMenu() const { return !route.is_null(); }
    bool BeginMenu(const Json& result) {
        if ((!assistant && !standalone) || InMenu()) return false;
        if (!result.value("accepted",false) || Text(result.at("data"),"profileId")!=profile ||
            !result.at("data").at("active").is_object()) {
            window.Notice(Choose(L"当前没有活动路线。",L"No active route.")); window.Draw(); return false;
        }
        listIndex=window.selected;
        route=result.at("data");
        Menu(false);
        return true;
    }
    bool OpenMenu() {
        return BeginMenu(RoutePlanningService::Command({{"action","state"},{"profileId",profile}}));
    }
    GameChoices(Json req,std::uint64_t id,std::function<Json(const Json&)> lookup,decltype(&GetForegroundWindow) current)
        :registration(id),query(std::move(lookup)),foreground(current),request(std::move(req)) {
        assistant=Text(request,"action")=="OpenAssistant";
        standalone=Text(request,"action")=="GuideRouteMenu";
        pad=assistant || standalone || request.value("gamepad",false);
        profile=Text(request,"profileId");
        nearby=request.value("nearbySession",uint64_t{})!=0;
        collect=nearby && Text(request,"intent")=="complete";
    }
    void Read() {
        if (assistant) Refresh();
        else {
            data=Page(0);
            Need(!data.at("candidates").empty());
            Render();
        }
    }
    void Register() {
        DrawItemBase::SetGuideWindow(window.hwnd,{{"assistantGeneration",registration}});
        if (nearby) Nearby("markerBindNearbyCandidates");
    }
    bool Current(const Json& context) const {
        if (Text(context,"profileId")!=profile || request.at("gameHwnd")!=context.at("gameHwnd")) return false;
        return !assistant || (context.value("bigMap",false) && request.at("contextGeneration")==context.at("contextGeneration"));
    }
    void Refresh() {
        std::string anchor;
        const auto index=InMenu()?listIndex:window.selected;
        if (size_t(index)<entries.size()) anchor=Key(entries[index].point);
        auto result=query(request);
        Need(result.value("accepted",false));
        data=std::move(result.at("data"));
        Need(Text(data,"profileId")==profile && data.at("contextGeneration")==request.at("contextGeneration"));
        const bool available=data.value("cursorAvailable",false);
        retryAt=!available && retries<3 ? GetTickCount64()+80 : 0;
        Render();
        for (size_t i=0;i<entries.size();++i)
            if (Key(entries[i].point)==anchor) { window.Select(int(i)); break; }
        StructuredLogger::Record("info","gamepad","native-map-cursor",std::string("available=")+(available?"1":"0")+
            " count="+std::to_string(data.at("cursorCandidates").size())+" retry="+std::to_string(retries));
    }
    void StopRetry() { retryAt=0; }
    bool Retry() {
        if (!retryAt || GetTickCount64()<retryAt || foreground()!=window.hwnd) return false;
        ++retries; Refresh(); return true;
    }
    void Input(const std::string& action) { retryAt=0; window.Input(action); }
    Json Act(const std::string& action) {
        retryAt=0;
        if (action=="Back") {
            if (confirm) Menu(false);
            else if (InMenu()) { returnToDetail=true; if (!standalone) Render(listIndex); }
            else close=true;
        } else if (action=="OpenRouteMenu" && assistant && !InMenu()) OpenMenu();
        else if (action=="check" && InMenu()) Menu(true);
        else if (InMenu() && (action=="pause" || action=="resume" || action=="undoSkip" || (confirm && action=="skip")))
            RouteAction(action);
        else if (action=="more" && !assistant) {
            auto& list=data.at("candidates");
            const auto page=Page(list.size());
            list.insert(list.end(),page.at("candidates").begin(),page.at("candidates").end());
            data["hasMore"]=page.at("hasMore");
            Render(window.selected);
        } else if (action=="CompleteAll" && collect && completed.size()<data.at("total").get<size_t>()) {
            auto saved=Nearby("markerCompleteNearbyAll");
            Mark(saved.at("completed"));
            window.notice=Choose(L"已收集 ",L"Collected ")+std::to_wstring(saved.at("completed").size())+Choose(L" 个，跳过 ",L", skipped ")+
                std::to_wstring(saved.at("skipped").size())+Choose(L" 个，未保存 ",L", failed ")+std::to_wstring(saved.at("failed").size())+Choose(L" 个。",L".");
        } else if (action.starts_with("point") && !InMenu()) {
            const auto index=std::stoul(action.substr(5));
            const auto selection=entries.at(index);
            auto p=selection.point;
            if (selection.origin==Origin::Cursor) {
                Json cmd=p;
                cmd["type"]="resolve";
                cmd["contextGeneration"]=request.at("contextGeneration");
                cmd["assistantGeneration"]=registration;
                cmd["assistantHwnd"]=reinterpret_cast<uintptr_t>(window.hwnd);
                cmd["cursorRevision"]=data.at("cursorRevision");
                auto result=query(cmd);
                Need(result.value("accepted",false));
                p=result.at("data").at("selection");
            } else if (selection.origin==Origin::Choice && nearby) {
                if (collect) {
                    auto saved=Nearby("markerCompleteNearbyCandidate",p);
                    Need(saved.at("point").value("completed",false) && Text(saved.at("point"),"pointId")==Text(p,"pointId") &&
                        Text(saved.at("point"),"stateId")==Text(p,"stateId"));
                    Mark(Json::array({Key(p)}));
                    window.notice=Choose(L"已保存，可继续选择其他点位。",L"Saved. Select another marker to continue.");
                    return nullptr;
                }
                p=Nearby("markerResolveNearbyCandidate",p).at("selection");
            } else {
                auto latest=assistant?query(request).at("data"):Page(index/100*100);
                if (selection.origin==Origin::Route) {
                    Need(latest.at("routeId")==data.at("routeId"));
                    p=latest.at("routeTarget");
                } else {
                    auto& rows=latest.at("candidates");
                    const auto it=std::find_if(rows.begin(),rows.end(),[&](auto& item){return Key(item)==Key(p);});
                    Need(it!=rows.end());
                    p=*it;
                }
            }
            Need(Key(p)==Key(selection.point) && Text(p,"profileId")==profile &&
                Text(p,"sceneName")==Text(selection.point,"sceneName") && foreground()==window.hwnd);
            return p;
        }
        return nullptr;
    }
};
}
