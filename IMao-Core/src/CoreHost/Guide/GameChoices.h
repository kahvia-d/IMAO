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
    static std::string Key(const Json& p) {
        return Text(p,"stateId")+":"+(Text(p,"stopKind")=="free"?"free-route:"+Text(p,"routeId")+":" : "")+Text(p,"pointId");
    }
    static std::wstring Name(const Json& p) {
        if (Text(p,"stopKind")=="free") {
            const auto local=Text(p,"localName");
            return local.empty()?L"自由点":Wide(local);
        }
        const auto name=RoutePlanningService::PointName(Text(p,"nameId"));
        return name.empty()?L"点位":Wide(name);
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
            if (assistant) meta+=L"  ·  图层 "+(floor.empty()?Wide(level):floor+L" ("+Wide(level)+L")");
            else meta=floor.empty()?Wide(level):floor;
        } else if (!assistant) meta.clear();
        auto id=Text(p,"pointId");
        auto suffix=Wide(id.size()>6?id.substr(id.size()-6):id);
        const bool done=p.value("completed",false);
        std::wstring label=(done?L"已完成  ·  ":L"")+Name(p);
        if (assistant) meta+=L"  ·  点位 "+suffix;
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
            window.title=L"地图助手";
            window.hint=L"↑ ↓ 选择     A 查看攻略     Y 路线     B 返回游戏";
            for (auto& p:data.at("cursorCandidates")) Add(p,Origin::Cursor,L"光圈内");
            const auto count=entries.size();
            window.notice=!data.value("cursorAvailable",false)?Wide(Text(data,"cursorMessage")):
                count?L"光圈内有 "+std::to_wstring(count)+L" 个点位。详情页按住 A 0.6 秒完成或撤销。":
                L"光圈内没有可见标记。返回地图对准点位后再按 RB。";
            Add(data.at("routeTarget"),Origin::Route,L"当前路线目标");
            if (data.value("nearbyAvailable",false))
                for (auto& p:data.at("candidates")) Add(p,Origin::Nearby,L"开图前附近");
            if (entries.empty()) window.rows.push_back({L"当前没有可查看的点位",L"可返回地图重新对准光圈","",false});
        } else {
            window.compact=true;
            window.title=L"选择点位";
            window.hint=!pad?L"滚轮选择     单击确认     Esc 返回游戏":
                collect?L"A 收集     长按 X 一键收集     B 返回游戏":L"↑ ↓ 选择     A 查看攻略     B 返回游戏";
            window.notice=collect?L"选择一个点位并确认完成，每次只保存所选的一个点。":
                nearby?L"选择附近点位查看攻略。":L"选择地图点位查看攻略。";
            for (auto& p:data.at("candidates")) {
                if (collect) {
                    if (p.value("completed",false)) completed.insert(Key(p));
                    else if (completed.contains(Key(p))) p["completed"]=true;
                }
                Add(p,Origin::Choice,L"");
            }
            if (data.value("hasMore",false)) window.rows.push_back({L"加载更多点位",L"","more"});
            const auto total=data.at("total").get<size_t>();
            window.summary=L"已显示 "+std::to_wstring(entries.size())+L" / "+std::to_wstring(total)+L" 个点位";
            if (collect) {
                const auto remaining=total-std::min(total,completed.size());
                window.rows.push_back({remaining?L"一键收集本组全部点位（还有 "+std::to_wstring(remaining)+L" 个）":
                    L"本组点位已全部完成",L"","CompleteAll",remaining>0});
            }
        }
        window.Select(index);
    }
    void Menu(bool check) {
        retryAt=0;
        if (route.is_null()) {
            auto result=RoutePlanningService::Command({{"action","state"},{"profileId",profile}});
            if (!result.value("accepted",false) || !result.at("data").at("active").is_object()) {
                window.notice=L"当前没有活动路线。"; window.Draw(); return;
            }
            route=result.at("data");
        }
        confirm=check;
        window.Reset();
        window.title=check?L"确认跳过":L"路线操作";
        window.notice=Wide(Text(route.at("active"),"name"));
        window.hint=L"↑ ↓ 选择     A 确认     B 返回";
        if (check) {
            window.rows.push_back({L"返回，不跳过",L"","Back"});
            window.rows.push_back({L"跳过 "+Wide(Text(route.at("currentTarget"),"name")),L"保留点位完成记录","skip"});
        } else {
            auto state=Text(route,"navigationStatus");
            const bool live=state=="navigating" || state=="waitingForLocation";
            window.rows.push_back({live?L"暂停导航":L"继续导航",L"",live?"pause":"resume"});
            window.rows.push_back({L"跳过当前目标…",Wide(Text(route.at("currentTarget"),"name")),"check",route.at("currentTarget").is_object()});
            window.rows.push_back({L"撤销上一次跳过",L"","undoSkip"});
        }
    }
    void RouteAction(const std::string& action) {
        Json cmd={{"action",action},{"profileId",profile},{"routeId",route.at("active").at("id")},
            {"expectedRevision",route.at("revision")}};
        if (action=="skip") cmd["key"]=route.at("currentTarget").at("key");
        auto result=RoutePlanningService::Command(cmd);
        if (!result.value("accepted",false)) {
            window.notice=L"操作未完成。"+Wide(Text(result,"message"));
            window.Draw();
            return;
        }
        Refresh();
    }
    void Mark(const Json& keys) {
        const auto index=window.selected;
        for (const auto& key:keys) completed.insert(key.get<std::string>());
        Render(index);
    }
public:
    ChoiceWindow window;
    Json request;
    bool assistant=false, pad=false, collect=false, nearby=false, close=false, returnToDetail=false;
    bool InMenu() const { return !route.is_null(); }
    GameChoices(Json req,std::uint64_t id,std::function<Json(const Json&)> lookup,decltype(&GetForegroundWindow) current)
        :registration(id),query(std::move(lookup)),foreground(current),request(std::move(req)) {
        assistant=Text(request,"action")=="OpenAssistant";
        pad=assistant || request.value("gamepad",false);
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
        if (!InMenu() && size_t(window.selected)<entries.size()) anchor=Key(entries[window.selected].point);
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
            else if (InMenu()) { returnToDetail=true; Render(); }
            else close=true;
        } else if (action=="OpenRouteMenu" && assistant && !InMenu()) Menu(false);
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
            window.notice=L"已收集 "+std::to_wstring(saved.at("completed").size())+L" 个，跳过 "+
                std::to_wstring(saved.at("skipped").size())+L" 个，未保存 "+std::to_wstring(saved.at("failed").size())+L" 个。";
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
                    window.notice=L"已保存，可继续选择其他点位。";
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
