#include "../../Runtime/OverlayUiScale.h"
#include "../../Runtime/MarkerPopoverLayout.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "DrawMarkerInteraction.h"
#include "../../Runtime/GameCaptureTarget.h"
#include "../../Runtime/OverlayWindowBounds.h"
#include "../../Runtime/MarkerLayout.h"
#include "../../Runtime/StructuredLogger.h"
#include "../../Diagnostics/Diagnostics.h"
#include "../../Runtime/RoutePlanningService.h"
#include "../../Runtime/HandDrawnRoute.h"
#include "../../Runtime/HandRouteInput.h"
#include "../Routes/DrawFreePointBadge.h"
#include "../../Runtime/RouteGeometry.h"
#include "../../Runtime/RouteLayerPolicy.h"
#include "../../Runtime/PlanningEscapeKey.h"
#include "../../Runtime/GuideHotkeyRouting.h"
#include "../../Runtime/RuntimeHotkeys.h"
#include "../../Runtime/MarkerGuideProtocol.h"
#include "../../Runtime/LayeredMapState.h"
#include "../../Runtime/OverlayPacing.h"
#include "../../Runtime/IsolationSwitches.h"
#include "../../Runtime/RouteGamepadBridge.h"
#include "../../Runtime/RouteGamepadControls.h"
#include "../../Runtime/RouteToolbarNavigation.h"
#include "../../Runtime/RoutePointSelectionInput.h"
#include "../../Runtime/GamepadContext.h"
#include "../../Runtime/GamepadCursorTargets.h"
#include "../../Runtime/GamepadCursorGeometry.h"
#include "../../Runtime/MapToolsBridge.h"
#include "../InteractiveInterface/RuntimeStatusBar.h"
#include <cfloat>
#include "../../Coordinate/locationCalculator/RelativeCoordinates.h"
#include <chrono>
#include <array>
#include <deque>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>

#include "../../Runtime/DisplayLanguage.h"

namespace {
ImVec2 ScaledSize(OverlayUiScale::Part part, const char* text) {
    return OverlayTextFont::For(text)->CalcTextSizeA(15*OverlayUiScale::Frame(part),FLT_MAX,0,text);
}
void ScaledText(ImDrawList* draw, OverlayUiScale::Part part, ImVec2 position, ImU32 color, const char* text) {
    draw->AddText(OverlayTextFont::For(text),15*OverlayUiScale::Frame(part),position,color,text);
}

using Clock = std::chrono::steady_clock;
HWND game = nullptr;
HHOOK mouseHook = nullptr;
HHOOK keyboardHook = nullptr;
AutoRoute::PlanningEscapeKey escapeKey;
std::array<AutoRoute::PlanningEscapeKey, 256> guideKeys;
// 跳过键与图片键的"这一次按下归谁"。抬起必须按它放行/吞掉，见 GuideHotkeyRouting.h。
AutoRoute::GuideKeyOwnership guideKeyOwnership;
std::deque<nlohmann::json> guideRequests;
bool mapInteractive = false;
bool escapeWasDown = false;
bool ordinaryEscapeRequested = false;
// Sum of the time DrawIcon spent resolving or loading an icon texture. Monotonic, so a caller
// that brackets its own icons reads exactly their share of it instead of everyone's.
std::uint64_t iconTextureLookupMicros = 0;
struct PlanningEscapeRequest {
    bool cancelOnly = false;
    std::string profile;
    int scene = 0;
    std::uint64_t generation = 0;
};
std::optional<PlanningEscapeRequest> planningEscapeRequested;
// Escape was pressed while a route was being drawn by hand. Handled on the render frame so the
// command goes through the same path as every other route action.
bool handEscapeRequested = false;
std::optional<nlohmann::json> dismissRequested;
// Unlike the visual highlight, this identity survives missing/occluded map frames.
std::uint64_t nextMapSelectionId = 0, activeMapSelectionId = 0;
void RequestDismiss(const char* reason) {
    auto event = DrawItemBase::VisibleGuideWindow();
    if (activeMapSelectionId) event = {{"mapSelectionId",activeMapSelectionId}};
    event["reason"] = reason;
    dismissRequested = std::move(event);
}
Clock::time_point regionsAt{};
std::vector<MarkerHitRegion> regions;
RECT hitClientRect{};
struct Capture {
    bool owned = false, cancelled = false, planning = false;
    bool keepCanvas = false;
    std::string target, profile, routeId, routeTarget;
    int scene = 0;
    std::uint64_t generation = 0;
    MarkerClickTracker tracker;
};
Capture leftCapture, rightCapture;
struct Click {
    std::string target;
    bool right;
    POINT position;
    std::string profile, routeId, routeTarget;
    int scene = 0;
    std::uint64_t generation = 0;
    bool planning = false, gamepad = false, keepCanvas = false, retainOnFocusLoss = false,
        fromToolsGamepad = false;
};
std::deque<Click> clicks;
// Set while a route is being drawn by hand. A click on the big map then records a point instead of
// being passed through to the game, which is why this is checked before the pass-through branches.
bool handDrawMode = false;
bool monsterIconsExpanded=false;
bool handFarmPrompt=false;
std::uint64_t handFarmPromptGeneration=0;
std::string context, expanded, selected, hoverGroup;
std::string displayedProfile;
std::string displayedRouteId, displayedRouteTarget;
Clock::time_point hoverAt{};
std::vector<std::string> expandedMembers;
std::size_t listPage = 0;
std::size_t expandedPageSize = 8;

// This binding is the pose actually drawn, not the latest localization result.
// A gesture retains its own copy until mouse-up and never changes completion.
struct PlanningBinding {
    PresentedOverlayFrame presented;
    POINT origin{};
    RECT rect{};
    std::string profile, tool;
    int scene = 0;
    std::uint64_t generation = 0, revision = 0;
    std::uint64_t toolsSession = 0, toolsInputRevision = 0, toolsLayoutRevision = 0;
    std::uint64_t filterRevision = 0;
    bool enabled = false, valid = false;
    std::vector<ItemDatas> candidates;
    std::vector<Coordinate> positions;
    std::unordered_set<std::string> selectedKeys;
    MarkerHitRegion panel;
};
PlanningBinding planningBinding;
struct HandMouseGesture {
    bool active=false,cancelled=false;
    PlanningBinding binding;
    std::uint64_t revision=0;
    std::string sourceHit,fromNode;
    AutoRoute::HandPointerGesture pointer;
    Coordinate current;
};
HandMouseGesture handMouse;
AutoRoute::HandDeleteConfirmation handDelete;
bool handBackspaceOwned=false;
std::uint64_t handDeleteGeneration=0,handDeleteFilterRevision=0;
std::string handDeleteProfile;
std::unordered_map<std::string,std::string> renderedHandHits;
std::uint64_t renderedHandRevision=0;
RoutePlanningView renderedHandView;
std::deque<nlohmann::json> handCommands;
std::string HandNodeAtHit(const std::string& hit,const RoutePlanningView& view) {
    if(!view.handDraft||!view.handDraft->handEditor)return {};
    const auto& editor=*view.handDraft->handEditor;
    constexpr const char* prefix="route:hand:node:";
    if(hit.starts_with(prefix)) {const auto id=hit.substr(std::string(prefix).size());return AutoRoute::FindHandNode(editor,id)?id:std::string{};}
    if(hit.starts_with("p:")||hit.starts_with("g:"))
        for(const auto& node:editor.nodes)if(AutoRoute::Key(node.point)==hit.substr(2))return node.id;
    return {};
}
bool SamePlanningView(const PlanningBinding& frozen,const PlanningBinding& current);
bool SameHandView(const PlanningBinding& frozen,const PlanningBinding& current) {
    auto copy=current;copy.enabled=true;copy.revision=frozen.revision;
    auto original=frozen;original.enabled=true;
    return SamePlanningView(original,copy);
}
struct PlanningGesture {
    bool active = false, cancelled = false;
    std::string tool, clickTarget;
    PlanningBinding binding;
    std::vector<Coordinate> path;
    Coordinate current;
    std::uint64_t pathRevision = 0, previewRevision = std::numeric_limits<std::uint64_t>::max();
    std::vector<std::size_t> previewMatches;
};
PlanningGesture gesture;
std::optional<PlanningGesture> pendingGesture;
std::string planningNotice;
std::optional<bool> autoReplanPending;
std::optional<bool> gapFillPending;
Clock::time_point gapFillRequestedAt;
std::uint64_t observedGapFilterRevision=0;
Clock::time_point autoReplanRequestedAt{};
// The last farming batch this toolbar has shown. A farming completion is the one change
// the player did not ask for, so its sentence has to be shown even when a leftover notice is
// already occupying the line.
std::uint64_t observedFarmNoticeSerial = 0;
std::uint64_t routeGamepadSession = 0;
RouteGamepadControls routeGamepadControls;
bool routeGamepadCursorMode = false;
Coordinate routeGamepadCursor;
std::string routeGamepadSelected, routeGamepadToolbarSignature, routeGamepadRequestedTool;
std::uint64_t toolsSession = 0, toolsInputRevision = 0;
RouteGamepadControls toolsControls;
Coordinate toolsCursor;
bool toolsCursorVisible = false;

bool ToolsFocused() { return game && MapToolsBridge::Shared().FocusedHost(game, DrawItemBase::MarkerProfile()); }
bool GuideBrowsing(HWND foreground = GetForegroundWindow()) {
    if (!game || !foreground || planningBinding.enabled || handDrawMode || displayedProfile.empty()) return false;
    const auto guide = DrawItemBase::VisibleGuideWindow();
    RECT client{};
    return guide.value("hwnd", std::uint64_t{}) == reinterpret_cast<std::uintptr_t>(foreground) &&
        guide.value("profileId", "") == displayedProfile && displayedProfile == DrawItemBase::MarkerProfile() &&
        GameCaptureTarget::Client(game, client);
}
bool ToolsCanvasFocused() {
    const auto state = MapToolsBridge::Shared().Read(DrawItemBase::MarkerProfile());
    return state.canvasReady && ToolsFocused() && state.sessionId == planningBinding.toolsSession &&
        state.inputRevision == planningBinding.toolsInputRevision && state.layoutRevision == planningBinding.toolsLayoutRevision;
}
MarkerHitRegion ToolsPanel(const MapToolsBridge::State& state, POINT origin) {
    if (!state.registered) return {};
    RECT actual{};
    const auto host = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(state.hostHwnd));
    if (!IsWindowVisible(host) || IsIconic(host) ||
        !OverlayWindowBounds::ToolPanel(host, state.bounds, actual)) return {};
    return {static_cast<double>(actual.left - origin.x), static_cast<double>(actual.top - origin.y),
        static_cast<double>(actual.right - origin.x), static_cast<double>(actual.bottom - origin.y), {}};
}

bool RouteGamepadFocused() { return RouteGamepadBridge::Shared().FocusedHost(game); }
void CancelRouteGamepad(const std::string& reason);

Coordinate MapImageToScreen(const PlanningBinding& binding, const Coordinate& point) {
    const auto& source = *binding.presented.source;
    return binding.presented.motion.Apply({source.mapMotion.screenCenter.x +
        (point.x - source.viewportCenter.x) * source.mapMotion.pixelsPerUnit,
        source.mapMotion.screenCenter.y + (point.y - source.viewportCenter.y) * source.mapMotion.pixelsPerUnit});
}
Coordinate ScreenToMapImage(const PlanningBinding& binding, const Coordinate& point) {
    const auto& source = *binding.presented.source;
    const auto captured = binding.presented.motion.Inverse(point);
    return {source.viewportCenter.x + (captured.x - source.mapMotion.screenCenter.x) / source.mapMotion.pixelsPerUnit,
        source.viewportCenter.y + (captured.y - source.mapMotion.screenCenter.y) / source.mapMotion.pixelsPerUnit};
}
bool SamePlanningView(const PlanningBinding& frozen, const PlanningBinding& current) {
    if (!frozen.valid || !current.valid || !current.enabled || !current.presented.Fresh() ||
        frozen.profile != current.profile || frozen.scene != current.scene || frozen.generation != current.generation ||
        frozen.revision != current.revision || frozen.origin.x != current.origin.x || frozen.origin.y != current.origin.y ||
        frozen.tool != current.tool || frozen.filterRevision != current.filterRevision ||
        current.filterRevision != DrawItemBase::MarkerFilterRevision() || frozen.toolsSession != current.toolsSession ||
        frozen.toolsInputRevision != current.toolsInputRevision || frozen.toolsLayoutRevision != current.toolsLayoutRevision ||
        frozen.rect.right != current.rect.right || frozen.rect.bottom != current.rect.bottom ||
        frozen.panel.left != current.panel.left || frozen.panel.top != current.panel.top ||
        frozen.panel.right != current.panel.right || frozen.panel.bottom != current.panel.bottom ||
        frozen.presented.source->mapMotion.generation != current.presented.source->mapMotion.generation) return false;
    // New source frames are expected during a long gesture. Only a real change
    // to the displayed projection invalidates its frozen point positions.
    for (const Coordinate point : {Coordinate(0, 0), Coordinate(frozen.rect.right, 0),
        Coordinate(0, frozen.rect.bottom), Coordinate(frozen.rect.right, frozen.rect.bottom)}) {
        const auto projected = MapImageToScreen(current, ScreenToMapImage(frozen, point));
        if (std::hypot(projected.x - point.x, projected.y - point.y) > 4.0) return false;
    }
    return true;
}
void CancelGesture() {
    handMouse.cancelled=true;handDelete.Reset();
    if (gesture.active) gesture.cancelled = true;
    pendingGesture.reset();
}
void UpdateGesture(POINT desktop) {
    if (!gesture.active || gesture.cancelled) return;
    if (!SamePlanningView(gesture.binding, planningBinding)) { gesture.cancelled = true; return; }
    const Coordinate next = {std::clamp(static_cast<double>(desktop.x - gesture.binding.origin.x), 0.0, static_cast<double>(gesture.binding.rect.right)),
        std::clamp(static_cast<double>(desktop.y - gesture.binding.origin.y), 0.0, static_cast<double>(gesture.binding.rect.bottom))};
    if (next.x != gesture.current.x || next.y != gesture.current.y) ++gesture.pathRevision;
    gesture.current = next;
    if (gesture.tool == "lasso" && std::hypot(gesture.current.x - gesture.path.back().x, gesture.current.y - gesture.path.back().y) >= 2.0) {
        if (gesture.path.size() >= 8192) { gesture.cancelled = true; planningNotice = DisplayLanguage::Choose("套索过长，请分次圈选", "Lasso is too long. Select in smaller groups."); }
        else gesture.path.push_back(gesture.current);
    }
}
std::vector<Coordinate> GesturePolygon(const PlanningGesture& value) {
    if (value.path.empty()) return {};
    if (value.tool == "box") {
        const auto a = value.path.front(), b = value.current;
        if (std::hypot(a.x - b.x, a.y - b.y) < 6.0 || std::abs(a.x - b.x) < 1.0 || std::abs(a.y - b.y) < 1.0) return {};
        return {{a.x, a.y}, {b.x, a.y}, {b.x, b.y}, {a.x, b.y}};
    }
    if (value.tool != "lasso" || value.path.size() < 3) return {};
    auto polygon = value.path;
    if (std::hypot(value.current.x - polygon.back().x, value.current.y - polygon.back().y) > 0.1) polygon.push_back(value.current);
    double travel = 0;
    for (std::size_t i = 1; i < polygon.size(); ++i) travel += std::hypot(polygon[i].x - polygon[i - 1].x, polygon[i].y - polygon[i - 1].y);
    return travel >= 6.0 ? polygon : std::vector<Coordinate>{};
}

std::vector<std::size_t> GestureMatches(const PlanningGesture& value, const std::vector<Coordinate>& polygon) {
    if (polygon.empty()) return {};
    double left = polygon[0].x, right = left, top = polygon[0].y, bottom = top;
    for (const auto point : polygon) { left = std::min(left, point.x); right = std::max(right, point.x); top = std::min(top, point.y); bottom = std::max(bottom, point.y); }
    std::vector<std::size_t> matches;
    for (std::size_t i = 0; i < value.binding.positions.size(); ++i) {
        const auto point = value.binding.positions[i];
        if (point.x >= left && point.x <= right && point.y >= top && point.y <= bottom && AutoRoute::PointInPolygon(point, polygon)) matches.push_back(i);
    }
    return matches;
}

void PlanningResult(const nlohmann::json& result) {
    planningNotice = result.value("accepted", false) ? std::string{} : result.value("message", DisplayLanguage::Choose("操作未完成", "Action incomplete"));
}
nlohmann::json PlanningContext(const PlanningBinding& binding) {
    return {{"profileId", binding.profile}, {"expectedSceneId", binding.scene}, {"expectedGeneration", binding.generation},
        {"expectedRevision", binding.revision}};
}
nlohmann::json PlanningContext(const Click& click) {
    return {{"profileId", click.profile}, {"expectedSceneId", click.scene}, {"expectedGeneration", click.generation}};
}

const std::string& DisplayName(const std::string& id) {
    static const auto names = [] {
        std::unordered_map<std::string, std::string> result;
        for (const auto* source : {&DrawItemBase::itemsJsonData_World, &DrawItemBase::itemsJsonData_Tethys,
            &DrawItemBase::itemsJsonData_Fabricatorium, &DrawItemBase::itemsJsonData_Avinoleum,
            &DrawItemBase::itemsJsonData_Lahai, &DrawItemBase::itemsJsonData_LowerVault,
            &DrawItemBase::itemsJsonData_Darkplain, &DrawItemBase::itemsJsonData_TimeRiftRuins,
            &DrawItemBase::itemsJsonData_MengshuTianluo}) {
            if (!source->is_array()) continue;
            for (const auto& category : *source) result[category.value("id", "")] = DisplayLanguage::Term(category.value("name", DisplayLanguage::Choose("标记", "Marker")));
        }
        return result;
    }();
    static const std::string unknown = DisplayLanguage::Choose("标记", "Marker");
    const auto name = names.find(id);
    return name == names.end() ? unknown : name->second;
}

std::string Hit(double x, double y) {
    for (auto entry = regions.rbegin(); entry != regions.rend(); ++entry) {
        if (!entry->Contains(x, y)) continue;
        if (entry->key == "maptools:open" && std::hypot(x - (entry->left + entry->right) / 2,
            y - (entry->top + entry->bottom) / 2) > (entry->right - entry->left) / 2) continue;
        return entry->key;
    }
    return {};
}

void SnapRouteCursorToNearest(double& x, double& y, POINT origin, double width, double height) {
    std::vector<RouteSnapPoint> candidates;
    candidates.reserve(regions.size());
    for (const auto& region : regions) {
        auto target = RouteSnapSelectionTarget(region.key);
        if (!target.empty()) candidates.push_back({std::move(target),
            (region.left + region.right) / 2, (region.top + region.bottom) / 2});
    }
    if (const auto nearest = NearestRouteSnapPoint(candidates, origin.x + x, origin.y + y)) {
        x = std::clamp(nearest->x - origin.x, 0.0, width);
        y = std::clamp(nearest->y - origin.y, 0.0, height);
    }
}

LRESULT CALLBACK KeyboardProcedure(int code, WPARAM message, LPARAM value) {
    if (code != HC_ACTION) return CallNextHookEx(keyboardHook, code, message, value);
    const auto& info = *reinterpret_cast<KBDLLHOOKSTRUCT*>(value);
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
    if (!down && !up) return CallNextHookEx(keyboardHook, code, message, value);
    const bool focused = DrawItemBase::IsMarkerGameFocused(game);
    const auto& handView = renderedHandView;
    const bool handInput = AutoRoute::HandDrawingInputAllowed(handView.handDrawnActive||handView.handDrawnTypeChoosing,
        handView.handDrawnTypeChoosing?handView.sceneId:handView.handDrawnSceneId, planningBinding.scene, focused,
        mapInteractive && planningBinding.valid && planningBinding.presented.Fresh() &&
        planningBinding.profile == handView.profileId && handView.profileId == DrawItemBase::MarkerProfile());
    if(info.vkCode==VK_BACK) {
        const auto filterRevision=DrawItemBase::MarkerFilterRevision();
        if(handDeleteGeneration!=handView.generation||handDeleteFilterRevision!=filterRevision||handDeleteProfile!=handView.profileId)handDelete.Reset();
        handDeleteGeneration=handView.generation;handDeleteFilterRevision=filterRevision;handDeleteProfile=handView.profileId;
        if(up){handDelete.Up();const bool owned=handBackspaceOwned;handBackspaceOwned=false;if(owned)return 1;}
        if(down&&handInput&&handView.handDrawnActive) {
            POINT cursor{};GetCursorPos(&cursor);const auto node=HandNodeAtHit(Hit(cursor.x,cursor.y),handView);
            if(!node.empty()||handBackspaceOwned) {
                handBackspaceOwned=true;
                if(handDelete.Down(node,handView.handRevision,Clock::now())) {
                    if(handCommands.size()<16)handCommands.push_back({{"action","handRemove"},{"nodeId",node},
                        {"profileId",handView.profileId},{"expectedSceneId",handView.handDrawnSceneId},
                        {"expectedGeneration",handView.generation},{"expectedHandRevision",handView.handRevision}});
                } else if(handDelete.Armed())planningNotice=DisplayLanguage::Choose("再次操作就会删除哦", "Repeat to delete");
                return 1;
            }
        }
        if(down&&handBackspaceOwned)return 1;
        if(!handInput)handDelete.Reset();
    }
    // While a route is being drawn by hand, Escape belongs to the drawing. It is claimed here, before
    // anything else can decide, because the fallback further down only claims Escape when the
    // planning canvas is interactive — and letting it through closes the game's own big map, which is
    // exactly what "Escape to leave the drawing" must not do.
    if (info.vkCode == VK_ESCAPE && handInput) {
        if (down) handEscapeRequested = true;
        return 1;
    }
    // Confirmed editor operations are queued for the render thread; hook callbacks never persist routes.
    if (down && info.vkCode == 'Z' && (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && handInput) {
        handDelete.Reset();
        if(handCommands.size()<16)handCommands.push_back({{"action","handUndo"},{"profileId",handView.profileId},
            {"expectedSceneId",handView.handDrawnSceneId},{"expectedGeneration",handView.generation},{"expectedHandRevision",handView.handRevision}});
        return 1;
    }
    // 自动重复跟踪表按虚拟键码索引，所以**任何**用它之前都要先挡住越界的键。
    // 低层键盘钩子会送来媒体键(0xAD)、浏览器键(0xAB)、输入法键(0xE5) 这类大于 255 的 vkCode；
    // 图片键那一段原来是先索引、后检查（检查在下面 `if (info.vkCode != VK_ESCAPE)` 里），
    // 今天因为只放行 13/27 而侥幸不可达——把检查提到最前面，这个形状就不再靠运气。
    if (info.vkCode != VK_ESCAPE && info.vkCode >= guideKeys.size())
        return CallNextHookEx(keyboardHook, code, message, value);
    // 图片键（Enter 放大/退出大图、ESC 退出大图）是固定按键，不进可配置绑定表，所以单独判定。
    // 归属规则是一条纯函数（GuideHotkeyRouting.h）：攻略可见 + 游戏或攻略在前台；ESC 额外要求
    // **大图正开着**，否则会把大地图的"取消手势/回到平移"吃掉。这里不再加任何别的条件。
    const auto pictureKey = AutoRoute::ClassifyGuidePictureKey(static_cast<int>(info.vkCode));
    if (pictureKey != AutoRoute::GuidePictureKeyKind::None) {
        const auto pictureGuide = DrawItemBase::VisibleGuideWindow();
        const bool pictureGuideVisible = !pictureGuide.empty();
        const bool pictureGuideFocused = pictureGuideVisible && GetForegroundWindow() ==
            reinterpret_cast<HWND>(static_cast<std::uintptr_t>(pictureGuide.value("hwnd", std::uint64_t{0})));
        const bool pictureModifiers = (GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_MENU) & 0x8000) ||
            (GetAsyncKeyState(VK_SHIFT) & 0x8000) || (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
        // 归属只由"第一次按下"决定：此后这个键的自动重复与抬起都跟着它走。
        // 一次按下对应一次开关——自动重复消息不是新的一次。
        const bool pictureFirstDown = down && !guideKeys[info.vkCode].IsPressed();
        guideKeyOwnership.picture = AutoRoute::RecordGuideKeyDown(guideKeyOwnership.picture, pictureFirstDown,
            !pictureModifiers && AutoRoute::GuidePictureKeyOwned(pictureKey, pictureGuideVisible,
                pictureGuide.value("picture", false), focused, pictureGuideFocused));
        guideKeys[info.vkCode].Handle(down, false, false, false); // 只用于跟踪自动重复
        if (!AutoRoute::GuideKeyOwnedNow(guideKeyOwnership.picture))
            return CallNextHookEx(keyboardHook, code, message, value);
        if (down && pictureFirstDown && guideRequests.size() < 32) {
            auto event = pictureGuide;
            event["type"] = "markerGuidePictureKey";
            event["key"] = static_cast<int>(info.vkCode);
            event["profileId"] = DrawItemBase::MarkerProfile();
            guideRequests.push_back(std::move(event));
        }
        return 1; // 攻略窗口拥有这个键时不再传给游戏
    }
    if (info.vkCode != VK_ESCAPE) {
        const auto bindings = RuntimeHotkeys::Snapshot();
        const auto kind = AutoRoute::ClassifyGuideHotkey(bindings, static_cast<int>(info.vkCode));
        if (kind == AutoRoute::GuideHotkeyKind::None) return CallNextHookEx(keyboardHook, code, message, value);
        const bool guideKey = kind == AutoRoute::GuideHotkeyKind::ToggleGuide;
        const bool skipKey = kind == AutoRoute::GuideHotkeyKind::Skip;
        const int pageDirection = kind == AutoRoute::GuideHotkeyKind::PageBack ? -1 :
            kind == AutoRoute::GuideHotkeyKind::PageForward ? 1 : 0;
        // 攻略窗口的身份在"按下"和"抬起"都要用：跳过键的抬起也必须送出去，否则窗口那侧的
        // 600 毫秒计时会一直跑下去。
        const auto guideWindow = DrawItemBase::VisibleGuideWindow();
        const bool guideVisible = !guideWindow.empty();
        const bool guideFocused = guideVisible && GetForegroundWindow() ==
            reinterpret_cast<HWND>(static_cast<std::uintptr_t>(guideWindow.value("hwnd", std::uint64_t{0})));
        // The chooser has no identity, so its completion key must pass through.
        // Closing a visible or pending guide never requires a current route.
        const bool guideIdentity = guideVisible && guideWindow.contains("selectionGeneration") &&
            guideWindow.value("profileId", "") == DrawItemBase::MarkerProfile();
        const bool modifiers = (GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_MENU) & 0x8000) ||
            (GetAsyncKeyState(VK_SHIFT) & 0x8000) || (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
        // 这一条就是"这个键此刻归谁"的全部判定，只能调用这一个函数：外面再加任何 `&&`
        // 都会绕开它的用例（写这一版时多加了 `&& guideIdentity`，F8 就再也打不开攻略了）。
        const bool owned = AutoRoute::GuideHotkeyOwned(kind, modifiers, guideVisible, guideIdentity,
            guideFocused, focused);
        if (skipKey) {
            // 跳过键只转交"按下/松开"：按多久、算不算一次跳过都由窗口那侧决定。
            //
            // 所有权由第一次按下决定，并且**抬起一定跟着按下走**。原来抬起时重新问一遍
            // "攻略还在不在/还有没有身份"，于是"按下被攻略吃掉、按住期间攻略关掉（跳过成功、
            // 完成当前点、玩家按 B/LB+X）"的那一次会把一个 key-up 漏给游戏——而游戏从没收到
            // 对应的 key-down，表现就是游戏里某个键看起来卡住或被松开。
            const bool skipFirstDown = down && !guideKeys[info.vkCode].IsPressed();
            guideKeyOwnership.skip = AutoRoute::RecordGuideKeyDown(guideKeyOwnership.skip, skipFirstDown, owned);
            guideKeys[info.vkCode].Handle(down, false, false, false); // 只用于跟踪自动重复
            if (!AutoRoute::GuideKeyOwnedNow(guideKeyOwnership.skip))
                return CallNextHookEx(keyboardHook, code, message, value);
            // 抬起只在"热键被装卸、窗口身份已经找不回来"时放弃转交，否则窗口那侧的 600 毫秒计时
            // 会一直跑下去。按下那一次则永远转交。
            if (!down && !AutoRoute::GuideSkipReleaseDelivered(guideVisible, guideIdentity))
                return CallNextHookEx(keyboardHook, code, message, value);
            if ((down ? skipFirstDown : true) && guideRequests.size() < 32) {
                auto event = guideWindow;
                event["type"] = "markerGuideSkip";
                event["down"] = down;
                event["profileId"] = DrawItemBase::MarkerProfile();
                guideRequests.push_back(std::move(event));
            }
            return 1; // 攻略窗口拥有这个键时不再传给游戏
        }
        const bool completeGuide = kind == AutoRoute::GuideHotkeyKind::CompleteShownPoint && owned;
        const auto pageRequest = pageDirection ? MarkerGuideProtocol::PageRequest(guideWindow, DrawItemBase::MarkerProfile(),
            focused, guideFocused, pageDirection) : nlohmann::json(nullptr);
        const bool pageGuide = !pageRequest.is_null();
        // owned 已经把"攻略键 + 完成键"这一类算完；翻页键仍由 PageRequest 自己判定。
        const bool eligible = !modifiers && (owned || pageGuide);
        const bool firstDown = down && !guideKeys[info.vkCode].IsPressed();
        const auto action = guideKeys[info.vkCode].Handle(down, eligible, focused || guideFocused, false);
        if (down) RuntimeHotkeyPressOwnership::RecordKeyDown(static_cast<int>(info.vkCode), firstDown,
            action != AutoRoute::EscapeAction::PassThrough);
        // 攻略键的请求只在"第一次按下"时产生。状态机本身对重复 key-down 返回 PassThrough，
        // 所以这个判定目前是冗余的——但需求就是"一次按下对应一次开/关"，把它写成显式条件，
        // 以后有人改状态机时不会悄悄退化成"每次重复都开关一次"。用例见 RoutePlanningTests。
        if (action == AutoRoute::EscapeAction::ReturnToPan && firstDown) {
            nlohmann::json event;
            if (completeGuide) {
                event = guideWindow;
                event["type"] = "markerGuideCompleteRequested";
            } else if (pageGuide) {
                event = pageRequest;
            } else {
                POINT cursor{}; GetCursorPos(&cursor);
                const auto profile = DrawItemBase::MarkerProfile();
                const auto route = RoutePlanningService::View();
                event = {{"type", "markerGuideShortcut"}, {"profileId", profile}, {"screenX", cursor.x}, {"screenY", cursor.y}};
                if (route.profileId == profile && route.active && route.currentTargetIndex >= 0 &&
                    route.currentTargetIndex < static_cast<int>(route.active->stops.size())) {
                    event["routeId"] = route.active->id;
                    event["key"] = AutoRoute::Key(route.active->stops[route.currentTargetIndex]);
                }
            }
            if (guideRequests.size() < 32) guideRequests.push_back(std::move(event));
        }
        return action == AutoRoute::EscapeAction::PassThrough ? CallNextHookEx(keyboardHook, code, message, value) : 1;
    }
    const bool hasGesture = (gesture.active && !gesture.cancelled) || pendingGesture.has_value();
    const bool planningMap = mapInteractive && planningBinding.valid && planningBinding.presented.Fresh() &&
        RoutePlanningService::PlanningMode();
    const auto action = escapeKey.Handle(down, planningMap, focused, hasGesture);
    if (action == AutoRoute::EscapeAction::PassThrough) {
        if (down && focused) { ordinaryEscapeRequested = true; RequestDismiss("escape"); }
        return CallNextHookEx(keyboardHook, code, message, value);
    }
    if (action == AutoRoute::EscapeAction::CancelGesture || action == AutoRoute::EscapeAction::ReturnToPan) {
        planningEscapeRequested = PlanningEscapeRequest{action == AutoRoute::EscapeAction::CancelGesture,
            planningBinding.profile, planningBinding.scene, planningBinding.generation};
        // Cancel immediately, before a mouse-up can queue a selection commit.
        // Service/UI work remains on the next render frame, outside the hook.
        CancelGesture(); clicks.clear(); leftCapture.cancelled = true; rightCapture.cancelled = true;
    }
    return 1;
}
// A click the overlay does not claim is forwarded to the game and leaves no other trace, which is exactly
// the shape of "the launcher icon is on screen, the map is recognized, and clicks go through to the game".
// Rate limited, because this runs for clicks that are normally the game's.
void RecordClickNotOwned(const char* reason, const POINT& point, const std::string& target) {
    static Clock::time_point last{};
    const auto now = Clock::now();
    if (last != Clock::time_point{} && now - last < std::chrono::milliseconds(400)) return;
    last = now;
    const auto age = regionsAt == Clock::time_point{} ? -1LL :
        std::chrono::duration_cast<std::chrono::milliseconds>(now - regionsAt).count();
    StructuredLogger::Record("info", "markers", "marker-click-not-ours",
        std::string("reason=") + reason + " regionAgeMs=" + std::to_string(age) +
        " regions=" + std::to_string(regions.size()) +
        " target=" + (target.empty() ? std::string("none") : target) +
        " at=" + std::to_string(point.x) + "," + std::to_string(point.y));
}

// A WinUI image is a second HWND. Keep both rectangles in physical desktop
// coordinates, including on monitors to the left of the primary screen.
template<typename Visit>
void VisitGuideRects(Visit visit) {
    const auto visible = DrawItemBase::VisibleGuideWindow();
    if (visible.empty()) return;
    const auto front = reinterpret_cast<HWND>(visible.at("hwnd").get<std::uintptr_t>());
    RECT bounds{};
    if (GetWindowRect(front, &bounds)) visit(bounds);
    if (!visible.contains("guideHwnd")) return;
    const auto back = reinterpret_cast<HWND>(visible.at("guideHwnd").get<std::uintptr_t>());
    DWORD owner = 0, other = 0;
    if (GetWindowThreadProcessId(front, &owner) && GetWindowThreadProcessId(back, &other) && owner == other &&
        IsWindowVisible(back) && !IsIconic(back) && GetWindowRect(back, &bounds)) visit(bounds);
}
bool CoveredByWindow(POINT point) {
    const auto& panel = planningBinding.panel;
    if (panel.right > panel.left && panel.bottom > panel.top &&
        panel.Contains(point.x - planningBinding.origin.x, point.y - planningBinding.origin.y)) return true;
    bool covered = false;
    VisitGuideRects([&](const RECT& bounds) { covered |= PtInRect(&bounds, point) != FALSE; });
    if (covered) return true;
    // Includes newly shown/moving windows before their registration reaches the
    // host. The game's child surface and the transparent renderer are pass-through.
    const auto top = GetAncestor(WindowFromPoint(point), GA_ROOT);
    return top && top != game && !(GetWindowLongPtrW(top, GWL_EXSTYLE) & WS_EX_TRANSPARENT);
}

LRESULT HandleMouseInput(int code, WPARAM message, LPARAM value, bool gameFocused, HWND foreground) {
    const auto& info = *reinterpret_cast<MSLLHOOKSTRUCT*>(value);
    const bool wheel = message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL;
    const bool pressed = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN;
    const bool ownedUp = (message == WM_LBUTTONUP && leftCapture.owned) || (message == WM_RBUTTONUP && rightCapture.owned);
    if ((pressed || wheel || ownedUp) && CoveredByWindow(info.pt)) {
        if (!ownedUp) {
            if (gameFocused) RecordClickNotOwned("window",info.pt,{});
            return CallNextHookEx(mouseHook, code, message, value);
        }
        // Keep the matching release, but never commit a drag or point under a popup.
        (message == WM_LBUTTONUP ? leftCapture : rightCapture).cancelled = true;
    }
    const bool focused = gameFocused || ToolsCanvasFocused();
    const bool guideBrowsing = !focused && (pressed || leftCapture.owned) && GuideBrowsing(foreground);
    if (!focused && !RouteGamepadFocused()) {
        const bool routePointCapture = leftCapture.owned && leftCapture.planning &&
            (leftCapture.target.starts_with("p:") || leftCapture.target.starts_with("g:")) &&
            planningBinding.enabled && planningBinding.valid && planningBinding.presented.Fresh();
        if (!routePointCapture && !(guideBrowsing && GuideMapHit(leftCapture.target, false, leftCapture.planning, handDrawMode)))
            leftCapture.cancelled = true;
        rightCapture.cancelled = true; CancelGesture();
    }
    if (message == WM_MOUSEMOVE) {
        if(handDelete.Armed()) {
            // The hook must not wait on route persistence. Use the render-published hit identities.
            const auto hit=renderedHandHits.find(Hit(info.pt.x,info.pt.y));
            handDelete.Observe(hit==renderedHandHits.end()?std::string{}:hit->second,renderedHandRevision,Clock::now(),
                focused&&mapInteractive&&planningBinding.valid&&planningBinding.presented.Fresh()&&handDrawMode);
        }
        for (auto* capture : {&leftCapture, &rightCapture})
            if (capture->owned) capture->tracker.Move(info.pt.x, info.pt.y);
        // Own down/up, but let Windows move the cursor. Suppressing low-level
        // mouse-move messages can freeze the visible pointer during a lasso.
        if(handMouse.active&&leftCapture.owned) {
            handMouse.pointer.Move({static_cast<double>(info.pt.x),static_cast<double>(info.pt.y)});
            handMouse.current={static_cast<double>(info.pt.x-planningBinding.origin.x),static_cast<double>(info.pt.y-planningBinding.origin.y)};
        }
        if (gesture.active && leftCapture.owned) UpdateGesture(info.pt);
    }
    if (focused && mapInteractive && wheel) {
        RequestDismiss("map-wheel"); mapInteractive = false; regions.clear();
        leftCapture.cancelled = true; rightCapture.cancelled = true;
        CancelGesture();
    }
    Capture* capture = nullptr;
    bool down = false, right = false;
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) { capture = &leftCapture; down = message == WM_LBUTTONDOWN; }
    if (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) { capture = &rightCapture; down = message == WM_RBUTTONDOWN; right = true; }
    if (!capture) return CallNextHookEx(mouseHook, code, message, value); // Wheels always belong to the game.
    if (down) {
        const bool regionsFresh = mapInteractive && Clock::now() - regionsAt <= std::chrono::milliseconds(100);
        const auto target = Hit(info.pt.x, info.pt.y);
        if (guideBrowsing && regionsFresh && GuideMapHit(target, right, planningBinding.enabled, handDrawMode)) {
            *capture = {};
            capture->owned = true;
            capture->target = target;
            capture->profile = displayedProfile;
            capture->tracker.Down(target, info.pt.x, info.pt.y);
            return 1;
        }
        const bool shiftBox = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        const auto tool = shiftBox ? std::string("box") : planningBinding.tool;
        const bool freshPlanningMap = planningBinding.enabled && planningBinding.valid && planningBinding.presented.Fresh();
        const auto markerAction = RouteMarkerMouseActionFor(planningBinding.enabled, right, tool,
            target, focused, freshPlanningMap);
        if (RouteMarkerCanCapturePublishedHit(regionsFresh, freshPlanningMap, markerAction)) {
            *capture = {};
            capture->owned = true; capture->target = target; capture->profile = displayedProfile;
            capture->scene = planningBinding.scene; capture->generation = planningBinding.generation;
            capture->planning = true;
            capture->keepCanvas = RoutePointSelectionKeepsCanvas(planningBinding.enabled, tool);
            capture->tracker.Down(target, info.pt.x, info.pt.y);
            return 1;
        }
        const bool focused = gameFocused || ToolsCanvasFocused();
        // Drawing by hand registers no hit regions, so it cannot ride on the region freshness check
        // the tool buttons depend on. It is valid whenever the map was drawn from a frame that is
        // still fresh — the same evidence the planning canvas itself uses.
        const bool handDrawClick = !right && handDrawMode && mapInteractive && planningBinding.presented.Fresh() &&
            displayedProfile == DrawItemBase::MarkerProfile() &&
            info.pt.x >= planningBinding.origin.x && info.pt.y >= planningBinding.origin.y &&
            info.pt.x <= planningBinding.origin.x + planningBinding.rect.right &&
            info.pt.y <= planningBinding.origin.y + planningBinding.rect.bottom;
        if (!regionsFresh && !handDrawClick) { RecordClickNotOwned("stale-regions", info.pt, target); return CallNextHookEx(mouseHook, code, message, value); }
        if (!focused) { RecordClickNotOwned("game-unfocused", info.pt, target); return CallNextHookEx(mouseHook, code, message, value); }
        // A click on the big map records a point and is swallowed, so the game never sees it: a
        // click that both drew a point and moved the player would be worse than no click support.
        if(regionsFresh && target.starts_with("route:hand:") && !target.starts_with("route:hand:node:") && !right) {
            *capture={};capture->owned=true;capture->target=target;capture->profile=displayedProfile;
            capture->scene=planningBinding.scene;capture->generation=planningBinding.generation;
            capture->tracker.Down(target,info.pt.x,info.pt.y);return 1;
        }
        if (handDrawClick) {
            const auto& view=renderedHandView;
            *capture={};capture->owned=true;capture->target="route:hand:gesture";capture->profile=displayedProfile;
            capture->scene=planningBinding.scene;capture->generation=planningBinding.generation;
            handMouse={};handMouse.active=true;handMouse.binding=planningBinding;handMouse.revision=view.handRevision;
            handMouse.sourceHit=target;handMouse.fromNode=HandNodeAtHit(target,view);
            handMouse.current={static_cast<double>(info.pt.x-planningBinding.origin.x),static_cast<double>(info.pt.y-planningBinding.origin.y)};
            handMouse.pointer.Begin(handMouse.fromNode,{static_cast<double>(info.pt.x),static_cast<double>(info.pt.y)},4.0*GetDpiForWindow(game)/96.0);
            handDelete.Reset();return 1;
        }
        const bool backgroundGesture = !right && planningBinding.enabled && planningBinding.valid &&            (!planningBinding.toolsSession || ToolsCanvasFocused()) &&
            planningBinding.presented.Fresh() && !target.starts_with("route:") && target != "panel" &&
            !target.starts_with("page:") && (target.empty() || target.starts_with("p:") || target.starts_with("g:") || tool == "start" || shiftBox) &&
            (tool == "box" || tool == "lasso" || tool == "start") &&
            info.pt.x >= planningBinding.origin.x && info.pt.y >= planningBinding.origin.y &&
            info.pt.x <= planningBinding.origin.x + planningBinding.rect.right &&
            info.pt.y <= planningBinding.origin.y + planningBinding.rect.bottom;
        if (backgroundGesture) {
            *capture = {};
            capture->owned = true; capture->target = target.empty() ? "route:gesture" : target; capture->profile = displayedProfile;
            capture->scene = planningBinding.scene; capture->generation = planningBinding.generation;
            capture->planning = true;
            capture->tracker.Down(capture->target, info.pt.x, info.pt.y);
            gesture = {}; gesture.active = true; gesture.tool = tool; gesture.binding = planningBinding;
            if (!shiftBox && tool != "start" && (target.starts_with("p:") || target.starts_with("g:"))) gesture.clickTarget = target;
            gesture.current = {static_cast<double>(info.pt.x - gesture.binding.origin.x), static_cast<double>(info.pt.y - gesture.binding.origin.y)};
            gesture.path.push_back(gesture.current);
            return 1;
        }
        // Only the planning canvas accepts mouse input while the real tools
        // window owns focus. Ordinary marker writes retain the strict game gate.
        if (!gameFocused) return CallNextHookEx(mouseHook, code, message, value);
        if (target.empty()) {
            RecordClickNotOwned("no-target", info.pt, target);
            if (message == WM_LBUTTONDOWN) { RequestDismiss("map-blank"); mapInteractive = false; regions.clear(); }
            return CallNextHookEx(mouseHook, code, message, value);
        }
        *capture = {};
        capture->owned = true; capture->target = target; capture->profile = displayedProfile;
        capture->routeId = displayedRouteId; capture->routeTarget = displayedRouteTarget;
        capture->scene = planningBinding.scene; capture->generation = planningBinding.generation;
        capture->planning = planningBinding.enabled;
        if (target == "maptools:open") {
            capture->generation = GamepadContextSnapshot::Shared().Read(displayedProfile).generation;
            capture->planning = false;
        }
        capture->tracker.Down(target, info.pt.x, info.pt.y);
        return 1;
    }
    if(capture->owned&&capture==&leftCapture&&capture->target=="route:hand:gesture") {
        const auto& view=renderedHandView;const auto hit=Hit(info.pt.x,info.pt.y);
        const auto toNode=HandNodeAtHit(hit,view);
        const auto catalogKey=hit.starts_with("p:")||hit.starts_with("g:")?hit.substr(2):std::string{};
        handMouse.pointer.Move({static_cast<double>(info.pt.x),static_cast<double>(info.pt.y)});
        if(focused&&!capture->cancelled&&!handMouse.cancelled&&handMouse.active&&view.handDrawnActive&&
            view.handRevision==handMouse.revision&&SameHandView(handMouse.binding,planningBinding)&&
            capture->profile==view.profileId&&capture->generation==view.generation) {
            const auto action=handMouse.pointer.End(!toNode.empty()?toNode:catalogKey);
            nlohmann::json command={{"profileId",capture->profile},{"expectedSceneId",capture->scene},
                {"expectedGeneration",capture->generation},{"expectedHandRevision",handMouse.revision}};
            if(action==AutoRoute::HandPointerAction::Connect) {
                command["action"]="handConnect";command["fromNodeId"]=handMouse.fromNode;
                if(!toNode.empty())command["toNodeId"]=toNode;else command["targetKey"]=catalogKey;
            } else if(action==AutoRoute::HandPointerAction::Click&&handMouse.fromNode.empty()&&hit==handMouse.sourceHit&&
                !hit.starts_with("route:")&&hit!="panel"&&!hit.starts_with("page:")) {
                const auto roc=RelativeCoordinates::ImgMapCoordToROC(ScreenToMapImage(handMouse.binding,
                    {static_cast<double>(info.pt.x-handMouse.binding.origin.x),static_cast<double>(info.pt.y-handMouse.binding.origin.y)}),capture->scene);
                command["action"]="handPoint";command["x"]=roc.x;command["y"]=roc.y;command["key"]=catalogKey;
            }
            if(command.contains("action")&&handCommands.size()<16)handCommands.push_back(std::move(command));
        }
        handMouse={};*capture={};return 1;
    }
    if (capture->owned) {
        const bool routePointCapture = capture->planning &&
            (capture->target.starts_with("p:") || capture->target.starts_with("g:")) &&
            planningBinding.enabled && planningBinding.valid && planningBinding.presented.Fresh();
        if (capture == &leftCapture && gesture.active) {
            UpdateGesture(info.pt);
            const auto tracked = capture->tracker.Up(gesture.tool == "start" ? capture->target : Hit(info.pt.x, info.pt.y), info.pt.x, info.pt.y);
            const bool clickStart = gesture.tool != "start" || !tracked.empty();
            if (focused && !capture->cancelled && !gesture.cancelled && clickStart && mapInteractive &&
                Clock::now() - regionsAt <= std::chrono::milliseconds(100)) {
                if (!gesture.clickTarget.empty() && tracked == gesture.clickTarget && clicks.size() < 16)
                    clicks.push_back({gesture.clickTarget, false, info.pt, capture->profile, {}, {}, capture->scene, capture->generation, capture->planning});
                else pendingGesture = std::move(gesture);
            }
            gesture = {};
            *capture = {};
            return 1;
        }
        auto hit = Hit(info.pt.x, info.pt.y);
        if (routePointCapture && hit.empty()) hit = capture->target;
        const auto target = capture->tracker.Up(hit, info.pt.x, info.pt.y);
        const bool guideClick = guideBrowsing && GuideMapHit(target, right, capture->planning, handDrawMode);
        if ((focused || guideClick || routePointCapture) && (mapInteractive || routePointCapture) && !capture->cancelled && !target.empty() &&
            (routePointCapture || Clock::now() - regionsAt <= std::chrono::milliseconds(100))) {
            if (clicks.size() < 16) clicks.push_back({capture->target, right, info.pt, capture->profile,
                capture->routeId, capture->routeTarget, capture->scene, capture->generation,
                capture->planning, false, capture->keepCanvas, routePointCapture});
        }
        *capture = {};
        return 1; // Every intercepted down owns its matching up, even after focus loss.
    }
    return CallNextHookEx(mouseHook, code, message, value);
}

LRESULT CALLBACK MouseProcedure(int code, WPARAM message, LPARAM value) {
    if (code < 0) return CallNextHookEx(mouseHook, code, message, value);
    const bool gameFocused = DrawItemBase::IsMarkerGameFocused(game);
    return HandleMouseInput(code, message, value, gameFocused, gameFocused ? game : GetForegroundWindow());
}

std::string PointKey(const ItemDatas& point) { return PointIdentityKey(point); }
// The point id behind a hit region key. A hit is "p:<pointId>" for a single marker and
// "g:<pointId>" for a pile that shares one spot; the anchor's id is the one every member of that
// pile agrees on, so both forms name a point the route can connect to.
std::string RouteHandDrawnPointKey(const std::string& hit) {
    if (hit.starts_with("p:")) return hit.substr(2);
    if (hit.starts_with("g:")) return hit.substr(2);
    return {};
}

// The official map marks a collectible that lives in a layered map ("分层地图") with a small
// stacked-layers glyph in the icon's lower-right corner: a dark disc with two plates, the
// upper one lit. Drawn from primitives so the badge needs no texture and scales with the
// marker radius.
void DrawStackedLayersBadge(ImDrawList* draw, ImVec2 centre, float radius) {
    draw->AddCircleFilled(centre, radius, IM_COL32(24, 29, 37, 235));
    draw->AddCircle(centre, radius, IM_COL32(232, 216, 158, 220), 0, std::max(1.0f, radius * 0.13f));
    const auto plate = [&](float offsetY, ImU32 colour) {
        const float plateY = centre.y + offsetY;
        const float halfWidth = radius * 0.66f;
        const float halfHeight = radius * 0.30f;
        draw->AddQuadFilled(ImVec2(centre.x - halfWidth, plateY), ImVec2(centre.x, plateY - halfHeight),
            ImVec2(centre.x + halfWidth, plateY), ImVec2(centre.x, plateY + halfHeight), colour);
    };
    plate(radius * 0.36f, IM_COL32(168, 144, 90, 255));   // the layer below
    plate(-radius * 0.26f, IM_COL32(244, 226, 164, 255)); // the layer you are looking at
}

// Standing on one floor of a layered map, a collectible on another floor of the same map is
// dimmed and carries a direction marker in the same lower-right corner the layered badge
// uses: warm up-arrow for a layer above, cool down-arrow for one below.
void DrawFloorDirectionBadge(ImDrawList* draw, ImVec2 centre, float radius, bool above) {
    draw->AddCircleFilled(centre, radius, IM_COL32(24, 29, 37, 225));
    draw->AddCircle(centre, radius, IM_COL32(232, 216, 158, 200), 0, std::max(1.0f, radius * 0.13f));
    const ImU32 colour = above ? IM_COL32(246, 200, 92, 255) : IM_COL32(116, 214, 236, 255);
    const float half = radius * 0.54f;
    const float height = radius * 0.64f;
    if (above) {
        draw->AddTriangleFilled(ImVec2(centre.x - half, centre.y + height * 0.42f),
            ImVec2(centre.x + half, centre.y + height * 0.42f),
            ImVec2(centre.x, centre.y - height * 0.58f), colour);
    }
    else {
        draw->AddTriangleFilled(ImVec2(centre.x - half, centre.y - height * 0.42f),
            ImVec2(centre.x + half, centre.y - height * 0.42f),
            ImVec2(centre.x, centre.y + height * 0.58f), colour);
    }
}
void ClearSelection() {
    selected.clear(); expanded.clear(); hoverGroup.clear(); expandedMembers.clear(); listPage = 0;
}
void DismissReader(nlohmann::json event) {
    activeMapSelectionId = 0;
    if (!event.contains("mapSelectionId") && !event.contains("selectionGeneration")) return;
    event["type"] = "markerSelectionCleared";
    StructuredLogger::Record("info","markers","dismiss-guide",event.value("reason","") + " mapSelectionId=" +
        std::to_string(event.value("mapSelectionId",std::uint64_t{})) + " generation=" +
        std::to_string(event.value("selectionGeneration",std::uint64_t{})));
    DrawItemBase::PublishMarkerEvent(std::move(event));
}
void LeaveMap() {
    if (activeMapSelectionId) DismissReader({{"reason","map-exit"},{"mapSelectionId",activeMapSelectionId}});
    context.clear();
}
void AddRegion(double x, double y, double halfWidth, double halfHeight, POINT origin, const std::string& key) {
    const double left = std::max(0.0, x - halfWidth), top = std::max(0.0, y - halfHeight);
    const double right = std::min(static_cast<double>(hitClientRect.right), x + halfWidth);
    const double bottom = std::min(static_cast<double>(hitClientRect.bottom), y + halfHeight);
    if (right > left && bottom > top) regions.push_back({left + origin.x, top + origin.y, right + origin.x, bottom + origin.y, key});
}

struct ToolbarButton {
    std::string label, key;
    bool active = false, enabled = true;
    int group = 0;
};
struct ToolbarUi {
    OverlayPanel::Layout layout;
    std::vector<ToolbarButton> buttons;
    std::string caption, hint, notice;
};
// ⚠️ 这个函数目前**没有调用点**（`DrawPlanningToolbar` / `PlanningPanel` 全项目都没有调用者）：
// 路线工具栏已统一收敛至轻量原生工具窗（`IMao-WinUI/Background/GameToolsWindow.cs` 的 `RenderRoute`，
// 见 `DrawMapToolsLauncher` 那句 "The native GameToolsWindow is the only expanded UI."）。
// 在这里保留按钮只是为了让这套工具栏万一被重新启用时不会缺功能——**改按钮要改的是
// `GameToolsWindow.RenderRoute` 和 `FunctionPage`，不是这里。**（2026-09-27 为刷怪采集模式
// 只改过这里，导致实机上看不见。）
ToolbarUi BuildPlanningToolbar(const RoutePlanningView& view, const RECT& rect) {
    ToolbarUi ui;
    const float scale = OverlayUiScale::Frame(OverlayUiScale::Part::Tools);
    const auto add = [&](std::string label, std::string key, bool active = false, bool enabled = true, int group = 0) {
        ui.buttons.push_back({std::move(label), std::move(key), active, enabled, group});
    };
    const auto realtime = [&](int group) {
        add(view.autoReplanEnabled ? DisplayLanguage::Choose("实时规划：开", "Live routing on") : DisplayLanguage::Choose("实时规划：关", "Live routing off"),
            view.autoReplanEnabled ? "route:autoReplan:off" : "route:autoReplan:on", view.autoReplanEnabled, !autoReplanPending.has_value(), group);
    };
    const auto guideKey = RuntimeHotkeys::Snapshot().currentTargetGuideKey;
    const auto guide = std::string(DisplayLanguage::Choose("目标攻略", "Guide")) + (guideKey > 0 ? " [" + RuntimeHotkeys::Label(guideKey) + "]" : "");
    if (!view.enabled && !view.active) {
        add(view.selected.empty() ? DisplayLanguage::Choose("路线规划", "Plan route") : DisplayLanguage::Choose("继续选点", "Resume selection"), view.selected.empty() ? "route:new" : "route:tool:pan", true);
        if (!view.selected.empty()) add(DisplayLanguage::Choose("新建路线", "New route"), "route:new");
    } else if (!view.enabled) {
        ui.caption = DisplayLanguage::Choose("路线导航", "Navigation");
        if (view.currentTargetIndex >= 0 && view.currentTargetIndex < static_cast<int>(view.active->stops.size())) {
            const auto& target = view.active->stops[view.currentTargetIndex];
            ui.caption += "  ·  " + std::to_string(view.currentTargetIndex + 1) + " / " + std::to_string(view.active->stops.size()) +
                "  " + DisplayName(target.nameId);
        }
        ui.caption += view.navigationStatus == "paused" ? DisplayLanguage::Choose("  ·  已暂停", "  ·  Paused") :
            view.navigationStatus == "finished" ? DisplayLanguage::Choose("  ·  已结束", "  ·  Finished") : DisplayLanguage::Choose("  ·  指引中", "  ·  Active");
        if (view.navigationStatus == "navigating" || view.navigationStatus == "waitingForLocation") add(DisplayLanguage::Choose("暂停", "Pause"), "route:pause");
        else add(DisplayLanguage::Choose("继续指引", "Resume"), "route:resume", true, view.currentTargetIndex >= 0);
        add(guide, "route:guide", false, view.currentTargetIndex >= 0);
        add(DisplayLanguage::Choose("跳过目标", "Skip"), "route:skip", false, view.currentTargetIndex >= 0);
        add(DisplayLanguage::Choose("撤销跳过", "Undo skip"), "route:undoSkip", false, !view.active->skipped.empty());
        realtime(0);
        add(view.farmMode ? DisplayLanguage::Choose("刷怪采集：开", "Farming on") : DisplayLanguage::Choose("刷怪采集：关", "Farming off"),
            view.farmMode ? "route:farm:off" : "route:farm:on", view.farmMode);
        add(DisplayLanguage::Choose("重新规划", "Replan"), "route:replan", false, !view.computing, 1);
        add(DisplayLanguage::Choose("编辑选点", "Edit"), "route:tool:pan", false, true, 1);
        add(DisplayLanguage::Choose("新建路线", "New route"), "route:new", false, true, 1);
        add(DisplayLanguage::Choose("退出导航", "Exit"), "route:stop", false, true, 1);
        ui.notice = !planningNotice.empty() ? planningNotice : view.message;
        if (view.autoReplanComputing) ui.notice = DisplayLanguage::Choose("正在根据当前位置调整路线…", "Updating the route from your position…");
        if (ui.notice.empty()) ui.notice = view.farmMode
            ? DisplayLanguage::Choose("走到路线目标附近会自动标记采集物和敌人 · 收集物仍需手动标记 · 已记在这条路线上", "Nearby materials and enemies are marked automatically. Mark collectibles manually. Saved for this route.")
            : view.autoReplanEnabled ? DisplayLanguage::Choose("实时规划已开启 · 接近目标不会自动标记完成", "Live routing on · Targets require manual completion")
            : DisplayLanguage::Choose("LB 聚焦工具栏 · 左摇杆选择 · A 确认 · B 返回游戏", "LB Toolbar · Left stick Select · A Confirm · B Back");
    } else {
        ui.caption = DisplayLanguage::Choose("路线规划  ·  已选 ", "Plan  ·  Selected ") + std::to_string(view.selected.size()) + " / " + std::to_string(AutoRoute::MaxTargets);
        if (view.hiddenCount) ui.caption += "  ·  " + std::to_string(view.hiddenCount) + DisplayLanguage::Choose(" 个在视野外", " off screen");
        if (view.computing) ui.caption += DisplayLanguage::Choose("  ·  正在计算", "  ·  Computing");
        add(DisplayLanguage::Choose("移动地图", "Pan"), "route:tool:pan", view.tool == "pan");
        add(DisplayLanguage::Choose("单点选择", "Point"), "route:tool:point", view.tool == "point");
        add(DisplayLanguage::Choose("矩形框选", "Box"), "route:tool:box", view.tool == "box");
        add(DisplayLanguage::Choose("自由套索", "Lasso"), "route:tool:lasso", view.tool == "lasso");
        add(DisplayLanguage::Choose("指定起点", "Start"), "route:tool:start", view.tool == "start");
        add(DisplayLanguage::Choose("加入当前视野", "Add visible"), "route:addVisible");
        add(DisplayLanguage::Choose("撤销", "Undo"), "route:undo");
        add(DisplayLanguage::Choose("清空", "Clear"), "route:clear", false, !view.selected.empty());
        add(DisplayLanguage::Choose("生成预览", "Preview"), "route:generate", true, !view.computing && view.start.valid && !view.selected.empty(), 1);
        add(DisplayLanguage::Choose("开始指引", "Navigate"), "route:activate", true, !view.computing && view.preview.has_value(), 1);
        add(DisplayLanguage::Choose("退出选点", "Exit"), "route:end", false, true, 1);
        if (view.active) {
            add(guide, "route:guide", false, view.currentTargetIndex >= 0, 2);
            if (view.navigationStatus == "navigating" || view.navigationStatus == "waitingForLocation")
                add(DisplayLanguage::Choose("暂停", "Pause"), "route:pause", false, true, 2);
            else add(DisplayLanguage::Choose("继续指引", "Resume"), "route:resume", false, view.currentTargetIndex >= 0, 2);
            add(DisplayLanguage::Choose("跳过目标", "Skip"), "route:skip", false, view.currentTargetIndex >= 0, 2);
            add(DisplayLanguage::Choose("撤销跳过", "Undo skip"), "route:undoSkip", false, !view.active->skipped.empty(), 2);
            add(DisplayLanguage::Choose("重新规划", "Replan"), "route:replan", false, !view.computing, 2);
            realtime(2);
            add(DisplayLanguage::Choose("退出导航", "Exit"), "route:stop", false, true, 2);
        }
        ui.hint = RouteGamepadFocused() ? (view.tool == "pan" ? DisplayLanguage::Choose("左摇杆选择 · A 确认 · B 返回游戏", "Left stick Select · A Confirm · B Back") : view.tool == "point" ?
            DisplayLanguage::Choose("左摇杆移动光标 · A 切换点位 · B 返回工具栏", "Left stick Move · A Toggle · B Toolbar") : DisplayLanguage::Choose("左摇杆移动光标 · 按住 A 绘制，松开提交 · B 取消", "Left stick Move · Hold A Draw · Release to apply · B Cancel")) :
            view.tool == "start" ? DisplayLanguage::Choose("点击地图指定起点 · Esc 取消", "Click to set the start · Esc Cancel") : view.tool == "pan" ?
            DisplayLanguage::Choose("拖动空白处移动地图 · 点击点位切换选中 · Shift + 左键框选", "Drag to pan · Click to toggle · Shift + Left click to box select") : view.tool == "point" ?
            DisplayLanguage::Choose("手柄单点选择模式 · 键鼠可直接点击点位切换选中", "Controller point selection · Click a marker to toggle") : DisplayLanguage::Choose("按住左键绘制选区 · 松开追加点位 · Esc 取消", "Drag to select · Release to add · Esc Cancel");
        ui.notice = !planningNotice.empty() ? planningNotice : view.message;
        if (ui.notice.empty()) ui.notice = view.start.valid ? (view.start.source == "manual" ? DisplayLanguage::Choose("起点：手动指定", "Start set manually") : DisplayLanguage::Choose("起点：打开地图前最后确认的位置", "Start at the last confirmed position before opening the map")) :
            DisplayLanguage::Choose("起点未知，请指定起点或返回游戏完成定位", "Set a start or return to the game to locate yourself.");
    }
    ToolbarButton gap{view.gapFillModeEnabled ? DisplayLanguage::Choose("查漏补缺：开", "Missing only on") : DisplayLanguage::Choose("查漏补缺：关", "Missing only off"),
        view.gapFillModeEnabled ? "route:gapFill:off" : "route:gapFill:on", view.gapFillModeEnabled, !gapFillPending.has_value(), 0};
    auto farm = std::find_if(ui.buttons.begin(), ui.buttons.end(), [](const auto& button){return button.key.starts_with("route:farm:");});
    ui.buttons.insert(farm==ui.buttons.end()?ui.buttons.end():std::next(farm), std::move(gap));
    if (view.gapFillModeEnabled && !view.gapFillCatalogAvailable) ui.notice=DisplayLanguage::Choose("查漏补缺名录不可用，已隐藏普通点位；可关闭此模式恢复显示", "Missing marker list unavailable. Turn off this mode to restore markers.");
    const auto returning = RouteGamepadBridge::Shared().ReturnDisplay(game, view.profileId);
    if (returning.visible) {
        ui.notice = returning.Message();
        if (!ui.hint.empty()) ui.hint = DisplayLanguage::Choose("路线操作已停止 · B 仅用于重试返回游戏", "Route controls stopped · Press B to retry returning to the game");
        for (auto& button : ui.buttons) button.enabled = false;
    }
    std::vector<OverlayPanel::ButtonMeasure> measures;
    for (const auto& button : ui.buttons)
        measures.push_back({RuntimeStatusBar::UiFont()->CalcTextSizeA(18 * scale, FLT_MAX, 0, button.label.c_str()).x + 26 * scale, button.group});
    ui.layout = OverlayPanel::Pack(static_cast<float>(rect.right), RuntimeStatusBar::ToolbarTop(), scale, measures,
        !ui.caption.empty(), (!ui.hint.empty() ? 1 : 0) + (!ui.notice.empty() ? 1 : 0), static_cast<float>(rect.bottom));
    return ui;
}
MarkerHitRegion PlanningPanel(const RoutePlanningView& view, const RECT& rect) {
    const auto box = BuildPlanningToolbar(view, rect).layout.panel;
    return {box.left, box.top, box.right, box.bottom, {}};
}
std::string ToolbarText(const std::string& text, float size, float width) {
    auto* font = RuntimeStatusBar::UiFont();
    // Button measurement adds padding before layout, then subtracts it here.
    // Float round-off must not truncate a label that was measured to fit.
    if (font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str()).x <= width + 0.25f) return text;
    const char* end = text.c_str();
    const float ellipsis = font->CalcTextSizeA(size, FLT_MAX, 0, "…").x;
    font->CalcTextSizeA(size, std::max(1.0f, width - ellipsis), 0, text.c_str(), nullptr, &end);
    return std::string(text.c_str(), end) + "…";
}
void DrawPlanningToolbar(const RoutePlanningView& view, const ToolbarUi& ui, const RECT& rect, POINT origin) {
    displayedRouteId = view.active ? view.active->id : std::string{};
    displayedRouteTarget = view.active && view.currentTargetIndex >= 0 && view.currentTargetIndex < static_cast<int>(view.active->stops.size())
        ? AutoRoute::Key(view.active->stops[view.currentTargetIndex]) : std::string{};
    const auto& panel = ui.layout.panel; const float s = ui.layout.scale;
    auto* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(ImVec2(0, 0), ImVec2(static_cast<float>(rect.right), static_cast<float>(rect.bottom)), true);
    // 黑曜石风格兜底规划工具条（仅备用渲染路径，与主工具台视觉一致）
    draw->AddRectFilled(ImVec2(panel.left, panel.top + 4 * s), ImVec2(panel.right, panel.bottom + 4 * s), IM_COL32(0, 0, 0, 88), 5 * s);
    draw->AddRectFilled(ImVec2(panel.left, panel.top), ImVec2(panel.right, panel.bottom), IM_COL32(0x13, 0x15, 0x19, 246), 5 * s);
    draw->AddRect(ImVec2(panel.left, panel.top), ImVec2(panel.right, panel.bottom), IM_COL32(0x3D, 0x41, 0x4A, 235), 5 * s);
    AddRegion((panel.left + panel.right) / 2, (panel.top + panel.bottom) / 2, panel.Width() / 2, panel.Height() / 2, origin, "route:panel");
    const auto text = [&](const std::string& value, float x, float y, float size, ImU32 color, float width) {
        const auto fitted = ToolbarText(value, size, width);
        draw->AddText(RuntimeStatusBar::UiFont(), size, ImVec2(x, y), color, fitted.c_str());
    };
    if (!ui.caption.empty()) text(ui.caption, panel.left + 14 * s, ui.layout.captionTop, 20 * s, IM_COL32(0xF1, 0xF0, 0xEB, 255), panel.Width() - 28 * s);
    for (std::size_t index = 0; index < ui.buttons.size(); ++index) {
        const auto& button = ui.buttons[index]; const auto& box = ui.layout.buttons[index];
        const auto background = !button.enabled ? IM_COL32(0x0F, 0x11, 0x16, 255) : button.active ? IM_COL32(0x1E, 0x1B, 0x15, 255) : IM_COL32(0x18, 0x1B, 0x21, 255);
        draw->AddRectFilled(ImVec2(box.left, box.top), ImVec2(box.right, box.bottom), background, 4 * s);
        draw->AddRect(ImVec2(box.left, box.top), ImVec2(box.right, box.bottom),
            button.active && button.enabled ? IM_COL32(0xDE, 0xC4, 0x86, 255) : IM_COL32(0x24, 0x28, 0x30, 255), 4 * s);
        text(button.label, box.left + 13 * s, box.top + 10 * s, 18 * s,
            !button.enabled ? IM_COL32(0x57, 0x5C, 0x67, 255) : button.active ? IM_COL32(0xDE, 0xC4, 0x86, 255) : IM_COL32(0xF1, 0xF0, 0xEB, 255),
            box.Width() - 26 * s);
        AddRegion((box.left + box.right) / 2, (box.top + box.bottom) / 2, box.Width() / 2, box.Height() / 2, origin,
            button.enabled ? button.key : "route:disabled");
    }
    float footer = ui.layout.footerTop;
    if (!ui.hint.empty()) {
        text(ui.hint, panel.left + 14 * s, footer, 15 * s, IM_COL32(0xA4, 0xA8, 0xB2, 255), panel.Width() - 28 * s);
        footer += 22 * s;
    }
    if (!ui.notice.empty()) text(ui.notice, panel.left + 14 * s, footer, 15 * s, IM_COL32(0xDE, 0xC4, 0x86, 255), panel.Width() - 28 * s);
    draw->PopClipRect();
}

void DrawGesturePreview(const RECT& rect) {
    if (!gesture.active || gesture.cancelled || gesture.tool == "start") return;
    const auto polygon = GesturePolygon(gesture);
    if (polygon.empty()) return;
    auto* draw = ImGui::GetBackgroundDrawList();
    double top = rect.bottom, bottom = 0;
    for (const auto& point : polygon) { top = std::min(top, point.y); bottom = std::max(bottom, point.y); }
    // Scanline even-odd fill matches PointInPolygon for concave and crossing
    // lassos. A triangle fan would visually select the wrong concave areas.
    for (double y = std::max(0.0, top); y < std::min(static_cast<double>(rect.bottom), bottom); y += 3.0) {
        std::vector<double> crossings;
        for (std::size_t i = 0, previous = polygon.size() - 1; i < polygon.size(); previous = i++) {
            const auto a = polygon[previous], b = polygon[i];
            if ((a.y > y) != (b.y > y)) crossings.push_back(a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y));
        }
        std::sort(crossings.begin(), crossings.end());
        for (std::size_t i = 0; i + 1 < crossings.size(); i += 2)
            draw->AddRectFilled(ImVec2(static_cast<float>(crossings[i]), static_cast<float>(y)),
                ImVec2(static_cast<float>(crossings[i + 1]), static_cast<float>(std::min(y + 3.0, bottom))), IM_COL32(50, 195, 145, 45));
    }
    for (std::size_t i = 1; i < polygon.size(); ++i)
        draw->AddLine(ImVec2(static_cast<float>(polygon[i - 1].x), static_cast<float>(polygon[i - 1].y)),
            ImVec2(static_cast<float>(polygon[i].x), static_cast<float>(polygon[i].y)), IM_COL32(94, 242, 182, 255), 2);
    const auto a = polygon.back(), b = polygon.front();
    const double length = std::hypot(b.x - a.x, b.y - a.y);
    if (length > 0.0) for (double d = 0; d < length; d += 12.0) {
        const double end = std::min(d + 7.0, length);
        draw->AddLine(ImVec2(static_cast<float>(a.x + (b.x - a.x) * d / length), static_cast<float>(a.y + (b.y - a.y) * d / length)),
            ImVec2(static_cast<float>(a.x + (b.x - a.x) * end / length), static_cast<float>(a.y + (b.y - a.y) * end / length)), IM_COL32(94, 242, 182, 230), 2);
    }
    if (gesture.previewRevision != gesture.pathRevision) {
        gesture.previewMatches = GestureMatches(gesture, polygon);
        gesture.previewRevision = gesture.pathRevision;
    }
    std::size_t added = 0;
    for (const auto i : gesture.previewMatches) {
        if (gesture.binding.selectedKeys.contains(AutoRoute::Key(gesture.binding.candidates[i]))) continue;
        ++added;
        const auto point = gesture.binding.positions[i];
        draw->AddCircle(ImVec2(static_cast<float>(point.x), static_cast<float>(point.y)), 15, IM_COL32(103, 255, 193, 255), 0, 2);
    }
    // 框选/套索跟随计数浮标：黑曜石底面 + 暖金描边 + 香槟金菱形刻度
    const auto label = DisplayLanguage::Choose("将新增 ", "Add ") + std::to_string(added) + DisplayLanguage::Choose(" 个", " markers");
    const auto size = ScaledSize(OverlayUiScale::Part::Hint, label.c_str());
    const float hScale = OverlayUiScale::Frame(OverlayUiScale::Part::Hint);
    const float diamondPad = 14.0f * hScale;
    const ImVec2 position(static_cast<float>(std::clamp(gesture.current.x + 16, 6.0, std::max(6.0, rect.right - size.x - diamondPad - 20.0))),
        static_cast<float>(std::clamp(gesture.current.y + 16, 6.0, std::max(6.0, rect.bottom - size.y - 10.0))));
    const ImVec2 boxMin(position.x - 8 * hScale, position.y - 4 * hScale);
    const ImVec2 boxMax(position.x + diamondPad + size.x + 8 * hScale, position.y + size.y + 4 * hScale);
    draw->AddRectFilled(boxMin, boxMax, IM_COL32(0x13, 0x15, 0x19, 244), 4.0f * hScale);
    draw->AddRect(boxMin, boxMax, IM_COL32(0x4E, 0x43, 0x2D, 240), 4.0f * hScale, 0, 1.0f);
    const ImVec2 dm(position.x + 3.0f * hScale, (boxMin.y + boxMax.y) * 0.5f);
    const float dh = 3.2f * hScale;
    draw->AddQuadFilled({dm.x, dm.y - dh}, {dm.x + dh, dm.y}, {dm.x, dm.y + dh}, {dm.x - dh, dm.y}, IM_COL32(0xDE, 0xC4, 0x86, 255));
    ScaledText(draw, OverlayUiScale::Part::Hint, ImVec2(position.x + diamondPad, position.y), IM_COL32(0xF1, 0xF0, 0xEB, 255), label.c_str());
}

void FinishToolsCanvas(std::uint64_t session, const std::string& message) {
    if (!session) return;
    auto& bridge = MapToolsBridge::Shared();
    const auto state = bridge.Read(DrawItemBase::MarkerProfile());
    if (!state.registered || state.sessionId != session) return;
    bridge.FinishCanvas(session, message);
    toolsControls.Reset(); toolsCursorVisible = false;
    const auto current = RoutePlanningService::View();
    if (current.enabled && current.profileId == state.profileId && current.tool != "pan")
        RoutePlanningService::Command({{"action", "tool"}, {"tool", "pan"}, {"profileId", current.profileId},
            {"expectedSceneId", current.sceneId}, {"expectedGeneration", current.generation}, {"expectedRevision", current.revision}});
    DrawItemBase::PublishMarkerEvent({{"type", "markerMapToolsCanvasChanged"}, {"data", MapToolsBridge::Json(bridge.Read(state.profileId))}});
}

void CommitPendingGesture() {
    if (!pendingGesture) return;
    auto pending = std::move(*pendingGesture); pendingGesture.reset();
    if (!SamePlanningView(pending.binding, planningBinding) ||
        (pending.binding.toolsSession && !ToolsCanvasFocused())) {
        planningNotice = DisplayLanguage::Choose("地图或选择已变化，本次圈选已取消", "Map or selection changed. Selection canceled.");
        FinishToolsCanvas(pending.binding.toolsSession, planningNotice); return;
    }
    if (pending.tool == "start") {
        const auto roc = RelativeCoordinates::ImgMapCoordToROC(ScreenToMapImage(pending.binding, pending.current), pending.binding.scene);
        PlanningResult(RoutePlanningService::SetManualStart(pending.binding.scene, roc, PlanningContext(pending.binding)));
        FinishToolsCanvas(pending.binding.toolsSession, planningNotice);
        return;
    }
    const auto polygon = GesturePolygon(pending);
    if (polygon.empty()) { FinishToolsCanvas(pending.binding.toolsSession, DisplayLanguage::Choose("圈选范围过小，未添加点位", "Area too small. No markers added.")); return; }
    std::vector<ItemDatas> additions;
    for (const auto i : GestureMatches(pending, polygon)) additions.push_back(pending.binding.candidates[i]);
    if (!additions.empty()) PlanningResult(RoutePlanningService::AddPoints(additions, PlanningContext(pending.binding)));
    FinishToolsCanvas(pending.binding.toolsSession, planningNotice);
}

void ProcessMapTools(const RECT& rect, POINT origin) {
    auto& bridge = MapToolsBridge::Shared();
    auto state = bridge.Read(displayedProfile);
    const auto route = RoutePlanningService::View();
    bridge.PublishFrame(planningBinding.valid && state.registered && planningBinding.enabled &&
        route.enabled && route.tool == state.canvasTool && state.canvasTool == planningBinding.tool);
    state = bridge.Read(displayedProfile);
    if (!state.registered) { toolsSession = 0; toolsCursorVisible = false; return; }
    if (toolsSession != state.sessionId || toolsInputRevision != state.inputRevision) {
        CancelGesture(); gesture = {}; clicks.clear(); toolsControls.Reset(); toolsCursorVisible = false;
        if (toolsSession != state.sessionId) toolsCursor = {rect.right / 2.0, rect.bottom / 2.0};
        toolsSession = state.sessionId; toolsInputRevision = state.inputRevision;
    }
    if (!state.canvasReady || !ToolsCanvasFocused()) return;
    for (const auto& sample : bridge.Drain(state.sessionId)) {
        if (!ToolsCanvasFocused() || Clock::now() - sample.receivedAt >= std::chrono::milliseconds(200)) {
            CancelGesture(); gesture = {}; toolsControls.Reset(); return;
        }
        toolsCursorVisible = toolsCursorVisible || sample.buttons || sample.otherInput ||
            std::abs(sample.leftX) >= .35 || std::abs(sample.leftY) >= .35;
        const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(sample.receivedAt.time_since_epoch()).count();
        const auto update = toolsControls.Update(sample.buttons, sample.leftX, sample.leftY, sample.otherInput,
            true, planningBinding.tool == "start", stamp, planningBinding.tool == "point");
        if (update.cancelDraw) { CancelGesture(); gesture = {}; }
        if (update.exit) { CancelGesture(); gesture = {}; FinishToolsCanvas(state.sessionId, DisplayLanguage::Choose("已返回路线工具", "Returned to route controls")); return; }
        const double speed = std::max(220.0, rect.right * .30);
        toolsCursor.x = std::clamp(toolsCursor.x + update.dx * speed, 0.0, static_cast<double>(rect.right));
        toolsCursor.y = std::clamp(toolsCursor.y + update.dy * speed, 0.0, static_cast<double>(rect.bottom));
        if (update.togglePoint) {
            const POINT position{static_cast<LONG>(origin.x + toolsCursor.x),
                static_cast<LONG>(origin.y + toolsCursor.y)};
            const auto target = Hit(position.x, position.y);
            const auto pointTarget = RouteSnapSelectionTarget(target);
            if (RoutePointActionFor(target) == RoutePointAction::Toggle) {
                if (clicks.size() < 16) {
                    Click click{pointTarget, false, position, displayedProfile, {}, {},
                        planningBinding.scene, planningBinding.generation, true};
                    click.gamepad = true;
                    click.keepCanvas = true;
                    click.fromToolsGamepad = true;
                    clicks.push_back(std::move(click));
                }
            } else SnapRouteCursorToNearest(toolsCursor.x, toolsCursor.y, origin, rect.right, rect.bottom);
        }
        if (update.beginDraw && !planningBinding.panel.Contains(toolsCursor.x, toolsCursor.y)) {
            gesture = {}; gesture.active = true; gesture.tool = planningBinding.tool; gesture.binding = planningBinding;
            gesture.current = toolsCursor; gesture.path.push_back(toolsCursor);
        }
        if (gesture.active) UpdateGesture({static_cast<LONG>(origin.x + toolsCursor.x), static_cast<LONG>(origin.y + toolsCursor.y)});
        if (update.commitDraw) {
            if (gesture.active && !gesture.cancelled && SamePlanningView(gesture.binding, planningBinding) && ToolsCanvasFocused()) {
                pendingGesture = std::move(gesture); gesture = {}; CommitPendingGesture();
            } else { CancelGesture(); gesture = {}; FinishToolsCanvas(state.sessionId, DisplayLanguage::Choose("地图画面已变化，本次圈选已取消", "Map changed. Selection canceled.")); }
            return;
        }
    }
    bridge.SetDrawing(state.sessionId, gesture.active && !gesture.cancelled, planningNotice);
    if (toolsCursorVisible) {
        auto* draw = ImGui::GetForegroundDrawList();
        const ImVec2 point(static_cast<float>(toolsCursor.x), static_cast<float>(toolsCursor.y));
        draw->AddCircle(point, 10, IM_COL32(99, 216, 232, 255), 0, 2);
        draw->AddLine(ImVec2(point.x - 16, point.y), ImVec2(point.x + 16, point.y), IM_COL32_WHITE, 1);
        draw->AddLine(ImVec2(point.x, point.y - 16), ImVec2(point.x, point.y + 16), IM_COL32_WHITE, 1);
    }
}

void CancelRouteGamepad(const std::string& reason) {
    RouteGamepadBridge::Shared().End(routeGamepadSession, reason);
    if (routeGamepadSession) { CancelGesture(); gesture = {}; clicks.clear(); }
    routeGamepadControls.Reset(); routeGamepadCursorMode = false; routeGamepadRequestedTool.clear();
}

std::vector<MarkerHitRegion> RouteGamepadButtons() {
    std::vector<MarkerHitRegion> buttons;
    for (const auto& region : regions) if (region.key.starts_with("route:") &&
        region.key != "route:panel" && region.key != "route:disabled" && region.key != "route:addGroup") buttons.push_back(region);
    return buttons;
}
void NavigateRouteToolbar(const std::vector<MarkerHitRegion>& buttons, int direction) {
    routeGamepadSelected = RouteToolbarNextKey(buttons, routeGamepadSelected, direction);
}
void ProcessRouteGamepad(const RECT& rect, POINT origin, bool suppressFrameInput = false) {
    auto& bridge = RouteGamepadBridge::Shared();
    // Ended input may retain a short display-only lease while Windows hands
    // focus back. Such pixels must not prepare a new actionable toolbar frame.
    if (bridge.ReturnDisplay(game, displayedProfile).visible) return;
    const auto context = GamepadContextSnapshot::Shared().Read(displayedProfile);
    bridge.PublishFrame(planningBinding.valid && context.bigMap && context.observable,
        displayedProfile, context.generation);
    auto state = bridge.Read();
    if (state.phase == "ended") {
        if (routeGamepadSession) { CancelGesture(); gesture = {}; routeGamepadSession = 0; }
        return;
    }
    if (!state.active) return;
    if (!RouteGamepadFocused()) { CancelRouteGamepad(DisplayLanguage::Choose("输入窗口已失焦，已取消本次操作", "Window lost focus. Action canceled.")); return; }
    if (state.phase == "handoff") {
        for (const auto& sample : bridge.Drain(routeGamepadSession)) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(sample.receivedAt.time_since_epoch()).count();
            const auto update = routeGamepadControls.Update(sample.buttons, sample.leftX, sample.leftY, sample.otherInput, false, false, now);
            if (update.exit) { CancelRouteGamepad(DisplayLanguage::Choose("已取消打开攻略", "Guide canceled")); return; }
        }
        ScaledText(ImGui::GetForegroundDrawList(), OverlayUiScale::Part::Hint, ImVec2(20, static_cast<float>(rect.bottom - 34*OverlayUiScale::Frame(OverlayUiScale::Part::Hint))),
            IM_COL32(255, 230, 155, 255), DisplayLanguage::Choose("正在打开当前目标攻略 · B 取消并退出", "Opening target guide · B Cancel and exit"));
        return;
    }
    if (routeGamepadSession != state.sessionId) {
        CancelGesture(); gesture = {}; clicks.clear();
        routeGamepadSession = state.sessionId; routeGamepadControls.Reset(); routeGamepadCursorMode = false;
        routeGamepadCursor = {rect.right / 2.0, rect.bottom / 2.0};
        routeGamepadSelected.clear(); routeGamepadToolbarSignature.clear(); routeGamepadRequestedTool.clear();
    }
    const auto buttons = RouteGamepadButtons();
    if (buttons.empty()) { CancelRouteGamepad(DisplayLanguage::Choose("当前没有可用的路线按钮", "No route actions available")); return; }
    std::string signature;
    for (const auto& button : buttons) signature += button.key + "|";
    if (signature != routeGamepadToolbarSignature) {
        if (gesture.active) { CancelGesture(); gesture = {}; }
        routeGamepadControls.Reset(); routeGamepadToolbarSignature = signature;
    }
    if (std::none_of(buttons.begin(), buttons.end(), [](const auto& value) { return value.key == routeGamepadSelected; }))
        routeGamepadSelected = buttons.front().key;
    if (suppressFrameInput) {
        // Layout is UI state, not loss of the actual game/map/input host. Keep
        // that session alive, but require neutral input before another action.
        bridge.DiscardPendingInput(routeGamepadSession); routeGamepadControls.Reset();
        CancelGesture(); gesture = {}; routeGamepadCursorMode = false; routeGamepadRequestedTool.clear();
    }
    const auto frameSamples = suppressFrameInput ? std::vector<RouteGamepadBridge::Sample>{} : bridge.Drain(routeGamepadSession);
    for (const auto& sample : frameSamples) {
        if (!RouteGamepadFocused() || Clock::now() - sample.receivedAt > std::chrono::milliseconds(200)) {
            CancelRouteGamepad(DisplayLanguage::Choose("焦点或输入时效已变化，已取消本次操作", "Focus changed or input expired. Action canceled.")); return;
        }
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(sample.receivedAt.time_since_epoch()).count();
        const auto pointMode = planningBinding.tool == "point";
        const auto update = routeGamepadControls.Update(sample.buttons, sample.leftX, sample.leftY, sample.otherInput,
            routeGamepadCursorMode, planningBinding.tool == "start", now, pointMode);
        if (update.cancelDraw) { CancelGesture(); gesture = {}; }
        if (update.exit) {
            if (routeGamepadCursorMode && pointMode) {
                const auto current = RoutePlanningService::View();
                const auto result = RoutePlanningService::Command({{"profileId",current.profileId},
                    {"expectedSceneId",current.sceneId},{"expectedGeneration",current.generation},
                    {"expectedRevision",current.revision},{"action","tool"},{"tool","pan"}});
                PlanningResult(result);
                if (!result.value("accepted",false)) { CancelRouteGamepad(planningNotice); return; }
                routeGamepadCursorMode = false; routeGamepadControls.Reset(); routeGamepadSelected = "route:tool:pan";
            } else { CancelRouteGamepad(DisplayLanguage::Choose("已退出路线工具栏", "Left route toolbar")); return; }
            break;
        }
        if (update.direction) NavigateRouteToolbar(buttons, update.direction);
        if (update.activate && !routeGamepadCursorMode) {
            const auto selected = std::find_if(buttons.begin(), buttons.end(), [](const auto& value) { return value.key == routeGamepadSelected; });
            if (selected != buttons.end()) {
                const POINT center{static_cast<LONG>((selected->left + selected->right) / 2), static_cast<LONG>((selected->top + selected->bottom) / 2)};
                if (selected->key == "route:guide") {
                    const auto route = RoutePlanningService::View();
                    if (route.profileId != displayedProfile || !route.active || route.active->id != displayedRouteId ||
                        route.currentTargetIndex < 0 || route.currentTargetIndex >= static_cast<int>(route.active->stops.size()) ||
                        AutoRoute::Key(route.active->stops[route.currentTargetIndex]) != displayedRouteTarget) {
                        planningNotice = DisplayLanguage::Choose("当前目标已变化，请重新选择", "Target changed. Select again."); break;
                    }
                    bridge.Update(routeGamepadSession, "handoff", routeGamepadSelected, planningBinding.tool, false, DisplayLanguage::Choose("正在打开当前目标攻略", "Opening target guide"));
                    routeGamepadControls.Reset();
                    DrawItemBase::PublishMarkerEvent({{"type", "markerGuideShortcut"}, {"gamepad", true},
                        {"profileId", displayedProfile}, {"gameHwnd", state.gameHwnd}, {"sourceHwnd", state.hostHwnd},
                        {"contextGeneration", state.contextGeneration}, {"routeId", displayedRouteId}, {"key", displayedRouteTarget},
                        {"screenX", center.x}, {"screenY", center.y}});
                    return;
                }
                clicks.push_back({selected->key, false, center, displayedProfile, displayedRouteId, displayedRouteTarget,
                    planningBinding.scene, planningBinding.generation, planningBinding.enabled, true});
                if (selected->key == "route:tool:box" || selected->key == "route:tool:lasso" ||
                    selected->key == "route:tool:point" || selected->key == "route:tool:start")
                    routeGamepadRequestedTool = selected->key.substr(11);
                else if (selected->key == "route:tool:pan" && planningBinding.enabled)
                    routeGamepadRequestedTool = "pan";
            }
            break; // Toolbar commands may replace its buttons/revision; next frame rebinds.
        }
        if (!routeGamepadCursorMode) continue;
        const double speed = std::max(220.0, rect.right * .30);
        routeGamepadCursor.x = std::clamp(routeGamepadCursor.x + update.dx * speed, 0.0, static_cast<double>(rect.right));
        routeGamepadCursor.y = std::clamp(routeGamepadCursor.y + update.dy * speed, 0.0, static_cast<double>(rect.bottom));
        if (update.togglePoint) {
            const POINT position{static_cast<LONG>(origin.x + routeGamepadCursor.x),
                static_cast<LONG>(origin.y + routeGamepadCursor.y)};
            const auto target = Hit(position.x, position.y);
            const auto pointTarget = RouteSnapSelectionTarget(target);
            if (RoutePointActionFor(target) == RoutePointAction::Toggle) {
                if (clicks.size() < 16)
                    clicks.push_back({pointTarget, false, position, displayedProfile, {}, {},
                        planningBinding.scene, planningBinding.generation, true, true});
            } else SnapRouteCursorToNearest(routeGamepadCursor.x, routeGamepadCursor.y, origin,
                rect.right, rect.bottom);
        }
        if (update.beginDraw && !pointMode) {
            gesture = {}; gesture.active = true; gesture.tool = planningBinding.tool; gesture.binding = planningBinding;
            gesture.current = routeGamepadCursor; gesture.path.push_back(routeGamepadCursor);
        }
        if (gesture.active) UpdateGesture({static_cast<LONG>(origin.x + routeGamepadCursor.x), static_cast<LONG>(origin.y + routeGamepadCursor.y)});
        if (update.commitDraw) {
            if (gesture.active && !gesture.cancelled && SamePlanningView(gesture.binding, planningBinding) && RouteGamepadFocused()) {
                pendingGesture = std::move(gesture); gesture = {}; CommitPendingGesture();
                // Adding a selection advances the draft generation. Returning to
                // pan must bind to that result, never reuse the pre-commit epoch.
                const auto notice = planningNotice;
                const auto committed = RoutePlanningService::View();
                if (committed.profileId == displayedProfile && committed.sceneId == planningBinding.scene &&
                    committed.enabled && committed.tool != "pan" && RouteGamepadFocused()) {
                    const auto result = RoutePlanningService::Command({{"profileId", committed.profileId},
                        {"expectedSceneId", committed.sceneId}, {"expectedGeneration", committed.generation},
                        {"expectedRevision", committed.revision}, {"action", "tool"}, {"tool", "pan"}});
                    PlanningResult(result);
                    if (result.value("accepted", false) && !notice.empty()) planningNotice = notice;
                }
                routeGamepadCursorMode = false; routeGamepadControls.Reset();
            } else { CancelGesture(); gesture = {}; planningNotice = DisplayLanguage::Choose("地图画面已变化，本次圈选已取消", "Map changed. Selection canceled."); }
            break;
        }
    }
    bridge.Update(routeGamepadSession, routeGamepadCursorMode ? "cursor" : "toolbar", routeGamepadSelected,
        planningBinding.tool, gesture.active && !gesture.cancelled, planningNotice);
    auto* draw = ImGui::GetForegroundDrawList();
    if (routeGamepadCursorMode) {
        const ImVec2 point(static_cast<float>(routeGamepadCursor.x), static_cast<float>(routeGamepadCursor.y));
        draw->AddCircle(point, 10, IM_COL32(99, 216, 232, 255), 0, 2);
        draw->AddLine(ImVec2(point.x - 16, point.y), ImVec2(point.x + 16, point.y), IM_COL32_WHITE, 1);
        draw->AddLine(ImVec2(point.x, point.y - 16), ImVec2(point.x, point.y + 16), IM_COL32_WHITE, 1);
    } else for (const auto& button : buttons) if (button.key == routeGamepadSelected)
        draw->AddRect(ImVec2(static_cast<float>(button.left - origin.x - 2), static_cast<float>(button.top - origin.y - 2)),
            ImVec2(static_cast<float>(button.right - origin.x + 2), static_cast<float>(button.bottom - origin.y + 2)), IM_COL32(99, 216, 232, 255), 6, 0, 3);
    const char* hint = routeGamepadCursorMode ? (planningBinding.tool == "point" ?
        DisplayLanguage::Choose("左摇杆移动光标 · A 切换点位 · B 返回工具栏", "Left stick Move · A Toggle · B Toolbar") : DisplayLanguage::Choose("左摇杆移动光标 · 按住 A 圈选，松开提交 · B 退出", "Left stick Move · Hold A Select · Release to apply · B Exit")) :
        DisplayLanguage::Choose("左摇杆 / 方向键选择 · A 确认 · B 退出", "Left stick / D-pad Select · A Confirm · B Exit");
    draw->AddText(RuntimeStatusBar::UiFont(), 18 * OverlayUiScale::Frame(OverlayUiScale::Part::Hint),
        ImVec2(20, static_cast<float>(rect.bottom - 34 * OverlayUiScale::Frame(OverlayUiScale::Part::Hint))), IM_COL32(150, 239, 248, 255), hint);
}
}

void DrawMarkerInteraction::Initialize(HWND gameWindow) {
    if (mouseHook || keyboardHook) Shutdown();
    game = gameWindow;
    escapeKey.Reset(); planningEscapeRequested.reset(); ordinaryEscapeRequested = false; escapeWasDown = false;
    RuntimeHotkeyPressOwnership::Reset();
    guideRequests.clear();
    guideKeyOwnership.Reset();
    for (std::size_t index = 0; index < guideKeys.size(); ++index) {
        guideKeys[index].Reset();
        if ((GetAsyncKeyState(static_cast<int>(index)) & 0x8000) != 0) guideKeys[index].Handle(true, false, false, false);
    }
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) escapeKey.Handle(true, false, false, false);
    // The keyboard hook stays installed for the session: the configured guide and completion keys are
    // swallowed while the game is focused. The mouse hook only exists while the map publishes clickable
    // regions, see SyncMouseHook.
    keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProcedure, GetModuleHandleW(nullptr), 0);
    if (!keyboardHook) {
        StructuredLogger::Record("error", "routes", "route-escape-input-unavailable", std::to_string(GetLastError()));
        planningNotice = DisplayLanguage::Choose("Esc 接管不可用，请用工具条切换移动模式", "Esc unavailable. Select Pan on the toolbar.");
    }
    SyncMouseHook();
}
// The mouse hook decides synchronously whether a click belongs to the overlay, so it can only be
// installed while the map publishes clickable regions. Installed for the whole session it would route
// every mouse event of the game through this frame-paced thread and add that frame's work, including
// the present that blocks on the compositor, to the player's mouse latency.
void DrawMarkerInteraction::SyncMouseHook() {
    const auto transition = OverlayPacing::PlanMouseHook(mapInteractive, regionsAt, Clock::now(),
        leftCapture.owned || rightCapture.owned, gesture.active, Isolation::Enabled(Isolation::kMarkerMouseHook));
    const bool wanted = transition.wanted;
    if (wanted == (mouseHook != nullptr)) return;
    if (wanted) {
        mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProcedure, GetModuleHandleW(nullptr), 0);
        if (!mouseHook) StructuredLogger::Record("error", "markers", "marker-input-unavailable", std::to_string(GetLastError()));
    } else {
        UnhookWindowsHookEx(mouseHook);
        mouseHook = nullptr;
        leftCapture = {}; rightCapture = {};
        // The mouse-up may already have queued the final lasso/box operation.
        // Let DrawMap validate and commit it even when isolation removes the hook.
        if (transition.discardGestureState) { gesture = {}; pendingGesture.reset(); }
    }
}
std::string DrawMarkerInteraction::HookState() {
    return "mouse=" + std::string(mouseHook ? "on" : "off") + " keyboard=" + std::string(keyboardHook ? "on" : "off");
}
void DrawMarkerInteraction::Shutdown() {
    MapToolsBridge::Shared().Unregister(0);
    Clear();
    LeaveMap();
    dismissRequested.reset();
    if (mouseHook) UnhookWindowsHookEx(mouseHook);
    if (keyboardHook) UnhookWindowsHookEx(keyboardHook);
    mouseHook = nullptr; game = nullptr; leftCapture = {}; rightCapture = {};
    keyboardHook = nullptr; escapeKey.Reset(); planningEscapeRequested.reset(); ordinaryEscapeRequested = false;
    RuntimeHotkeyPressOwnership::Reset();
    for (auto& key : guideKeys) key.Reset();
    guideKeyOwnership.Reset();
    guideRequests.clear();
    gesture = {}; planningBinding = {}; pendingGesture.reset();
}
void DrawMarkerInteraction::BeginFrame() {
    // The mouse hook follows whether the map published clickable regions, so it stays removed during
    // ordinary gameplay and never adds this thread's frame work to the player's mouse input.
    SyncMouseHook();
    // Sample every frame, including blank areas; mouse activation itself comes
    // only from hook-owned clicks, never from a click that reached the game.
    for (auto click = clicks.begin(); click != clicks.end();) {
        if (click->target != "maptools:open") { ++click; continue; }
        const auto current = GamepadContextSnapshot::Shared().Read(DrawItemBase::MarkerProfile());
        if (!click->right && click->profile == current.profileId && click->generation == current.generation && current.running && current.bigMap &&
            current.observable && DrawItemBase::IsMarkerGameFocused(game))
            DrawItemBase::PublishMarkerEvent({{"type", "markerMapToolsRequested"}, {"profileId", current.profileId},
                {"gameHwnd", current.gameHwnd}, {"contextGeneration", current.generation},
                {"screenX", click->position.x}, {"screenY", click->position.y}});
        click = clicks.erase(click);
    }
    const auto tools = MapToolsBridge::Shared().Read(DrawItemBase::MarkerProfile());
    if (toolsSession && (!tools.registered || tools.sessionId != toolsSession || tools.inputRevision != toolsInputRevision)) {
        CancelGesture(); gesture = {}; leftCapture.cancelled = true; rightCapture.cancelled = true;
        toolsControls.Reset(); toolsCursorVisible = false;
    }
    while (!guideRequests.empty()) {
        auto event = std::move(guideRequests.front()); guideRequests.pop_front();
        // Focus and identity were captured on the owned key-down. The UI
        // validates this frozen session before completing or opening a guide.
        DrawItemBase::PublishMarkerEvent(std::move(event));
    }
    if (handEscapeRequested) {
        handEscapeRequested = false;
        const auto& handView = renderedHandView;
        if (AutoRoute::HandDrawingInputAllowed(handView.handDrawnActive||handView.handDrawnTypeChoosing,
                handView.handDrawnTypeChoosing?handView.sceneId:handView.handDrawnSceneId, planningBinding.scene, DrawItemBase::IsMarkerGameFocused(game),
                mapInteractive && planningBinding.valid && planningBinding.presented.Fresh() &&
                planningBinding.profile == handView.profileId && handView.profileId == DrawItemBase::MarkerProfile())) {
            ClearSelection(); clicks.clear(); leftCapture.cancelled = true; rightCapture.cancelled = true; CancelGesture();
            // Escape ends the drawing; it does not throw it away. The toolbar cannot be opened while
            // the drawing is still taking clicks, so discarding here would destroy work the player
            // never had a chance to save.
            const auto result = RoutePlanningService::Command({{"action", "handFinish"}, {"profileId", handView.profileId}});
            if (!result.value("accepted", false))
                StructuredLogger::Record("warn", "routes", "hand-drawn-finish-failed", result.value("message", ""));
        }
    }
    if (planningEscapeRequested) {
        const auto request = *planningEscapeRequested; planningEscapeRequested.reset();
        ClearSelection(); clicks.clear(); leftCapture.cancelled = true; rightCapture.cancelled = true; CancelGesture();
        // While drawing by hand, Escape means "leave the drawing" rather than "go back to pan": the
        // selection toolbar is not open, so returning to pan would leave the player still recording.
        const auto& handView = renderedHandView;
        if (handView.handDrawnActive && DrawItemBase::IsMarkerGameFocused(game))
            PlanningResult(RoutePlanningService::Command({{"action", "handCancel"}, {"profileId", request.profile}}));
        else if (!request.cancelOnly && DrawItemBase::IsMarkerGameFocused(game) && RoutePlanningService::PlanningMode())
            PlanningResult(RoutePlanningService::Command({{"action", "tool"}, {"tool", "pan"},
                {"profileId", request.profile}, {"expectedSceneId", request.scene}, {"expectedGeneration", request.generation}}));
    }
    // Poll only as a best-effort ordinary-mode fallback if hook installation
    // failed. Planning Esc ownership is decided on down/up before the game.
    const bool escape = !keyboardHook && (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if (ordinaryEscapeRequested || (escape && !escapeWasDown) || dismissRequested) {
        if (!dismissRequested) RequestDismiss("escape");
        DismissReader(std::move(*dismissRequested));
        ClearSelection(); clicks.clear(); leftCapture.cancelled = true; rightCapture.cancelled = true;
        CancelGesture();
    }
    ordinaryEscapeRequested = false;
    dismissRequested.reset();
    escapeWasDown = escape;
    const auto gamepad = RouteGamepadBridge::Shared().Read();
    if (gamepad.active && !RouteGamepadFocused()) CancelRouteGamepad(DisplayLanguage::Choose("输入窗口已失焦，已取消本次操作", "Window lost focus. Action canceled."));
    if (!DrawItemBase::IsMarkerGameFocused(game) && !ToolsFocused()) {
        const bool browsing = GuideBrowsing();
        if (!browsing || !GuideMapHit(leftCapture.target, false, leftCapture.planning, handDrawMode)) leftCapture.cancelled = true;
        rightCapture.cancelled = true;
        if (!RouteGamepadFocused()) {
            std::erase_if(clicks, [browsing](const Click& click) {
                return !browsing || click.gamepad || !GuideMapHit(click.target, click.right, click.planning, handDrawMode);
            });
            CancelGesture();
        }
    }
}
bool DrawMarkerInteraction::QueueHandPointAtCursor() {
    const auto view=RoutePlanningService::View();POINT cursor{};GetCursorPos(&cursor);
    if(!AutoRoute::HandDrawingInputAllowed(view.handDrawnActive,view.handDrawnSceneId,planningBinding.scene,
        DrawItemBase::IsMarkerGameFocused(game),planningBinding.valid&&planningBinding.presented.Fresh())||
        planningBinding.profile!=view.profileId||!handDrawMode)return false;
    const auto hit=Hit(cursor.x,cursor.y);if(!HandNodeAtHit(hit,view).empty())return true;
    const Coordinate point={static_cast<double>(cursor.x-planningBinding.origin.x),static_cast<double>(cursor.y-planningBinding.origin.y)};
    if(point.x<0||point.y<0||point.x>planningBinding.rect.right||point.y>planningBinding.rect.bottom||
        planningBinding.panel.Contains(point.x,point.y)||hit.starts_with("route:")||hit=="panel"||hit.starts_with("page:"))return false;
    const auto roc=RelativeCoordinates::ImgMapCoordToROC(ScreenToMapImage(planningBinding,point),view.handDrawnSceneId);
    const auto key=hit.starts_with("p:")||hit.starts_with("g:")?hit.substr(2):std::string{};
    if(handCommands.size()<16)handCommands.push_back({{"action","handPoint"},{"profileId",view.profileId},
        {"expectedSceneId",view.handDrawnSceneId},{"expectedGeneration",view.generation},{"expectedHandRevision",view.handRevision},
        {"x",roc.x},{"y",roc.y},{"key",key}});
    handDelete.Reset();return true;
}
void DrawMarkerInteraction::Clear() {
    handCommands.clear();handMouse={};handDelete.Reset();
    GamepadCursorTargets::Shared().Clear();
    GamepadCursorGeometry::Shared().Clear();
    MapToolsBridge::Shared().PublishFrame(false);
    RouteGamepadBridge::Shared().PublishFrame(false, {}, 0);
    CancelRouteGamepad(DisplayLanguage::Choose("地图画面不可用，已取消本次操作", "Map unavailable. Action canceled."));
    routeGamepadSession = 0;
    autoReplanPending.reset();gapFillPending.reset();
    mapInteractive = false; regions.clear(); clicks.clear();
    // Clear transient input immediately, but keep the service's drawing. Only
    // fresh gameplay evidence from App can confirm that the map was closed.
    handDrawMode = false;monsterIconsExpanded=false;handFarmPrompt=false; handEscapeRequested = false;
    const auto current = GamepadContextSnapshot::Shared().Read(DrawItemBase::MarkerProfile());
    for (auto* capture : {&leftCapture, &rightCapture})
        if (!(capture->owned && capture->target == "maptools:open" && capture->generation == current.generation &&
            current.bigMap && current.observable && DrawItemBase::IsMarkerGameFocused(game))) capture->cancelled = true;
    CancelGesture(); planningBinding.valid = false;
    RoutePlanningService::MapUnavailable();
    ClearSelection();
    if (current.observable && current.gameplay) LeaveMap();
}

void DrawMarkerInteraction::DrawMapToolsLauncher(const RECT& rect, HWND gameWindow) {
    const auto profile = DrawItemBase::MarkerProfile();
    const auto state = MapToolsBridge::Shared().Read(profile);
    // Registration precedes the first presented frame. Keep the compass painted
    // below the preparing panel until the game hands over focus, without a second hit target.
    if (state.registered && (state.interactive || GetForegroundWindow() != gameWindow)) return;
    const auto current = GamepadContextSnapshot::Shared().Read(profile);
    if (!current.running || !current.observable || !current.bigMap || !DrawItemBase::IsMarkerGameFocused(gameWindow)) return;
    const double scale = std::min({OverlayUiScale::Effective(OverlayUiScale::Part::Tools, GetDpiForWindow(gameWindow), rect.right, rect.bottom), rect.right/56.0, rect.bottom/80.0});
    const double radius = 28 * scale, x = rect.right / 2.0, y = rect.bottom - (24 + 28) * scale;
    if (x < radius || y < radius) return;
    POINT origin{}; if (!GameCaptureTarget::Origin(gameWindow, origin)) return;
    auto* draw = ImGui::GetForegroundDrawList();
    const ImVec2 center(static_cast<float>(x), static_cast<float>(y));
    // The off-white compass needle and a short brass arc use the same 56 DIP
    // target as the map hit tester. Pressing changes only the inset artwork.
    POINT mouse{};
    const bool hot = GetCursorPos(&mouse) && std::hypot(mouse.x - origin.x - x, mouse.y - origin.y - y) <= radius;
    const bool down = !state.registered && hot && leftCapture.owned && !leftCapture.cancelled && leftCapture.target == "maptools:open";
    const float unit = static_cast<float>(scale);
    const float face = static_cast<float>(radius) - (down ? 2.0f * unit : 0.0f);
    auto at = [&](float dx, float dy) { return ImVec2(center.x + dx * unit, center.y + dy * unit); };
    // 底部中央黑曜石罗盘启动钮：常态细银边+香槟金星芒，悬停亮金外环
    const auto gold = hot ? IM_COL32(0xEF, 0xE0, 0xB8, 255) : IM_COL32(0xDE, 0xC4, 0x86, 255);
    draw->AddCircleFilled(at(0, 3), face, IM_COL32(0, 0, 0, 96));
    draw->AddCircleFilled(center, face, hot ? IM_COL32(0x20, 0x23, 0x2B, 252) : IM_COL32(0x13, 0x15, 0x19, 246));
    draw->AddCircle(center, face - unit, hot ? gold : IM_COL32(0x3D, 0x41, 0x4A, 245), 48, (hot ? 1.8f : 1.3f) * unit);
    draw->PathArcTo(center, face - unit, -2.22f, -0.92f, 16);
    draw->PathStroke(gold, 0, 2.2f * unit);
    draw->AddCircle(center, 15.5f * unit, IM_COL32(0x34, 0x39, 0x44, 180), 36, unit);
    // 精密四角罗盘星芒
    const ImVec2 star[8] = {
        at(0, -13), at(3.2f, -3.2f), at(13, 0), at(3.2f, 3.2f),
        at(0, 13), at(-3.2f, 3.2f), at(-13, 0), at(-3.2f, -3.2f)
    };
    draw->AddPolyline(star, 8, gold, ImDrawFlags_Closed, 1.5f * unit);
    draw->AddCircleFilled(center, 2.6f * unit, IM_COL32(0x13, 0x15, 0x19, 255));
    if (state.registered) return;
    hitClientRect = rect; displayedProfile = profile;
    AddRegion(x, y, radius, radius, origin, "maptools:open");
    mapInteractive = true;
    regionsAt = Clock::now();
}

std::uint64_t DrawMarkerInteraction::IconTextureLookupMicros() { return iconTextureLookupMicros; }

void DrawMarkerInteraction::DrawIcon(const ItemDatas& item, LayeredMap::MarkerRole layeredRole, ImVec2 position, float radius, bool highlighted, bool completed, std::size_t count, bool layeredBadge, bool current) {
    // Reuse the role that admitted this marker to the layout, including route exceptions.
    if (layeredRole == LayeredMap::MarkerRole::Hidden) return;
    const bool otherFloor = layeredRole == LayeredMap::MarkerRole::Above ||
        layeredRole == LayeredMap::MarkerRole::Below;
    // Charged to whoever asked for this icon; a cache hit is a couple of hash lookups, a miss
    // pays for the decode.
    const auto lookupStarted = Clock::now();
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;
    if (const auto cached = DrawItemBase::itemTextureIndex.find(item.nameId); cached != DrawItemBase::itemTextureIndex.end())
        texture = DrawItemBase::itemsTextureData[cached->second].texture;
    if (!texture && DrawItemBase::IsValidItemNameId(item.nameId)) {
        int width = 0, height = 0;
        bool loaded = false;
        const auto external = DrawItemBase::GetExternalIconPath(item.nameId);
        if (!external.empty()) loaded = ImGuiOverWindows::LoadTextureFromPath(external.c_str(), &texture, &width, &height);
        if (!loaded && !ResourceSnapshotContext::Strict()) {
            const auto name = L"IDB_PNG_" + std::wstring(item.nameId.begin(), item.nameId.end());
            loaded = ImGuiOverWindows::LoadTextureFromResource(name.c_str(), &texture, &width, &height);
        }
        if (loaded) {
            // The index goes in first, so its subscript is the slot the vector is about to take.
            DrawItemBase::itemTextureIndex.emplace(item.nameId, DrawItemBase::itemsTextureData.size());
            DrawItemBase::itemsTextureData.emplace_back(item.nameId, texture);
        }
    }
    iconTextureLookupMicros += static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - lookupStarted).count());
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto color = highlighted ? IM_COL32(67, 226, 138, 255) : IM_COL32(232, 190, 116, completed ? 120 : 240);
    // 45% is the same dimming completed markers already use: "present, but not where you are".
    const float opacity = otherFloor ? 0.45f : (completed ? 0.45f : 0.95f);
    if (texture) DrawItemBase::RenderPointCircle(reinterpret_cast<ImTextureID>(texture.Get()), position, radius, opacity, color);
    else if (AutoRoute::IsFreeStop(item)) {
        DrawFreePointBadge(draw,position,AutoRoute::FreePointLabel(item.freeIcon,item.freeDisplayOrder),
            current&&!completed,completed,highlighted,radius);
    } else {
        draw->AddCircleFilled(position, radius, IM_COL32(33, 39, 48, otherFloor ? 120 : 220));
        draw->AddCircle(position, radius, color, 0, 2);
    }
    if (count > 1) {
        const auto label = std::to_string(count);
        const float fontSize = std::max(7.5f, radius * 1.15f);
        const auto size = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0, label.c_str());
        const ImVec2 badge(position.x + radius * 0.72f, position.y - radius * 0.65f);
        draw->AddCircleFilled(badge, std::max(9.0f, size.x * 0.55f + 3), IM_COL32(33, 55, 78, 255));
        draw->AddText(ImGui::GetFont(), fontSize, ImVec2(badge.x - size.x / 2, badge.y - size.y / 2), IM_COL32_WHITE, label.c_str());
    }
    // A collectible that lives in a layered map ("分层地图") carries a floor id. The official
    // map marks those with a small stacked-layers glyph so the layer is visible before you
    // enter it; the same badge serves the large map and the minimap because both draw here.
    // On the floor you are standing on the marker stops being a hint, and on another floor
    // of the same map the direction marker replaces it.
    if (!item.layer.floorId.empty() && layeredBadge && layeredRole != LayeredMap::MarkerRole::Current) {
        const ImVec2 corner(position.x + radius * 0.74f, position.y + radius * 0.74f);
        const float badgeRadius = std::max(6.5f, radius * 0.5f);
        if (otherFloor) DrawFloorDirectionBadge(draw, corner, badgeRadius, layeredRole == LayeredMap::MarkerRole::Above);
        else DrawStackedLayersBadge(draw, corner, badgeRadius);
    }
}

namespace {
DrawMarkerInteraction::MapRenderStats mapRenderStats;
double RenderElapsedMs(Clock::time_point started) {
    return std::chrono::duration<double, std::milli>(Clock::now() - started).count();
}
struct MapRenderTimer {
    Clock::time_point started = Clock::now();
    bool accepted = false;
    ~MapRenderTimer() {
        if (!accepted) return;
        // Constructed before frame-owned values: include their destruction,
        // which the individual read/layout/icon timers cannot otherwise see.
        const double elapsed = RenderElapsedMs(started);
        mapRenderStats.totalMs += elapsed;
        mapRenderStats.maxTotalMs = std::max(mapRenderStats.maxTotalMs, elapsed);
        if (elapsed >= 50.0)
            Diagnostics::Record("map-marker-build-slow", "elapsedMs=" + std::to_string(elapsed));
    }
};
}

DrawMarkerInteraction::MapRenderStats DrawMarkerInteraction::TakeMapRenderStats() {
    return std::exchange(mapRenderStats, {});
}

void DrawMarkerInteraction::DrawMap(const RECT& rect, HWND gameWindow, const ItemMarkerFrame& frame,
    const OverlayScreenTransform& motion, bool showCompleted, const PresentedOverlayFrame* presented) {
    MapRenderTimer frameTimer;
    DrawItemBase::UpdateMarkerContext(frame.sceneName);
    const auto nextContext = DrawItemBase::MarkerProfile() + ":" + frame.sceneName;
    if (context != nextContext) {
        LeaveMap();
        ClearSelection(); CancelGesture(); regions.clear(); clicks.clear();
        leftCapture.cancelled = true; rightCapture.cancelled = true; context = nextContext;
    }
    if (frame.profileId != DrawItemBase::MarkerProfile()) { Clear(); return; }
    const auto completionStarted = Clock::now();
    const auto completions = DrawItemBase::ReadPointRenderCompletions(frame.sceneName);
    mapRenderStats.completionReadMs += RenderElapsedMs(completionStarted);
    if (!completions.Compatible(frame.profileId) || frame.profileId != DrawItemBase::MarkerProfile()) {
        Clear();
        return;
    }
    ++mapRenderStats.frames;
    frameTimer.accepted = true;
    const auto completed = [&](const ItemDatas& item) {
        const auto started = Clock::now();
        const bool value = completions.Contains(item);
        ++mapRenderStats.completionQueries;
        mapRenderStats.completionLookupMs += RenderElapsedMs(started);
        return value;
    };
    displayedProfile = frame.profileId;
    hitClientRect = rect;
    if (observedGapFilterRevision != GapFillFilter::Revision()) {
        observedGapFilterRevision=GapFillFilter::Revision();ClearSelection();clicks.clear();handCommands.clear();
        GamepadCursorTargets::Shared().Clear();GamepadCursorGeometry::Shared().Clear();
    }
    if(gapFillPending && (*gapFillPending==GapFillFilter::Enabled() || Clock::now()-gapFillRequestedAt>std::chrono::seconds(3))) {
        planningNotice=*gapFillPending==GapFillFilter::Enabled()?DisplayLanguage::Choose("查漏补缺设置已更新", "Missing marker settings updated"):DisplayLanguage::Choose("查漏补缺设置未生效，请重试", "Could not update missing markers. Retry.");gapFillPending.reset();
    }
    const float markerScale = OverlayUiScale::Frame(OverlayUiScale::Part::MapMarker);
    const float radius = OverlayUiScale::MarkerRadius(OverlayUiScale::Part::MapMarker);
    POINT origin{}; if (!GameCaptureTarget::Origin(gameWindow, origin)) return;
    POINT cursor{}; GetCursorPos(&cursor);
    const double mouseX = cursor.x - origin.x, mouseY = cursor.y - origin.y;
    const auto previousPlanning = RoutePlanningService::View();
    // While a route is being drawn by hand the drawing is the plan being shown. It is not a
    // "preview" because that word is tied to the selection mode, which hand drawing never enters.
    // A drawing is "shown" from the first recorded point until it is saved or discarded — not only
    // while clicks are still being taken. Leaving the drawing with Escape must not make its start,
    // end, numbered marks and selected points vanish: nothing has been decided about it yet.
    const int displayedScene = Scene::SceneNameToId(frame.sceneName);
    if (autoReplanPending) {
        if (*autoReplanPending == previousPlanning.autoReplanEnabled) {
            autoReplanPending.reset(); planningNotice = previousPlanning.autoReplanEnabled ? DisplayLanguage::Choose("实时规划已开启", "Live routing on") : DisplayLanguage::Choose("实时规划已关闭", "Live routing off");
        } else if (Clock::now() - autoReplanRequestedAt > std::chrono::seconds(3)) {
            autoReplanPending.reset(); planningNotice = DisplayLanguage::Choose("实时规划设置未生效，请重试", "Could not update live routing. Retry.");
        }
    }
    if (previousPlanning.farmNoticeSerial != observedFarmNoticeSerial) {
        observedFarmNoticeSerial = previousPlanning.farmNoticeSerial;
        if (!previousPlanning.farmNotice.empty()) planningNotice = previousPlanning.farmNotice;
    }
    // While a route is being drawn by hand, show what the next click would record. It is drawn near
    // the end of this function, after the hit regions are rebuilt, so that it answers the very
    // question the click answers.
    const auto mapTools = MapToolsBridge::Shared().Read(frame.profileId);
    const auto observedPanel = ToolsPanel(mapTools, origin);
    const auto floor = LayeredMap::Read();
    const auto scope = AutoRoute::BulkScopeFor(floor, displayedScene);
    const AutoRoute::RouteMarkerDisplay observedMarkers(floor, previousPlanning,
        RoutePlanningService::DrawingVisibility(), displayedScene, frame.profileId, false);
    AutoRoute::ViewportCandidates eligible(scope), displayedMarkers;
    if (GapFillFilter::Enabled() || previousPlanning.enabled || previousPlanning.active || previousPlanning.handDrawnActive) for (const auto& item : frame.markers) {
        if (!DrawItemBase::AllowsGapFill(frame.sceneName, item)) continue;
        if(observedMarkers.RoleFor(item)==LayeredMap::MarkerRole::Hidden)continue;
        const auto position = motion.Apply(item.screenCoordiante);
        displayedMarkers.Add(item, position, rect.right, rect.bottom,
            (previousPlanning.enabled || !showCompleted) && completed(item), false);
        eligible.Add(item, position, rect.right, rect.bottom,
            (previousPlanning.handDrawnActive&&showCompleted)?false:completed(item), observedPanel.Contains(position.x, position.y));
    }
    const int sceneId = displayedScene;
    RoutePlanningService::ObserveMap(sceneId, eligible.inViewport, &displayedMarkers.inViewport, scope);
    auto planning = RoutePlanningService::View();
    PlanningBinding currentBinding;
    currentBinding.origin = origin; currentBinding.rect = rect; currentBinding.profile = frame.profileId;
    currentBinding.scene = sceneId; currentBinding.tool = mapTools.registered ? mapTools.canvasTool : "pan";
    currentBinding.enabled = planning.enabled;
    currentBinding.toolsSession = mapTools.registered ? mapTools.sessionId : 0;
    currentBinding.toolsInputRevision = mapTools.inputRevision;
    currentBinding.toolsLayoutRevision = mapTools.layoutRevision;
    currentBinding.filterRevision = frame.filterRevision;
    currentBinding.generation = planning.generation; currentBinding.revision = planning.revision;
    currentBinding.panel = observedPanel;
    currentBinding.candidates = std::move(eligible.onCanvas); currentBinding.positions = std::move(eligible.canvasPositions);
    for (const auto& item : planning.selected) currentBinding.selectedKeys.insert(AutoRoute::Key(item));
    if (presented && presented->source) {
        currentBinding.presented = presented->ForPlanning();
        currentBinding.valid = presented->Fresh() && presented->mapVisible && frame.filterRevision == DrawItemBase::MarkerFilterRevision() &&
            presented->source->viewportScene == sceneId && presented->source->mapMotion.pixelsPerUnit > 0 &&
            std::isfinite(presented->motion.scale) && presented->motion.scale > 0 &&
            presented->source->clientRect.right == rect.right && presented->source->clientRect.bottom == rect.bottom &&
            (!planning.enabled || planning.sceneId == sceneId);
    }
    planningBinding = std::move(currentBinding);
    if (gesture.active && !gesture.cancelled && !SamePlanningView(gesture.binding, planningBinding)) {
        gesture.cancelled = true; planningNotice = DisplayLanguage::Choose("地图或选择已变化，本次圈选已取消", "Map or selection changed. Selection canceled.");
    }
    CommitPendingGesture();
    planning = RoutePlanningService::View();
    // MapClosed can cancel the draft on the detection thread between service reads.
    // Derive these flags from the same local snapshot whose draft is rendered below.
    const bool drafting = planning.handDraft.has_value() && planning.handDrawnSceneId == displayedScene;
    // Mouse gestures belong to an active editor even before its first point exists.
    const bool drawing = planning.HandDrawingInScene(displayedScene);
    const auto visibility = RoutePlanningService::DrawingVisibility();
    const bool showActiveRouteOnMap = !visibility.hideActiveOnMap;
    const AutoRoute::RouteMarkerDisplay routeMarkers(floor, planning, visibility, sceneId, frame.profileId, false);
    // Publish the current input mode for the mouse hook.
    handDrawMode = drawing;
    renderedHandHits.clear();renderedHandRevision=planning.handRevision;renderedHandView=planning;
    if(handDrawMode&&planning.handDraft&&planning.handDraft->handEditor)for(const auto& node:planning.handDraft->handEditor->nodes){
        renderedHandHits["route:hand:node:"+node.id]=node.id;
        if(!AutoRoute::IsFreeStop(node.point)){renderedHandHits["p:"+AutoRoute::Key(node.point)]=node.id;renderedHandHits["g:"+AutoRoute::Key(node.point)]=node.id;}
    }
    // The tools window bounds exclude direct canvas input and drawn icons,
    // but do not reduce the map viewport used by bulk route selection.
    const auto planningPanel = observedPanel;
    planningBinding.generation = planning.generation; planningBinding.revision = planning.revision;
    planningBinding.enabled = planning.enabled;
    planningBinding.selectedKeys.clear();
    for (const auto& item : planning.selected) planningBinding.selectedKeys.insert(AutoRoute::Key(item));
    // Points already recorded into a drawing count as selected, so connecting to a marker gives the
    // same "this one is in" feedback the selection tool gives. This has to come *after* the clear
    // above: that line rebuilds the set from the selection tool's own list and would drop these.
    if (planning.handDraft && planning.handDrawnSceneId == sceneId)
        for (const auto& node : planning.handDraft->handEditor->nodes)
            if (!AutoRoute::IsFreeStop(node.point) && !node.point.itemId.empty()) planningBinding.selectedKeys.insert(AutoRoute::Key(node.point));
    // Saved free points join the same layout, hit regions and controller geometry as catalog points.
    auto mapItems=frame.markers;
    std::string currentFreeKey;
    if(showActiveRouteOnMap&&!drafting&&planningBinding.valid&&planning.active&&planning.active->profileId==frame.profileId&&planning.active->sceneId==sceneId) {
        const auto* scene=Scene::Find(sceneId);
        if(scene) for(const auto& marker:AutoRoute::FreeMarkers(*planning.active,planning.completed,
                planning.currentTargetIndex,planning.orderRevision)) {
            auto item=marker.point;
            const auto position=MapImageToScreen(planningBinding,{scene->originX+item.itemMapROC.x,scene->originY-item.itemMapROC.y});
            // The saved route is projected with the presented map transform already applied.
            item.screenCoordiante=position;
            mapItems.push_back(std::move(item));
            if(marker.current)currentFreeKey=AutoRoute::Key(marker.point);
        }
    }
    std::vector<MarkerLayoutPoint> points;
    std::vector<LayeredMap::MarkerRole> roles(mapItems.size());
    std::unordered_map<std::string, std::size_t> visible;
    for (std::size_t index = 0; index < mapItems.size(); ++index) {
        const auto& item = mapItems[index];
        if (!AutoRoute::IsFreeStop(item) && !DrawItemBase::AllowsGapFill(frame.sceneName, item)) continue;
        if ((planning.enabled || !showCompleted) && completed(item)) continue;
        // Hidden markers must not reach the layout either: a marker that is not drawn must
        // not stay hoverable, selectable or counted in a group.
        const auto role = roles[index] = routeMarkers.RoleFor(item);
        if (role == LayeredMap::MarkerRole::Hidden) continue;
        const auto position = AutoRoute::IsFreeStop(item)?item.screenCoordiante:motion.Apply(item.screenCoordiante);
        if (position.x < -radius || position.y < -radius || position.x > rect.right + radius || position.y > rect.bottom + radius) continue;
        if (planningPanel.Contains(position.x, position.y)) continue;
        const auto key = PointKey(item);
        // Same rule as the minimap: a pile from several floors draws the current floor's icon.
        points.push_back({key, position.x, position.y, index,
            role == LayeredMap::MarkerRole::Current ? 1 : 0, !AutoRoute::IsFreeStop(item)});
        visible[key] = index;
    }
    if (!selected.empty() && !visible.contains(selected)) ClearSelection();
    for (const auto& member : expandedMembers) if (!visible.contains(member)) { ClearSelection(); break; }
    mapRenderStats.markers += points.size();
    const auto layoutStarted = Clock::now();
    auto groups = BuildMarkerLayout(std::move(points), radius * 2, MarkerLayoutSettings::OverlapPercent());
    mapRenderStats.layoutMs += RenderElapsedMs(layoutStarted);
    mapRenderStats.groups += groups.size();
    GamepadCursorGeometry::Frame cursorGeometry;
    auto& cursorFrame = cursorGeometry.evidence;
    cursorFrame.binding.context = GamepadContextSnapshot::Shared().Read(frame.profileId);
    cursorFrame.binding.filterRevision = frame.filterRevision;
    cursorFrame.binding.clientRect = rect; cursorFrame.binding.origin = origin;
    if (presented && presented->source && presented->capture) {
        cursorGeometry.capture = presented->capture;
        const auto& source = *presented->source;
        const auto& capture = *presented->capture;
        cursorFrame.sourceFrameId = source.frameId; cursorFrame.captureFrameId = capture.frameId;
        cursorFrame.sourceAt = source.capturedAt; cursorFrame.captureAt = capture.capturedAt;
        cursorFrame.presentedAt = presented->presentedAt;
        cursorFrame.sourceMaximumAge = source.maximumAge; cursorFrame.captureMaximumAge = capture.maximumAge;
        cursorFrame.binding.motionGeneration = source.mapMotion.generation;
        cursorFrame.binding.pixelsPerUnit = source.mapMotion.pixelsPerUnit * motion.scale;
        DWORD processId = 0;
        cursorFrame.frameValid = presented->Fresh() && presented->mapVisible && source.mapMotion.reliable &&
            source.viewportScene == sceneId && cursorFrame.binding.context.sceneName == frame.sceneName &&
            cursorFrame.binding.context.gameHwnd == static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(gameWindow)) &&
            GetWindowThreadProcessId(gameWindow, &processId) && processId == cursorFrame.binding.context.gameProcessId &&
            DrawItemBase::IsMarkerDisplayContext(gameWindow) && frame.filterRevision == DrawItemBase::MarkerFilterRevision() &&
            source.clientRect.right == rect.right && source.clientRect.bottom == rect.bottom &&
            capture.clientRect.right == rect.right && capture.clientRect.bottom == rect.bottom &&
            capture.image.cols == rect.right && capture.image.rows == rect.bottom &&
            std::isfinite(motion.scale) && motion.scale > 0;
    }
    // A registered foreground panel can cover game-capture pixels. Do not offer
    // markers hidden behind that real window even though capture still sees them.
    if (planningPanel.right > planningPanel.left && planningPanel.bottom > planningPanel.top)
        cursorGeometry.occlusions.push_back({static_cast<LONG>(planningPanel.left),static_cast<LONG>(planningPanel.top),
            static_cast<LONG>(planningPanel.right),static_cast<LONG>(planningPanel.bottom)});
    VisitGuideRects([&](const RECT& bounds) {
        cursorGeometry.occlusions.push_back({bounds.left-origin.x,bounds.top-origin.y,bounds.right-origin.x,bounds.bottom-origin.y});
    });
    regions.clear();
    DrawGesturePreview(rect);
    std::unordered_map<std::string, std::vector<std::string>> groupMembers;
    std::unordered_map<std::string, ImVec2> displayed;
    std::string hovered;
    ImVec2 expandedAnchor{};
    bool foundExpanded = false;
    std::set<std::string> expandedSet(expandedMembers.begin(), expandedMembers.end());
    const auto iconsStarted = Clock::now();
    for (const auto& group : groups) {
        const auto groupKey = "g:" + group.anchor.key;
        bool containsExpanded = false;
        for (const auto& member : group.members) if (expandedSet.contains(member.key)) containsExpanded = true;
        if (containsExpanded && !foundExpanded) { expandedAnchor = ImVec2(static_cast<float>(group.anchor.x), static_cast<float>(group.anchor.y)); foundExpanded = true; }
        const ImVec2 anchor(static_cast<float>(group.anchor.x), static_cast<float>(group.anchor.y));
        const auto& item = mapItems[group.anchor.sourceIndex];
        const auto key = group.members.size() > 1 ? groupKey : "p:" + group.anchor.key;
        const bool hover = std::hypot(group.anchor.x - mouseX, group.anchor.y - mouseY) <= radius + 4;
        if (hover && group.members.size() > 1) hovered = groupKey;
        const auto selectedCount = std::count_if(group.members.begin(), group.members.end(), [&](const auto& member) {
            return planningBinding.selectedKeys.contains(member.key);
        });
        DrawIcon(item, roles[group.anchor.sourceIndex], anchor, radius, hover || (planning.enabled ? selectedCount > 0 : selected == group.anchor.key),
            completed(item), group.members.size(),true,AutoRoute::Key(item)==currentFreeKey);
        GamepadCursorGeometry::Footprint groupFootprint;
        groupFootprint.position = {anchor.x,anchor.y}; groupFootprint.radius = radius;
        for (const auto& member : group.members) {
            const auto& grouped = mapItems[member.sourceIndex];
            groupFootprint.members.push_back(grouped);
        }
        cursorGeometry.footprints.push_back(std::move(groupFootprint));
        if ((planning.enabled || drafting) && selectedCount > 0) {
            const auto label = group.members.size() > 1 ? std::to_string(selectedCount) + "/" + std::to_string(group.members.size()) : std::string(DisplayLanguage::Choose("已选", "Selected"));
            const auto size = ScaledSize(OverlayUiScale::Part::Hint, label.c_str());
            auto* draw = ImGui::GetBackgroundDrawList();
            draw->AddRectFilled(ImVec2(anchor.x - size.x / 2 - 3, anchor.y + radius + 1),
                ImVec2(anchor.x + size.x / 2 + 3, anchor.y + radius + size.y + 4), IM_COL32(20, 80, 59, 235), 3);
            ScaledText(draw, OverlayUiScale::Part::Hint, ImVec2(anchor.x - size.x / 2, anchor.y + radius + 2), IM_COL32(169, 255, 217, 255), label.c_str());
        }
        AddRegion(anchor.x, anchor.y, radius + 3, radius + 3, origin, key);
        displayed[group.anchor.key] = anchor;
        if (group.members.size() > 1) for (const auto& member : group.members) groupMembers[groupKey].push_back(member.key);
    }
    const auto now = Clock::now();
    mapRenderStats.iconsMs += RenderElapsedMs(iconsStarted);
    if (hovered != hoverGroup) { hoverGroup = hovered; hoverAt = now; }
    // While drawing by hand, points that overlap each other would otherwise be a lottery: the hit
    // region on top wins and the rest can never be chosen. Standing near several of them opens the
    // same member panel the selection tool uses, so every one of them is reachable — which is what
    // "the overlapping points can be picked too" means.
    std::vector<std::string> handNearby;
    if (drawing && planningBinding.valid) {
        for (const auto& [key, index] : visible) {
            const auto position = AutoRoute::IsFreeStop(mapItems[index])?mapItems[index].screenCoordiante:motion.Apply(mapItems[index].screenCoordiante);
            if (std::hypot(position.x - mouseX, position.y - mouseY) <= radius + 8) handNearby.push_back(key);
        }
    }
    if (handNearby.size() > 1) {
        // Anchored at the cursor rather than at a member: the point of this panel is that the player
        // has not been able to aim at one member yet.
        expanded = "hand:" + handNearby.front();
        expandedMembers = handNearby;
        listPage = 0;
        expandedAnchor = ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY));
        foundExpanded = true;
    }
    else if (!gesture.active && expanded.empty() && !hovered.empty() && now - hoverAt >= std::chrono::milliseconds(350)) {
        expanded = hovered; expandedMembers = groupMembers[hovered]; listPage = 0;
        // Geometry is built on the next frame, so no invisible member can be hit.
    }
    // A pile owns its own anchor (the point the icons are drawn on). The hand picker keeps the cursor.
    if (expanded.substr(0, 5) != "hand:" && !expandedMembers.empty() && visible.contains(expandedMembers.front())) {
        const auto anchor = AutoRoute::IsFreeStop(mapItems[visible.at(expandedMembers.front())])?mapItems[visible.at(expandedMembers.front())].screenCoordiante:motion.Apply(mapItems[visible.at(expandedMembers.front())].screenCoordiante);
        expandedAnchor = ImVec2(static_cast<float>(anchor.x), static_cast<float>(anchor.y));
        foundExpanded = true;
    }
    if (!expanded.empty() && foundExpanded) {
        auto* draw = ImGui::GetBackgroundDrawList();
        const float orbit = std::max(radius * 3.5f, static_cast<float>(expandedMembers.size()) * (radius + 4) / 3.14159265f);
        const bool list = expandedMembers.size() > 8 || 2*(orbit+radius+40*markerScale) > std::min(rect.right,rect.bottom);
        const auto popover = MarkerPopover::Measure(static_cast<float>(rect.right),static_cast<float>(rect.bottom),markerScale,radius,expandedMembers.size(),planning.enabled);
        const float uiScale = list ? popover.scale : markerScale;
        const float row = popover.row, panelWidth = popover.width;
        const std::size_t perPage = popover.perPage;
        expandedPageSize = perPage;
        listPage = std::min(listPage,(expandedMembers.size()-1)/perPage);
        const std::size_t begin = list ? listPage * perPage : 0;
        const std::size_t end = list ? std::min(expandedMembers.size(), begin + perPage) : expandedMembers.size();
        const ImVec2 orbitCenter(std::clamp(expandedAnchor.x, orbit + radius + 4, std::max(orbit + radius + 4, rect.right - orbit - radius - 4)),
            std::clamp(expandedAnchor.y, orbit + radius + 4, std::max(orbit + radius + 4, rect.bottom - orbit - radius - 4)));
        const float left = std::clamp(expandedAnchor.x + radius + 12, 8.0f, std::max(8.0f, rect.right - panelWidth - 8));
        const float top = std::clamp(expandedAnchor.y - 24, 8.0f, std::max(8.0f, rect.bottom - popover.height - 8));
        if (list) {
            const float height = static_cast<float>(end - begin) * row + 66*uiScale + (planning.enabled ? 34.0f*uiScale : 0.0f);
            GamepadCursorGeometry::Footprint cover;
            cover.cover = cover.rectangle = true;
            cover.left=left; cover.top=top; cover.right=left+panelWidth; cover.bottom=top+height;
            cursorGeometry.footprints.push_back(std::move(cover));
            // 大地图叠点展开浮层：黑曜石 4px 微倒角卡片 + 1px 细银边
            draw->AddRectFilled(ImVec2(left, top + 3 * uiScale), ImVec2(left + panelWidth, top + height + 3 * uiScale), IM_COL32(0, 0, 0, 88), 4.0f * uiScale);
            draw->AddRectFilled(ImVec2(left, top), ImVec2(left + panelWidth, top + height), IM_COL32(0x13, 0x15, 0x19, 246), 4.0f * uiScale);
            draw->AddRect(ImVec2(left, top), ImVec2(left + panelWidth, top + height), IM_COL32(0x3D, 0x41, 0x4A, 235), 4.0f * uiScale, 0, 1.0f);
            AddRegion(left + panelWidth/2, top + height / 2, panelWidth/2, height / 2, origin, "panel");
        }
        for (std::size_t index = begin; index < end; ++index) {
            const auto& id = expandedMembers[index];
            const auto found = visible.find(id);
            if (found == visible.end()) continue;
            const auto& item = mapItems[found->second];
            const auto truePosition = AutoRoute::IsFreeStop(item)?item.screenCoordiante:motion.Apply(item.screenCoordiante);
            const float angle = -1.5707963f + static_cast<float>(index) * 6.2831853f / static_cast<float>(expandedMembers.size());
            ImVec2 position = list ? ImVec2(left + radius + 8, top + row/2 + static_cast<float>(index - begin) * row) :
                ImVec2(orbitCenter.x + std::cos(angle) * orbit, orbitCenter.y + std::sin(angle) * orbit);
            draw->AddLine(ImVec2(static_cast<float>(truePosition.x), static_cast<float>(truePosition.y)), position, IM_COL32(0xDE, 0xC4, 0x86, 150), 1);
            const bool memberHover = list ? mouseX >= left && mouseX <= left + panelWidth && std::abs(mouseY - position.y) <= row/2 :
                std::hypot(mouseX - position.x, mouseY - position.y) <= radius + 3;
            if (list && memberHover) {
                draw->AddRectFilled(ImVec2(left + 4 * uiScale, position.y - row / 2 + 2 * uiScale),
                    ImVec2(left + panelWidth - 4 * uiScale, position.y + row / 2 - 2 * uiScale),
                    IM_COL32(0x20, 0x23, 0x2B, 255), 3.0f * uiScale);
            }
            DrawIcon(item, roles[found->second], position, radius, memberHover || (planning.enabled ? planningBinding.selectedKeys.contains(id) : selected == id),
                completed(item),1,true,AutoRoute::Key(item)==currentFreeKey);
            GamepadCursorGeometry::Footprint memberFootprint;
            memberFootprint.position={position.x,position.y}; memberFootprint.radius=radius;
            memberFootprint.rectangle=list; memberFootprint.left=left+3; memberFootprint.right=left+panelWidth-3*uiScale;
            memberFootprint.top=position.y-row/2; memberFootprint.bottom=position.y+row/2;
            memberFootprint.members.push_back(item);
            cursorGeometry.footprints.push_back(std::move(memberFootprint));
            displayed[id] = position;
            if (list) {
                const std::string label = DisplayName(item.nameId) + (item.layer.level.empty() ? "" : "  [" + item.layer.level + "]");
                draw->PushClipRect(ImVec2(left + radius * 2 + 16, position.y - row/2), ImVec2(left + panelWidth-5*uiScale, position.y + row/2), true);
                draw->AddText(OverlayTextFont::For(label.c_str()),15*uiScale, ImVec2(position.x + radius + 8, position.y - 7*uiScale), IM_COL32(0xF1, 0xF0, 0xEB, 255), label.c_str());
                draw->PopClipRect();
                AddRegion(left + panelWidth/2, position.y, panelWidth/2-3*uiScale, row/2, origin, "p:" + id);
            } else {
                AddRegion(position.x, position.y, radius + 3, radius + 3, origin, "p:" + id);
                const auto label = std::to_string(index + 1) + (item.layer.level.empty() ? "" : " · " + item.layer.level);
                const auto textSize = OverlayTextFont::For(label.c_str())->CalcTextSizeA(15*uiScale,FLT_MAX,0, label.c_str());
                const ImVec2 textPosition(position.x - textSize.x / 2, position.y + radius + 2);
                draw->AddRectFilled(ImVec2(textPosition.x - 3, textPosition.y - 1),
                    ImVec2(textPosition.x + textSize.x + 3, textPosition.y + textSize.y + 1), IM_COL32(0x13, 0x15, 0x19, 235), 3);
                draw->AddText(RuntimeStatusBar::UiFont(),15*uiScale, textPosition, IM_COL32(0xF1, 0xF0, 0xEB, 255), label.c_str());
            }
        }
        if (list) {
            const float sepY = top + static_cast<float>(end - begin) * row + 2 * uiScale;
            draw->AddLine(ImVec2(left + 8 * uiScale, sepY), ImVec2(left + panelWidth - 8 * uiScale, sepY), IM_COL32(0x24, 0x28, 0x30, 255), 1.0f);
            const float y = top + static_cast<float>(end - begin) * row + 44*uiScale;
            const std::string caption = "<  " + std::to_string(listPage + 1) + " / " + std::to_string((expandedMembers.size() + perPage-1) / perPage) + "  >";
            draw->AddText(RuntimeStatusBar::UiFont(),15*uiScale, ImVec2(left + panelWidth/2 - 40*uiScale, y - 7*uiScale), IM_COL32(0xA4, 0xA8, 0xB2, 255), caption.c_str());
            AddRegion(left + panelWidth*.27f, y, panelWidth*.2f, 15*uiScale, origin, "page:previous");
            AddRegion(left + panelWidth*.73f, y, panelWidth*.2f, 15*uiScale, origin, "page:next");
        }
        if (planning.enabled) {
            const float y = list ? top + static_cast<float>(end - begin) * row + 82*uiScale : std::min(static_cast<float>(rect.bottom) - 26, orbitCenter.y + orbit + radius + 26);
            const float x = list ? left + panelWidth/2 : orbitCenter.x;
            const auto label = DisplayLanguage::Choose("加入全部 ", "Add all ") + std::to_string(expandedMembers.size()) + DisplayLanguage::Choose(" 个", " markers");
            const auto size = OverlayTextFont::For(label.c_str())->CalcTextSizeA(15*uiScale,FLT_MAX,0, label.c_str());
            // 叠点展开主操作：香槟金唯一主推进按钮
            draw->AddRectFilled(ImVec2(x - size.x / 2 - 14*uiScale, y - 14*uiScale), ImVec2(x + size.x / 2 + 14*uiScale, y + 14*uiScale), IM_COL32(0xDE, 0xC4, 0x86, 255), 4.0f * uiScale);
            draw->AddText(RuntimeStatusBar::UiFont(),15*uiScale, ImVec2(x - size.x / 2, y - size.y / 2), IM_COL32(0x13, 0x15, 0x19, 255), label.c_str());
            AddRegion(x, y, size.x / 2 + 14*uiScale, 14*uiScale, origin, "route:addGroup");
        }
        const char* help = planning.enabled ? DisplayLanguage::Choose("Esc 收起 · 点击成员切换选中", "Esc Close · Click to toggle") : DisplayLanguage::Choose("Esc 收起 · 左键攻略 · 右键完成", "Esc Close · Left Guide · Right Complete");
        const float helpWidth = RuntimeStatusBar::UiFont()->CalcTextSizeA(15*uiScale,FLT_MAX,0,help).x;
        const float helpSize = list ? 15*uiScale*std::min(1.0f,(panelWidth-16)/std::max(1.0f,helpWidth)) : 15*uiScale;
        const ImVec2 helpPosition = list ? ImVec2(left+8,top+static_cast<float>(end-begin)*row+6*uiScale) :
            ImVec2(std::clamp(expandedAnchor.x + radius + 5,4.0f,std::max(4.0f,rect.right-helpWidth-4)),std::max(4.0f,expandedAnchor.y-radius-16));
        draw->AddText(RuntimeStatusBar::UiFont(),helpSize,helpPosition,IM_COL32(0xA4, 0xA8, 0xB2, 255),help);
    }
    if (planningBinding.valid) {
        const bool previewing = !drafting && planning.enabled && planning.preview.has_value();
        const auto* plan = drafting ? &*planning.handDraft : previewing ? &*planning.preview : showActiveRouteOnMap&&planning.active ? &*planning.active : nullptr;
        const auto* scene = Scene::Find(sceneId);
        // The "起" glyph used to require selection mode; a drawing has a start too, and so does a
        // hand-drawn route being followed, so it follows whether there is a plan to show at all.
        if (plan && plan->sceneId == sceneId && plan->start.valid && scene) {
            const auto position = MapImageToScreen(planningBinding, {scene->originX + plan->start.roc.x, scene->originY - plan->start.roc.y});
            if (position.x >= 0 && position.y >= 0 && position.x <= rect.right && position.y <= rect.bottom) {
                auto* draw = ImGui::GetBackgroundDrawList();
                const ImVec2 center(static_cast<float>(position.x), static_cast<float>(position.y));
                draw->AddCircleFilled(center, 12*OverlayUiScale::Frame(OverlayUiScale::Part::HandNode), IM_COL32(19, 92, 78, 250));
                draw->AddCircle(center, 14*OverlayUiScale::Frame(OverlayUiScale::Part::HandNode), IM_COL32(110, 250, 190, 255), 0, 2);
                const auto text = ScaledSize(OverlayUiScale::Part::HandNode, DisplayLanguage::Choose("起", "S"));
                ScaledText(draw, OverlayUiScale::Part::HandNode, ImVec2(center.x - text.x / 2, center.y - text.y / 2), IM_COL32_WHITE, DisplayLanguage::Choose("起", "S"));
            }
        }
        // The far end of the path. On a planned route the last stop is reached and disappears, so
        // this is only drawn where the end is still meaningful: a drawing that has not been saved yet.
        if (drafting && plan->stops.size() >= 2 && scene) {
            const auto& last = plan->stops.back();
            const auto position = MapImageToScreen(planningBinding, {scene->originX + last.itemMapROC.x, scene->originY - last.itemMapROC.y});
            if (position.x >= 0 && position.y >= 0 && position.x <= rect.right && position.y <= rect.bottom) {
                auto* draw = ImGui::GetBackgroundDrawList();
                const ImVec2 center(static_cast<float>(position.x), static_cast<float>(position.y));
                draw->AddCircleFilled(center, 12*OverlayUiScale::Frame(OverlayUiScale::Part::HandNode), IM_COL32(120, 62, 22, 250));
                draw->AddCircle(center, 14*OverlayUiScale::Frame(OverlayUiScale::Part::HandNode), IM_COL32(255, 193, 73, 255), 0, 2);
                const auto text = ScaledSize(OverlayUiScale::Part::HandNode, DisplayLanguage::Choose("终", "E"));
                ScaledText(draw, OverlayUiScale::Part::HandNode, ImVec2(center.x - text.x / 2, center.y - text.y / 2), IM_COL32_WHITE, DisplayLanguage::Choose("终", "E"));
            }
        }
        if (!drafting && plan && plan->sceneId == sceneId && scene) {
            auto* draw = ImGui::GetBackgroundDrawList();
            std::unordered_map<std::string, std::size_t> badgesAtPosition;
            for (std::size_t index = 0; index < plan->stops.size(); ++index) {
                const auto& stop = plan->stops[index];
                if (AutoRoute::IsFreeStop(stop)&&!drafting&&!previewing) continue;
                if (!drafting && (plan->skipped.contains(AutoRoute::Key(stop)) || planning.completed.contains(AutoRoute::Key(stop)))) continue;
                const auto position = MapImageToScreen(planningBinding, {scene->originX + stop.itemMapROC.x, scene->originY - stop.itemMapROC.y});
                if (position.x < 0 || position.y < 0 || position.x > rect.right || position.y > rect.bottom) continue;
                const auto bucket = std::to_string(static_cast<int>(position.x / 22)) + ":" + std::to_string(static_cast<int>(position.y / 22));
                const auto offset = badgesAtPosition[bucket]++;
                // Co-located targets keep every stop ID; a single badge avoids
                // laying one unreadable number over another.
                if (offset) continue;
                const auto label = AutoRoute::IsFreeStop(stop)?AutoRoute::FreePointLabel(stop.freeIcon,static_cast<int>(index+1)):std::to_string(index + 1);
                const auto size = ScaledSize(OverlayUiScale::Part::HandNode, label.c_str());
                // A stop with an icon has the badge beside it. A free point has no icon at all, so
                // its number is the marker: the circle sits on the point rather than beside it.
                const bool freeStop = AutoRoute::IsFreeStop(stop) || (drafting && stop.nameId.empty());
                const float x = static_cast<float>(freeStop ? position.x : position.x + radius + 12);
                const float y = static_cast<float>(position.y);
                const bool current = !previewing && !drafting && static_cast<int>(index) == planning.currentTargetIndex;
                DrawFreePointBadge(draw,ImVec2(x,y),label,current);

            }
        }
    }
    if(drafting&&planningBinding.valid&&planning.handDraft->handEditor) {
        const auto* scene=Scene::Find(sceneId);const auto& editor=*planning.handDraft->handEditor;
        const auto order=AutoRoute::HandRouteOrder(editor);auto* draw=ImGui::GetBackgroundDrawList();
        const auto project=[&](const ItemDatas& point){return MapImageToScreen(planningBinding,{scene->originX+point.itemMapROC.x,scene->originY-point.itemMapROC.y});};
        const auto arrow=[&](Coordinate a,Coordinate b,ImU32 color){
            const auto clipped=AutoRoute::ClipRectangle(a,b,0,0,rect.right,rect.bottom);if(!clipped)return;
            a=clipped->first;b=clipped->second;draw->AddLine({static_cast<float>(a.x),static_cast<float>(a.y)},{static_cast<float>(b.x),static_cast<float>(b.y)},color,3);
            const double length=std::hypot(b.x-a.x,b.y-a.y);if(length<12)return;
            const double dx=(b.x-a.x)/length,dy=(b.y-a.y)/length,x=(a.x+b.x)/2,y=(a.y+b.y)/2;
            draw->AddLine({static_cast<float>(x),static_cast<float>(y)},{static_cast<float>(x-8*dx-5*dy),static_cast<float>(y-8*dy+5*dx)},color,3);
            draw->AddLine({static_cast<float>(x),static_cast<float>(y)},{static_cast<float>(x-8*dx+5*dy),static_cast<float>(y-8*dy-5*dx)},color,3);
        };
        for(const auto& edge:editor.edges)arrow(project(AutoRoute::FindHandNode(editor,edge.from)->point),project(AutoRoute::FindHandNode(editor,edge.to)->point),IM_COL32(102,201,222,235));
        std::unordered_map<std::string,int> colocated;
        for(const auto& node:editor.nodes) {
            auto position=project(node.point);
            if(position.x<0||position.y<0||position.x>rect.right||position.y>rect.bottom||planningPanel.Contains(position.x,position.y))continue;
            // Co-located editor nodes get distinct, visible badges rather than unreachable IDs.
            const auto bucket=std::to_string(static_cast<int>(position.x/12))+":"+std::to_string(static_cast<int>(position.y/12));
            const int offset=colocated[bucket]++;position.x+=offset*(2*FreePointBadgeRadius("999")+6);
            const auto found=std::find(order.begin(),order.end(),node.id);const int number=found==order.end()?0:static_cast<int>(found-order.begin()+1);
            const auto label=AutoRoute::IsFreeStop(node.point)&&node.point.freeIcon!=FreePointIcon::Number?AutoRoute::FreePointLabel(node.point.freeIcon,number):number?std::to_string(number):std::string("·");
            const bool free=AutoRoute::IsFreeStop(node.point);
            const double x=free?position.x:position.x+radius+12;
            DrawFreePointBadge(draw,{static_cast<float>(x),static_cast<float>(position.y)},label,false);
            const float badgeRadius=FreePointBadgeRadius(label);
            AddRegion(x,position.y,badgeRadius+3,badgeRadius+3,origin,"route:hand:node:"+node.id);
            if(!free)AddRegion(position.x,position.y,radius+3,radius+3,origin,"route:hand:node:"+node.id);
        }
        if(handMouse.active&&!handMouse.cancelled&&!handMouse.fromNode.empty()&&handMouse.pointer.Moved())
            if(const auto* from=AutoRoute::FindHandNode(editor,handMouse.fromNode))arrow(project(from->point),handMouse.current,IM_COL32(255,193,73,255));
        if(!handDelete.Armed()&&!editor.edges.empty()&&order.empty())planningNotice=DisplayLanguage::Choose("存在多段路线，请连接成一条后保存", "Connect all segments into one route before saving.");
    }
    if(!planning.handDrawnTypeChoosing||planning.generation!=handFarmPromptGeneration)handFarmPrompt=false;
    if(planningBinding.valid && (planning.handDrawnTypeChoosing || handDrawMode)) {
        auto* draw=ImGui::GetForegroundDrawList();
        const float scale=std::min({OverlayUiScale::Frame(OverlayUiScale::Part::HandPalette), rect.right/220.0f, rect.bottom/300.0f});
        const float r=18*scale,gap=8*scale,x=24*scale+r;
        const float top=std::clamp(static_cast<float>(rect.bottom)*0.4f,50*scale,std::max(50*scale,static_cast<float>(rect.bottom)-210*scale));
        // 左侧手绘自由点图标栏：黑曜石常态 + 香槟金选中态
        const auto circle=[&](float px,float py,const std::string& label,const std::string& key,bool active){
            draw->AddCircleFilled({px,py+2*scale},r,IM_COL32(0,0,0,85));
            draw->AddCircleFilled({px,py},r,active?IM_COL32(0xDE,0xC4,0x86,255):IM_COL32(0x13,0x15,0x19,245));
            draw->AddCircle({px,py},r,active?IM_COL32(0xEF,0xE0,0xB8,255):IM_COL32(0x3D,0x41,0x4A,240),0,active?1.8f:1.2f);
            const auto size=RuntimeStatusBar::UiFont()->CalcTextSizeA(15*scale,FLT_MAX,0, label.c_str());
            draw->AddText(RuntimeStatusBar::UiFont(),15*scale, {px-size.x/2,py-size.y/2},
                active?IM_COL32(0x13,0x15,0x19,255):IM_COL32(0xF1,0xF0,0xEB,255),label.c_str());
            AddRegion(px,py,r,r,origin,key);
        };
        if(planning.handDrawnTypeChoosing&&handFarmPrompt) {
            const float scale=std::min({OverlayUiScale::Frame(OverlayUiScale::Part::HandPalette), rect.right/720.0f, rect.bottom/300.0f});
            const float width=std::min(560*scale,static_cast<float>(rect.right)-40*scale);
            const float height=216*scale,left=(rect.right-width)/2,top=(rect.bottom-height)/2;
            AddRegion(rect.right/2.0,rect.bottom/2.0,rect.right/2.0,rect.bottom/2.0,origin,"route:hand:panel");
            draw->AddRectFilled({0,0},{static_cast<float>(rect.right),static_cast<float>(rect.bottom)},IM_COL32(0,0,0,136));
            draw->AddRectFilled({left,top},{left+width,top+height},IM_COL32(0x13,0x15,0x19,252),5*scale);
            draw->AddRect({left,top},{left+width,top+height},IM_COL32(0x3D,0x41,0x4A,245),5*scale,0,1.0f);
            draw->AddLine({left,top+46*scale},{left+width,top+46*scale},IM_COL32(0x24,0x28,0x30,255),1.0f);
            const ImVec2 dm(left+20*scale, top+23*scale);
            draw->AddQuadFilled({dm.x,dm.y-4*scale},{dm.x+4*scale,dm.y},{dm.x,dm.y+4*scale},{dm.x-4*scale,dm.y},IM_COL32(0xDE,0xC4,0x86,255));
            draw->AddText(RuntimeStatusBar::UiFont(),16*scale, {left+32*scale,top+14*scale},IM_COL32(0xF1,0xF0,0xEB,255),DisplayLanguage::Choose("为此路线开启刷怪采集模式？", "Enable farming for this route?"));
            draw->AddText(RuntimeStatusBar::UiFont(),14*scale,{left+20*scale,top+60*scale},IM_COL32(0xA4,0xA8,0xB2,255),
                DisplayLanguage::Choose("导航时，接近当前目标并停留片刻会自动标记完成，然后指引下一个目标；无需逐个手动标记。此模式不会代替游戏内的战斗或拾取操作。", "Stay near a target briefly to mark it complete and move to the next one. Fight and collect items in the game yourself."),nullptr,width-40*scale);
            const char* labels[]={DisplayLanguage::Choose("开启并绘制", "Draw with farming"),DisplayLanguage::Choose("不开启并绘制", "Draw without"),DisplayLanguage::Choose("取消", "Cancel")};
            const char* keys[]={"route:hand:farm:on","route:hand:farm:off","route:hand:farm:cancel"};
            const float buttonWidth=(width-60*scale)/3,buttonTop=top+height-56*scale;
            for(int i=0;i<3;++i) {
                const float bx=left+20*scale+i*(buttonWidth+10*scale),bh=36*scale;
                draw->AddRectFilled({bx,buttonTop},{bx+buttonWidth,buttonTop+bh},i==0?IM_COL32(0xDE,0xC4,0x86,255):IM_COL32(0x18,0x1B,0x21,255),4*scale);
                draw->AddRect({bx,buttonTop},{bx+buttonWidth,buttonTop+bh},i==0?IM_COL32(0xEF,0xE0,0xB8,255):IM_COL32(0x34,0x39,0x44,255),4*scale,0,1.0f);
                const auto text=RuntimeStatusBar::UiFont()->CalcTextSizeA(14*scale,FLT_MAX,0, labels[i]);
                draw->AddText(RuntimeStatusBar::UiFont(),14*scale, {bx+(buttonWidth-text.x)/2,buttonTop+(bh-text.y)/2},
                    i==0?IM_COL32(0x13,0x15,0x19,255):IM_COL32(0xF1,0xF0,0xEB,255),labels[i]);
                AddRegion(bx+buttonWidth/2,buttonTop+bh/2,buttonWidth/2,bh/2,origin,keys[i]);
            }
        } else if(planning.handDrawnTypeChoosing) {
            for(int i=0;i<2;++i) {
                const auto label=i==0?DisplayLanguage::Choose("收集物路线", "Collectibles"):DisplayLanguage::Choose("非收集物路线", "Daily route");
                const float y=top+i*(2*r+gap),width=std::max(150.0f*scale,RuntimeStatusBar::UiFont()->CalcTextSizeA(15*scale,FLT_MAX,0, label).x+24*scale);
                draw->AddRectFilled({x-r,y-r},{x-r+width,y+r},IM_COL32(0x13,0x15,0x19,246),4*scale);
                draw->AddRect({x-r,y-r},{x-r+width,y+r},IM_COL32(0x3D,0x41,0x4A,235),4*scale,0,1.0f);
                draw->AddText(RuntimeStatusBar::UiFont(),15*scale, {x-r+12*scale,y-RuntimeStatusBar::UiFont()->CalcTextSizeA(15*scale,FLT_MAX,0, label).y/2},IM_COL32(0xF1,0xF0,0xEB,255),label);
                AddRegion(x-r+width/2,y,width/2,r,origin,i==0?"route:hand:type:collectible":"route:hand:type:daily");
            }
        } else {
            const auto palette=planning.handCategory==FreePointCategory::Collectible?1:4;
            const FreePointIcon icons[]={FreePointIcon::Number,FreePointIcon::Monster,FreePointIcon::Plant,FreePointIcon::Ore};
            for(int i=0;i<palette;++i) {
                const auto icon=icons[i];const auto label=icon==FreePointIcon::Number?std::string(DisplayLanguage::Choose("数", "#")):AutoRoute::FreePointLabel(icon,0);
                circle(x,top+i*(2*r+gap),label,"route:hand:icon:"+std::string(AutoRoute::IconId(icon)),planning.handIcon==icon);
            }
            if(palette>1){
                const float parentY=top+2*r+gap,childX=x+2*r+gap;
                const bool onParent=mouseX>=x-r&&mouseX<=x+r&&mouseY>=parentY-r&&mouseY<=parentY+r;
                const bool onChildren=mouseX>=x+r&&mouseX<=childX+r&&mouseY>=parentY-r&&mouseY<=parentY+3*r+gap;
                monsterIconsExpanded=onParent||(monsterIconsExpanded&&onChildren);
                if(monsterIconsExpanded){
                    // The transparent bridge belongs to the palette, so crossing the gap cannot draw a point.
                    AddRegion((x+childX)/2,parentY+(2*r+gap)/2,(childX-x+2*r)/2,(4*r+gap)/2,origin,"route:hand:panel");
                    circle(x,parentY,DisplayLanguage::Choose("怪", "E"),"route:hand:icon:monster",planning.handIcon==FreePointIcon::Monster);
                    circle(childX,parentY,"1C","route:hand:icon:monster1C",planning.handIcon==FreePointIcon::Monster1C);
                    circle(childX,parentY+2*r+gap,"3C","route:hand:icon:monster3C",planning.handIcon==FreePointIcon::Monster3C);
                }
            }else monsterIconsExpanded=false;
        }
    }else monsterIconsExpanded=false;
    // While a route is being drawn by hand, show what the next click would record. This runs after
    // the hit regions are rebuilt because it asks the *same* question the click asks — "which region
    // is under the cursor" — so the preview and the result can never disagree.
    if (handDrawMode && (!Hit(mouseX+origin.x,mouseY+origin.y).starts_with("route:hand:")||Hit(mouseX+origin.x,mouseY+origin.y).starts_with("route:hand:node:")) && mouseX >= 0 && mouseY >= 0 && mouseX <= rect.right && mouseY <= rect.bottom) {
        const auto hoveredId=RouteHandDrawnPointKey(Hit(mouseX+origin.x,mouseY+origin.y));
        const auto roc=RelativeCoordinates::ImgMapCoordToROC(ScreenToMapImage(planningBinding,{mouseX,mouseY}),planning.sceneId);
        const auto hoverItem=RoutePlanningService::HandPointCandidate(planning.sceneId,roc,hoveredId);
        const bool onPoint=hoverItem.has_value();
        const bool incompatible=onPoint&&!RoutePlanningService::HandPointAllowed(*hoverItem,planning.handCategory);
        auto* draw = ImGui::GetForegroundDrawList();
        const ImU32 colour = onPoint ? IM_COL32(110, 250, 190, 255) : IM_COL32(233, 165, 57, 255);
        draw->AddCircle(ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY)), radius + 4, colour, 0, 2.0f);
        draw->AddLine(ImVec2(static_cast<float>(mouseX - radius - 8), static_cast<float>(mouseY)),
            ImVec2(static_cast<float>(mouseX + radius + 8), static_cast<float>(mouseY)), colour, 1.0f);
        draw->AddLine(ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY - radius - 8)),
            ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY + radius + 8)), colour, 1.0f);
        const auto key = RuntimeHotkeys::Label(RuntimeHotkeys::Snapshot().manualRouteKey);
        const auto editNode=HandNodeAtHit(Hit(mouseX+origin.x,mouseY+origin.y),planning);
        const auto label = !editNode.empty()?std::string(DisplayLanguage::Choose("按住拖拽修改连接 · 双击 Backspace 移除点位", "Drag to reconnect · Double-tap Backspace to remove")) : incompatible ? std::string(DisplayLanguage::Choose("该点位与路线类型不匹配，无法连接", "Marker type does not match the route")) : onPoint ? DisplayLanguage::Choose("点击加入这个点位，再拖拽连接（或按 ", "Click to add, then drag to connect (or press ") + key + DisplayLanguage::Choose("）", ")") : DisplayLanguage::Choose("点击记下这里 · ", "Click to place · ") + std::string(AutoRoute::CategoryLabel(planning.handCategory)) + " · " + (planning.handIcon==FreePointIcon::Number?std::string(DisplayLanguage::Choose("数", "#")):AutoRoute::FreePointLabel(planning.handIcon,0)) + DisplayLanguage::Choose("（或按 ", " (or press ") + key + DisplayLanguage::Choose("）", ")");
        const auto size = ScaledSize(OverlayUiScale::Part::Hint, label.c_str());
        const ImVec2 text(static_cast<float>(mouseX) - size.x / 2.0f, static_cast<float>(mouseY) + radius + 10.0f);
        draw->AddRectFilled(ImVec2(text.x - 6, text.y - 3), ImVec2(text.x + size.x + 6, text.y + size.y + 3),
            IM_COL32(0x13, 0x15, 0x19, 240), 4);
        draw->AddRect(ImVec2(text.x - 6, text.y - 3), ImVec2(text.x + size.x + 6, text.y + size.y + 3),
            IM_COL32(0x3D, 0x41, 0x4A, 220), 4);
        ScaledText(draw, OverlayUiScale::Part::Hint, text, IM_COL32(0xF1, 0xF0, 0xEB, 255), label.c_str());
    }
    GamepadCursorGeometry::Shared().Publish(std::move(cursorGeometry));
    mapInteractive = DrawItemBase::IsMarkerGameFocused(gameWindow) || ToolsFocused() || GuideBrowsing();
    regionsAt = now;
    if (!mapInteractive) {
        std::erase_if(clicks, [](const Click& click) { return !click.retainOnFocusLoss; });
        regions.clear();
    }
    const auto hoveredHandNode=HandNodeAtHit(Hit(mouseX+origin.x,mouseY+origin.y),planning);
    handDelete.Observe(hoveredHandNode,planning.handRevision,Clock::now(),drawing&&DrawItemBase::IsMarkerGameFocused(gameWindow)&&planningBinding.valid&&planningBinding.presented.Fresh());
    if(handMouse.active&&(!drawing||handMouse.revision!=planning.handRevision||!DrawItemBase::IsMarkerGameFocused(gameWindow)||!SameHandView(handMouse.binding,planningBinding)))handMouse.cancelled=true;
    while(!handCommands.empty()) {
        auto command=std::move(handCommands.front());handCommands.pop_front();
        if(!DrawItemBase::IsMarkerGameFocused(gameWindow)||!planningBinding.valid||!planningBinding.presented.Fresh())continue;
        PlanningResult(RoutePlanningService::Command(command));
    }
    ProcessMapTools(rect, origin);
    while (!clicks.empty()) {
        const auto click = clicks.front(); clicks.pop_front();
        if (click.gamepad && (!RouteGamepadSelectionHasFocus(click.fromToolsGamepad,
                RouteGamepadFocused(), ToolsCanvasFocused()) ||
            !planningBinding.valid || !planningBinding.presented.Fresh())) {
            if (click.fromToolsGamepad) continue;
            CancelRouteGamepad(DisplayLanguage::Choose("焦点或地图画面已变化，操作未执行", "Map or focus changed. Action canceled.")); break;
        }
        if (click.profile != DrawItemBase::MarkerProfile()) continue;
        if (click.target == "route:hand:point") {
            // The click was swallowed by the hook while a drawing was running; turn it into a point
            // at the same position the cursor marker promised.
            const auto view = RoutePlanningService::View();
            if (!AutoRoute::HandDrawingInputAllowed(view.handDrawnActive, view.handDrawnSceneId,
                    planningBinding.scene, DrawItemBase::IsMarkerGameFocused(gameWindow),
                    mapInteractive && planningBinding.valid && planningBinding.presented.Fresh()) ||
                click.scene != planningBinding.scene || click.generation != view.generation) continue;
            const auto local = Coordinate(click.position.x - planningBinding.origin.x,
                click.position.y - planningBinding.origin.y);
            // The point under the click is already known: the hook only records this click because a
            // hit region matched, and that region's key names the point. Passing it along means the
            // core does not have to guess the marker back from the cursor with a distance tolerance.
            const auto pointId = RouteHandDrawnPointKey(click.routeTarget);
            const Coordinate roc = RelativeCoordinates::ImgMapCoordToROC(ScreenToMapImage(planningBinding, local), view.sceneId);
            if (!std::isfinite(roc.x) || !std::isfinite(roc.y)) continue;
            nlohmann::json command = {{"action", "handPoint"}, {"profileId", click.profile},
                {"sceneId", view.sceneId}, {"x", roc.x}, {"y", roc.y},
                {"expectedSceneId", click.scene}, {"expectedGeneration", click.generation},
                {"key", pointId}};
            StructuredLogger::Record("info", "routes", "hand-drawn-click",
                "region=" + click.target + " pointId=" + (pointId.empty() ? std::string("<empty-ground>") : pointId));
            PlanningResult(RoutePlanningService::Command(command));
            continue;
        }
        if (click.target.starts_with("route:")) {
            if (click.right || click.target == "route:panel" || click.target == "route:disabled" || click.target=="route:hand:panel") continue;
            if(handFarmPrompt&&!click.target.starts_with("route:hand:farm:"))continue;
            CancelGesture();
            if(click.target.starts_with("route:hand:farm:")) {
                if(!handFarmPrompt||!planning.handDrawnTypeChoosing||!planningBinding.valid||!planningBinding.presented.Fresh()||
                    click.scene!=planningBinding.scene||click.generation!=planning.generation||click.generation!=handFarmPromptGeneration)continue;
                handFarmPrompt=false;
                auto command=PlanningContext(click);command.erase("routeId");
                command["action"]=click.target=="route:hand:farm:cancel"?"handFinish":"handStart";
                command["category"]="daily";command["farmMode"]=click.target=="route:hand:farm:on";
                PlanningResult(RoutePlanningService::Command(command));
            } else if(click.target.starts_with("route:hand:type:")||click.target.starts_with("route:hand:icon:")) {
                if(!planningBinding.valid||!planningBinding.presented.Fresh()||click.scene!=planningBinding.scene||click.generation!=planning.generation)continue;
                auto command=PlanningContext(click);command.erase("routeId");
                const bool type=click.target.starts_with("route:hand:type:");
                if(type&&click.target=="route:hand:type:daily") {
                    handFarmPrompt=true;handFarmPromptGeneration=planning.generation;continue;
                }
                command["action"]=type?"handStart":"handIcon";
                command[type?"category":"icon"]=click.target.substr(std::string(type?"route:hand:type:":"route:hand:icon:").size());
                PlanningResult(RoutePlanningService::Command(command));
            } else if (click.target.starts_with("route:farm:")) {
                // Farming mode is a property of the navigation session, not a saved setting,
                // so it is applied here and now instead of round-tripping through the shell.
                auto command = PlanningContext(click);
                command["action"] = "farm";
                command["enabled"] = click.target == "route:farm:on";
                PlanningResult(RoutePlanningService::Command(command));
            } else if (click.target.starts_with("route:gapFill:")) {
                if(gapFillPending)continue;
                const bool enabled=click.target=="route:gapFill:on";gapFillPending=enabled;gapFillRequestedAt=Clock::now();
                DrawItemBase::PublishMarkerEvent({{"type","markerGapFillRequested"},{"enabled",enabled},{"expectedEnabled",!enabled}});
                planningNotice=DisplayLanguage::Choose("正在保存查漏补缺设置…", "Saving missing marker settings…");
            } else if (click.target.starts_with("route:autoReplan:")) {
                const bool enabled = click.target == "route:autoReplan:on";
                if (autoReplanPending) continue;
                autoReplanPending = enabled; autoReplanRequestedAt = Clock::now();
                DrawItemBase::PublishMarkerEvent({{"type", "markerAutoReplanRequested"}, {"profileId", click.profile},
                    {"enabled", enabled}, {"expectedEnabled", !enabled}});
                planningNotice = DisplayLanguage::Choose("正在保存实时规划设置…", "Saving live routing settings…");
            } else if (click.target == "route:addGroup") {
                std::vector<ItemDatas> additions;
                for (const auto& key : expandedMembers) {
                    const auto found = visible.find(key);
                    if (found != visible.end()) additions.push_back(mapItems[found->second]);
                }
                PlanningResult(RoutePlanningService::AddPoints(additions, PlanningContext(click)));
            } else if (click.target.starts_with("route:tool:")) {
                ClearSelection();
                auto command = PlanningContext(click);
                command["action"] = "tool"; command["tool"] = click.target.substr(11);
                PlanningResult(RoutePlanningService::Command(command));
            } else {
                if (click.target == "route:new" || click.target == "route:end") ClearSelection();
                auto command = PlanningContext(click);
                command["action"] = click.target.substr(6);
                if (click.target == "route:skip" || click.target == "route:undoSkip" || click.target == "route:guide" || click.target == "route:stop") {
                    command["routeId"] = click.routeId;
                    command["key"] = click.routeTarget;
                }
                PlanningResult(RoutePlanningService::Command(command));
            }
        } else if (click.target.starts_with("g:")) {
            if (groupMembers.contains(click.target)) { expanded = click.target; expandedMembers = groupMembers[expanded]; listPage = 0; }
        } else if (click.target == "page:next") {
            if ((listPage + 1) * expandedPageSize < expandedMembers.size()) ++listPage;
        } else if (click.target == "page:previous") { if (listPage) --listPage; }
        else if (click.target.starts_with("p:")) {
            const auto id = click.target.substr(2);
            const auto point = visible.find(id);
            if (point == visible.end()) continue;
            selected = id;
            const auto& item = mapItems[point->second];
            // Configure may arrive after this frame's visible/hit-test lists were built.
            if (!AutoRoute::IsFreeStop(item) && !DrawItemBase::AllowsGapFill(frame.sceneName, item)) {
                ClearSelection();continue;
            }
            if (click.planning || RoutePlanningService::PlanningMode()) {
                // Both mouse buttons stay out of guide/completion commands in
                // planning mode. Selection remains a separate reversible set.
                if (click.planning && !click.right) {
                    PlanningResult(RoutePlanningService::TogglePoint(item, PlanningContext(click)));
                    if (!click.gamepad && !click.keepCanvas && planningBinding.tool != "pan" &&
                        !RoutePointSelectionKeepsCanvas(click.planning, planningBinding.tool))
                        FinishToolsCanvas(planningBinding.toolsSession, planningNotice);
                    if (RouteMarkerClickDismissesTools(click.planning, click.gamepad,
                        planningBinding.toolsSession != 0))
                        DrawItemBase::PublishMarkerEvent({{"type", "markerMapToolsDismissRequested"},
                            {"profileId", click.profile}, {"sessionId", planningBinding.toolsSession}});
                }
            } else if (click.right) {
                const auto result = DrawItemBase::HandleMarkerCommand({{"type", "markerSetCompletion"}, {"profileId", click.profile},
                    {"sceneName", frame.sceneName}, {"nameId", item.nameId}, {"stateId", item.layer.stateId},
                    {"pointId", item.itemId}, {"stopKind",AutoRoute::IsFreeStop(item)?"free":"catalog"}, {"routeId",item.freeRouteId},
                    {"completed", !DrawItemBase::IsPointCompleted(frame.sceneName, item)}});
                if (!result.value("accepted", false)) StructuredLogger::Record("error", "markers", "completion-save-failed", result.value("message", ""));
            } else {
                activeMapSelectionId = ++nextMapSelectionId;
                DrawItemBase::SelectMarker(frame.sceneName, item, click.position, click.profile, activeMapSelectionId);
            }
        }
    }
    if (!routeGamepadRequestedTool.empty()) {
        const auto tool = std::exchange(routeGamepadRequestedTool, {});
        const auto current = RoutePlanningService::View();
        if (current.enabled && current.tool == tool && RouteGamepadFocused()) {
            if (tool == "pan") CancelRouteGamepad(DisplayLanguage::Choose("已返回游戏，可移动地图后再按 LB 进入", "Back in game. Move the map and press LB to re-enter."));
            else { routeGamepadCursorMode = true; routeGamepadControls.Reset(); }
        }
    }
}
