#pragma once
#include <string>
#include <unordered_map>
#include <nlohmann/json.hpp>
#include "Windows.h"
#include "../ImGuiOverWindows.h"
#include "../../Coordinate/CoordinateStruct.h"
#include <thread>
#include <atomic>
#include <functional>
#include <wrl/client.h>
using json = nlohmann::json;

#include "../../Domain/MapData.h"
#include "../../Runtime/NearbySelection.h"
#include "../../Runtime/GapFillFilter.h"
#include "../../Runtime/CompletionReadView.h"
#include "../../Runtime/RenderCompletionRead.h"

struct ItemTextureData {
	std::string nameId;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;

	ItemTextureData(std::string nameId = "", const Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& texture = nullptr)
		: nameId(nameId), texture(texture) {
	}
};


struct MarkerCatalog;
class DrawItemBase {
public:
	static void Initi();
	static void Shutdown();
	static void RenderPointCircle(ImTextureID texture, ImVec2 position, float radius, float transparency, ImColor circleColor);
	static void AddItemDataFromJson(std::string itemId);
	static void ClearItemData(std::string itemId);
	static void SaveItemPoint(std::string scene, ItemDatas itemDatas);
	static void RemoveSavedItemPoint(std::string scene, ItemDatas itemDatas);
	static bool IsValidItemNameId(std::string itemNameId);
	// Kuro map icons are synchronized outside the DLL so new item types do not
	// require adding a new Windows resource for every upstream update.
	static std::string GetExternalIconPath(const std::string& itemNameId);
	static std::vector<std::string> GetFilteredPoints(std::string scene, std::string nameId);
    static PointFilterCompletionRead ReadPointFilterCompletions(const std::string& scene);
    static PointRenderCompletionRead ReadPointRenderCompletions(const std::string& scene);
    static bool IsPointCompleted(const std::string& scene, const ItemDatas& item);
    // Whether a point belongs to a category the game refills every day (采集物 ∪ 敌人).
    // Only these are auto-marked by the farming mode, excluded from synchronization and
    // cleared by the 04:00 reset; everything else keeps needing a deliberate mark.
    static bool IsRefreshablePoint(const std::string& nameId);
    static bool IsCollectiblePoint(const std::string& nameId);
    static std::size_t ResetRouteDailyCompletions(const std::string& profile,const std::string& scene,const std::vector<ItemDatas>& items);
    static nlohmann::json SetFarmPointCompletion(const std::string& profile, const ItemDatas& item);
    static nlohmann::json SetFreePointCompletion(const std::string& profile, const ItemDatas& item, bool completed);
    static void PruneFreePointCompletions(const std::string& profile,const std::string& routeId,const std::unordered_set<std::string>& retained);
    static void RemoveFreePointCompletions(const std::string& profile,const std::string& routeId);
    static bool IsRefreshablePointId(const std::string& pointId);
    // Reports the daily 04:00 reset of the farming ledger exactly once per boundary, and says
    // whether it just happened so the caller can refresh whatever cached the old completions.
    // Called from the overlay's per-frame path; after the first call of each day it is one flag
    // check.
    static bool ReportFarmLedgerExpiry();
    static json HandleMarkerCommand(const json& command);
    static void SetMarkerEventCallback(std::function<void(const json&)> callback);
    static void PublishMarkerEvent(json event);
    static void PublishMarkerCandidates(const std::string& profileId, const std::string& sceneName, json candidates,
        bool gamepad = false, std::uint64_t gameHwnd = 0);
    static json PublishNearbyCandidates(NearbySelection::Observation observation, NearbySelection::Intent intent, bool gamepad, bool publish = true);
    static json CompleteNearbySingle(const NearbySelection::Observation& initial);
    // Resolves the one eligible nearby point of a guide key press that has a caller
    // waiting for it, so an unambiguous nearest point opens without a chooser window.
    static json ResolveNearbyGuide(const NearbySelection::Observation& initial);
    static std::uint64_t MarkerFilterRevision();
    static bool AllowsGapFill(const std::string& scene, const ItemDatas& item);
    static void NotifyNearby(const std::string& message, const std::string& outcome);
    static void UpdateMarkerContext(const std::string& sceneName);
    static void ClearMarkerCandidates(bool force = false);
    static void SelectMarker(const std::string& scene, const ItemDatas& item, POINT desktopPosition, const std::string& profileId = "");
    static void SelectMarker(const std::string& scene, const ItemDatas& item, POINT desktopPosition,
        const std::string& profileId, std::uint64_t mapSelectionId);
    static void SetGuideWindow(HWND window, const json& registration = json::object());
    static json FocusedGuideWindow();
    static json VisibleGuideWindow();
    static bool IsMarkerDisplayContext(HWND game);
    static bool IsMarkerGameFocused(HWND game);
    static std::string MarkerProfile();

	static std::vector<ItemTextureData> itemsTextureData;
	// nameId -> subscript in itemsTextureData. The vector is only ever appended to, so a subscript
	// stays valid until the D3D device is recreated and both are cleared together.
	static std::unordered_map<std::string, std::size_t> itemTextureIndex;
    static std::shared_ptr<const MarkerCatalog> MarkerPoints(int sceneId);
    // Category labels/metadata only. Positions are shared through MarkerPoints.
	static json itemsJsonData_World;
	static json itemsJsonData_Tethys;
	static json itemsJsonData_Fabricatorium;
	static json itemsJsonData_Avinoleum;
	static json itemsJsonData_Lahai;
	static json itemsJsonData_LowerVault;
	static json itemsJsonData_Darkplain;
	static json itemsJsonData_TimeRiftRuins;
	static json itemsJsonData_MengshuTianluo;
	static std::shared_ptr<const std::vector<ItemsDatas>> GetSceneItemsSnapshot(int sceneId);

private:
	static json& GetSavedItemPoints();
	static void LoadItemsjson();
	static void Thread_ReadSavedPointsJson();
	static bool FindItemJsonData(int sceneId, json*& itemJsonData);
	// The farming ledger's write paths: one point (a mark the player made, redirected here
	// because the category never belongs in the synchronized document) and one batch (the
	// targets the farming mode reached together).
	static json HandleFarmSetCompletion(const json& command);
	static json HandleFarmBatchCompletion(const json& command);
	//static json savedItemPoints;
	static std::thread thread_ReadSavedPointsJson;
	static std::atomic_bool savedPointsThreadStop;
    static std::filesystem::path savedJsonPath;
};

