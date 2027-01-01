#pragma once
#include "ChoiceWindow.h"
#include <unordered_set>
#include "Content.h"
#include "../../ImguiDraw/Items/DrawItemBase.h"
#include "../../Runtime/RoutePlanningService.h"

namespace guide {
// 单个活跃点位列表，严格绑定到打开它的游戏窗口与注册代际；不缓存位置也不维护第二份数据库。
class GameChoices {
    enum class Origin { Cursor, Route, Nearby, Choice };
    struct Entry { Origin origin; Json point; };
    std::vector<Entry> entries;
    // 核心可能完成当前页之外的点位；仅在本次候选窗生命周期内暂存已完成键集。
    std::unordered_set<std::string> completed;
    Json data;
    std::uint64_t registration = 0, retryAt = 0;
    unsigned retries = 0;
    std::function<Json(const Json&)> query;
    decltype(&GetForegroundWindow) foreground;
    std::string profile;

    static std::string Key(const Json& p) {
        return Text(p, "stateId") + ":" + (Text(p, "stopKind") == "free" ? "free-route:" + Text(p, "routeId") + ":" : "") + Text(p, "pointId");
    }
    static std::wstring Name(const Json& p) {
        if (Text(p, "stopKind") == "free") {
            const auto local = Text(p, "localName");
            return local.empty() ? Choose(L"自由点", L"Custom point") : Wide(local);
        }
        const auto name = RoutePlanningService::PointName(Text(p, "nameId"));
        return name.empty() ? Choose(L"点位", L"Marker") : Wide(DisplayLanguage::Term(name));
    }
    static std::string IconFor(const Json& p) {
        if (Text(p, "stopKind") == "free") return {};
        const auto nameId = Text(p, "nameId");
        return nameId.empty() ? std::string{} : DrawItemBase::GetExternalIconPath(nameId);
    }

    void Add(const Json& p, Origin source, const wchar_t* tag) {
        if (!p.is_object() || Text(p, "profileId") != profile || Text(p, "pointId").empty()) return;
        if (source != Origin::Cursor && source != Origin::Choice && p.value("completed", true)) return;
        const auto key = Key(p);
        if (std::any_of(entries.begin(), entries.end(), [&](const Entry& row) { return Key(row.point) == key; })) return;

        std::wstring meta = tag;
        const auto level = Text(p, "level");
        if (!level.empty() && level != "0") {
            const auto floor = FloorName(ResourceSnapshotContext::MapDataRoot(), level, !assistant);
            if (assistant) meta += Choose(L"  ·  图层 ", L"  ·  Layer ") + (floor.empty() ? Wide(level) : floor + L" (" + Wide(level) + L")");
            else meta = floor.empty() ? Wide(level) : floor;
        } else if (!assistant) meta.clear();

        auto id = Text(p, "pointId");
        auto suffix = Wide(id.size() > 6 ? id.substr(id.size() - 6) : id);
        const bool done = p.value("completed", false);
        std::wstring label = Name(p);
        if (assistant) {
            if (done) label = Choose(L"已完成 · ", L"Done · ") + label;
            meta += Choose(L"  ·  点位 ", L"  ·  #") + suffix;
        } else {
            if (done) meta = Choose(L"已保存完成 · #", L"Saved · #") + suffix;
            else meta = meta.empty() ? (L"#" + suffix) : (meta + L"  ·  #" + suffix);
        }

        window.rows.push_back({label, meta, "point" + std::to_string(entries.size()), !done || !collect, done, IconFor(p)});
        entries.push_back({source, p});
    }

    Json Nearby(const char* type, Json cmd = Json::object()) const {
        cmd["type"] = type;
        cmd["profileId"] = profile;
        cmd["selectionRevision"] = request.at("selectionRevision");
        cmd["chooserHwnd"] = reinterpret_cast<uintptr_t>(window.hwnd);
        cmd["chooserGeneration"] = registration;
        const auto result = DrawItemBase::HandleMarkerCommand(cmd);
        if (!result.value("accepted", false)) {
            StructuredLogger::Record("info", "guide", "choice-rejected", Text(result, "message"));
            throw std::runtime_error("selection changed");
        }
        return result.at("data");
    }
    Json Page(size_t offset) const {
        return Nearby("markerGetCandidates", {{"offset", offset}, {"limit", 100}});
    }

    void Render(int index = 0, bool preserveFocusVisibility = false, int preservedTop = -1) {
        const bool keepFocus = preserveFocusVisibility ? window.focusVisible : pad;
        window.Reset();
        window.usePad = pad;
        window.focusVisible = keepFocus;
        window.collectMode = collect;
        entries.clear();
        if (assistant) {
            window.assistantControls = true;
            window.title = Choose(L"地图助手", L"Map assistant");
            window.hint = Choose(L"↑ ↓ 选择     A 查看攻略     B 返回游戏", L"↑ ↓ Select     A Guide     B Game");
            for (auto& p : data.at("cursorCandidates")) Add(p, Origin::Cursor, Choose(L"光圈内", L"In cursor"));
            const auto count = entries.size();
            const bool available = data.value("cursorAvailable", false);
            window.prompt = available || Text(data, "cursorMessage").empty();
            // 命中光标内点位时保持极简零废话（每行副标题已标明「光圈内 / 开图前附近」）；仅在未识别光标或无匹配时给出清晰引导。
            window.notice = !window.prompt ? Wide(Text(data, "cursorMessage")) :
                !available ? Choose(L"未识别到游戏手柄光标，请返回大地图对准标记后再按 RB。", L"No controller cursor detected. Aim at a marker on the map and press RB.") :
                count ? L"" :
                Choose(L"光圈内没有当前筛选下的标记。返回地图对准标记后，再按 RB。", L"No matching markers in the cursor. Aim at a marker and press RB.");
            if (!available && !Text(data, "message").empty())
                window.supplement = Wide(Text(data, "message"));
            Add(data.at("routeTarget"), Origin::Route, Choose(L"当前路线目标", L"Route target"));
            if (data.value("nearbyAvailable", false))
                for (auto& p : data.at("candidates")) Add(p, Origin::Nearby, Choose(L"开图前附近", L"Nearby"));
            if (entries.empty()) window.rows.push_back({Choose(L"当前没有可查看的点位", L"No markers to view"), Choose(L"可返回地图重新对准光圈", L"Return to the map and move the cursor"), "", false});
            else window.headerBadge = Choose(L"共 ", L"") + std::to_wstring(entries.size()) + Choose(L" 个", L" items");
        } else {
            window.compact = true;
            window.title = collect ? Choose(L"选择要完成的点位", L"Select marker to complete")
                : Choose(L"选择要查看攻略的点位", L"Select marker for guide");
            window.hint = !pad ? Choose(L"滚轮选择 · 单击确认 · 拖动顶栏调位置 · Esc 返回", L"Scroll · Click · Drag header · Esc") :
                collect ? Choose(L"A 收集     长按 X 一键收集     B 返回游戏", L"A Collect     Hold X for all     B Game")
                : Choose(L"↑ ↓ 选择     A 查看攻略     B 返回游戏", L"↑ ↓ Select     A Guide     B Game");
            window.notice = collect ? Choose(L"连续点击可逐个保存完成，也可底部一键全收。", L"Click markers to complete, or collect all below.") : L"";
            for (auto& p : data.at("candidates")) {
                if (collect) {
                    if (p.value("completed", false)) completed.insert(Key(p));
                    else if (completed.contains(Key(p))) p["completed"] = true;
                }
                Add(p, Origin::Choice, L"");
            }
            if (data.value("hasMore", false)) window.rows.push_back({Choose(L"加载更多点位", L"Load more markers"), L"", "more"});
            const auto total = data.at("total").get<size_t>();
            window.summary = Choose(L"已显示 ", L"Showing ") + std::to_wstring(entries.size()) + L" / " + std::to_wstring(total) + Choose(L" 个点位", L" markers");
            if (collect) {
                const auto remaining = total - std::min(total, completed.size());
                window.headerBadge = Choose(L"剩余 ", L"Left ") + std::to_wstring(remaining) + L" / " + std::to_wstring(total);
                window.rows.push_back({remaining
                    ? Choose(L"一键收集本组全部点位（还有 ", L"Collect all (") + std::to_wstring(remaining) + Choose(L" 个）", L" left)")
                    : Choose(L"本组点位已全部完成", L"All markers collected"), L"", "CompleteAll", remaining > 0});
            } else {
                window.headerBadge = Choose(L"共 ", L"") + std::to_wstring(total) + Choose(L" 个", L" items");
            }
        }
        // 若指定下标已禁用（如刚完成当前点位），优先向后就近寻找未完成列表行，其次向前找，
        // 避免长列表深处完成一项后跳回顶部，且绝不落到底部香槟金 CompleteAll 按钮上。
        const int navCount = (collect && !window.rows.empty() && window.rows.back().action == "CompleteAll")
            ? int(window.rows.size()) - 1 : int(window.rows.size());
        if (navCount > 0) {
            index = std::clamp(index, 0, navCount - 1);
            if (!window.rows[index].enabled) {
                int nearest = -1;
                for (int i = index + 1; i < navCount; ++i)
                    if (window.rows[i].enabled) { nearest = i; break; }
                if (nearest < 0)
                    for (int i = index - 1; i >= 0; --i)
                        if (window.rows[i].enabled) { nearest = i; break; }
                if (nearest >= 0) index = nearest;
            }
        }
        if (preservedTop >= 0) window.RestoreScrollTopRaw(preservedTop);
        window.Select(index, preservedTop >= 0 && !window.focusVisible);
        window.Refit();
    }

    void Mark(const Json& keys) {
        const auto index = window.selected;
        const int prevTop = window.ScrollTop();
        for (const auto& key : keys) completed.insert(key.get<std::string>());
        // 鼠标点选完成点位刷新列表时保持当前焦点可见态与滚动偏移，不强制重新点亮手柄象牙白焦点板或跳回顶部。
        Render(index, true, prevTop);
    }

public:
    ChoiceWindow window;
    Json request;
    bool assistant = false, pad = false, collect = false, nearby = false, close = false;
    GameChoices(Json req, std::uint64_t id, std::function<Json(const Json&)> lookup, decltype(&GetForegroundWindow) current)
        : registration(id), query(std::move(lookup)), foreground(current), request(std::move(req)) {
        assistant = Text(request, "action") == "OpenAssistant";
        pad = assistant || request.value("gamepad", false);
        profile = Text(request, "profileId");
        nearby = request.value("nearbySession", uint64_t{}) != 0;
        collect = nearby && Text(request, "intent") == "complete";
    }
    void Read() {
        if (assistant) Refresh();
        else {
            data = Page(0);
            Need(!data.at("candidates").empty());
            Render();
        }
    }
    void Register() {
        DrawItemBase::SetGuideWindow(window.hwnd, {{"assistantGeneration", registration}});
        if (nearby) Nearby("markerBindNearbyCandidates");
    }
    bool Current(const Json& context) const {
        if (Text(context, "profileId") != profile || request.at("gameHwnd") != context.at("gameHwnd")) return false;
        return !assistant || (context.value("bigMap", false) && request.at("contextGeneration") == context.at("contextGeneration"));
    }
    void Refresh() {
        std::string anchor;
        const auto index = window.selected;
        if (size_t(index) < entries.size()) anchor = Key(entries[index].point);
        auto result = query(request);
        Need(result.value("accepted", false));
        data = std::move(result.at("data"));
        Need(Text(data, "profileId") == profile && data.at("contextGeneration") == request.at("contextGeneration"));
        const bool available = data.value("cursorAvailable", false);
        retryAt = !available && retries < 3 ? GetTickCount64() + 80 : 0;
        Render();
        for (size_t i = 0; i < entries.size(); ++i)
            if (Key(entries[i].point) == anchor) { window.Select(int(i)); break; }
        StructuredLogger::Record("info", "gamepad", "native-map-cursor", std::string("available=") + (available ? "1" : "0") +
            " count=" + std::to_string(data.at("cursorCandidates").size()) + " retry=" + std::to_string(retries));
    }
    void StopRetry() { retryAt = 0; }
    bool Retry() {
        if (!retryAt || GetTickCount64() < retryAt || foreground() != window.hwnd) return false;
        ++retries; Refresh(); return true;
    }
    void Input(const std::string& action) { retryAt = 0; window.Input(action); }
    Json Act(const std::string& action) {
        retryAt = 0;
        if (action == "Back") {
            close = true;
        } else if (action == "more" && !assistant) {
            auto& list = data.at("candidates");
            const auto page = Page(list.size());
            list.insert(list.end(), page.at("candidates").begin(), page.at("candidates").end());
            data["hasMore"] = page.at("hasMore");
            Render(window.selected);
        } else if (action == "CompleteAll" && collect && completed.size() < data.at("total").get<size_t>()) {
            auto saved = Nearby("markerCompleteNearbyAll");
            Mark(saved.at("completed"));
            window.notice = Choose(L"已收集 ", L"Collected ") + std::to_wstring(saved.at("completed").size()) + Choose(L" 个，跳过 ", L", skipped ") +
                std::to_wstring(saved.at("skipped").size()) + Choose(L" 个，未保存 ", L", failed ") + std::to_wstring(saved.at("failed").size()) + Choose(L" 个。", L".");
        } else if (action.starts_with("point")) {
            const auto index = std::stoul(action.substr(5));
            const auto selection = entries.at(index);
            auto p = selection.point;
            if (selection.origin == Origin::Cursor) {
                Json cmd = p;
                cmd["type"] = "resolve";
                cmd["contextGeneration"] = request.at("contextGeneration");
                cmd["assistantGeneration"] = registration;
                cmd["assistantHwnd"] = reinterpret_cast<uintptr_t>(window.hwnd);
                cmd["cursorRevision"] = data.at("cursorRevision");
                auto result = query(cmd);
                Need(result.value("accepted", false));
                p = result.at("data").at("selection");
            } else if (selection.origin == Origin::Choice && nearby) {
                if (collect) {
                    auto saved = Nearby("markerCompleteNearbyCandidate", p);
                    Need(saved.at("point").value("completed", false) && Text(saved.at("point"), "pointId") == Text(p, "pointId") &&
                        Text(saved.at("point"), "stateId") == Text(p, "stateId"));
                    Mark(Json::array({Key(p)}));
                    window.notice = Choose(L"已保存，可继续选择其他点位。", L"Saved. Select another marker to continue.");
                    return nullptr;
                }
                p = Nearby("markerResolveNearbyCandidate", p).at("selection");
            } else {
                auto latest = assistant ? query(request).at("data") : Page(index / 100 * 100);
                if (selection.origin == Origin::Route) {
                    Need(latest.at("routeId") == data.at("routeId"));
                    p = latest.at("routeTarget");
                } else {
                    auto& rows = latest.at("candidates");
                    const auto it = std::find_if(rows.begin(), rows.end(), [&](auto& item) { return Key(item) == Key(p); });
                    Need(it != rows.end());
                    p = *it;
                }
            }
            Need(Key(p) == Key(selection.point) && Text(p, "profileId") == profile &&
                Text(p, "sceneName") == Text(selection.point, "sceneName") && foreground() == window.hwnd);
            return p;
        }
        return nullptr;
    }
};
} // namespace guide
