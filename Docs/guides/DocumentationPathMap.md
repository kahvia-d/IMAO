# 文档旧路径对照

使用页内搜索查找旧文件名。链接指向现在负责该主题的文档。实验原始数据、某一次测试的逐项结果或旧版公告仍可按原路径从 Git 查阅。

例如，查阅自动路线规划的早期测试，在仓库根目录执行以下命令。该命令只显示指定版本的内容，不改变当前工作区。

```powershell
git show d37387d:Docs/plans/AutoRoutePlanningTests_20260908.md
```

## 本次归并的文档

第一列为整理前提交 `d37387d` 中的路径。某次修复的判断方法归到对应功能或诊断指南，发布公告按版本在发行历史中检索。寻找当时的原话或数据时使用第一列。

| 原文件 | 当前主题 |
|---|---|
| `Docs/architecture/LayeredFeatureSources.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/archive/AutoReplanCore_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/archive/AutomaticRoutePlanning_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/archive/F8NearbyGuide_20260909.md` | [攻略窗口与路线目标](../research/MarkerGuideWindow_20260908.md) |
| `Docs/archive/GamepadEntryDiagnosis_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/archive/GamepadMapRecognition_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/archive/GamepadReturnRefusal_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/archive/IndependentMaps_20260909.md` | [地图地区与点位归属](../../map-regions/README.md) |
| `Docs/archive/MapOverlayAndFilterFix_20260907.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/archive/MarkerFeatures_20260908.md` | [点位、筛选与完成记录](../architecture/Markers.md) |
| `Docs/archive/NavigationRefresh_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/archive/OverlayCaptureNeverPublishes_20260918.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/archive/OverlayInputLatencyFix_20260917.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/archive/OverlayMotionOptimization_20260907.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/archive/Release-2026.9.17.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.17.3.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.17.4.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.17.5.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.17.6.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.18.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/Release-2026.9.9.6.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/archive/ResourceSelectionRegression_20260909.md` | [地图资源的打包、选择与更新](../ResourceUpdates.md) |
| `Docs/archive/SparseMapViewport_20260909.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/archive/TethysVideoReview_20260909.md` | [独立场景的坐标校准](KuroSceneCalibrationSamples.md) |
| `Docs/guides/CloudWuthering_zh-Hans.md` | [云鸣潮使用说明](https://kahvia-d.github.io/IMAO-Docs/windows/cloud/) |
| `Docs/guides/DocumentationMaintenance.md` | [文档维护约定](../README.md#文档维护约定) |
| `Docs/guides/RouteGuideFallbackAndSkip_zh-Hans.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/plans/2026-10-14-english-coordinate-model.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/plans/2026-11-11-overlay-sizing.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/plans/2026-11-11-startup-latency.md` | [IMao 程序安装与更新](../ProgramUpdates.md) |
| `Docs/plans/2026-11-11-window-placement.md` | [测试与回归](Testing.md) |
| `Docs/plans/2026-11-12-docs-organization.md` | [文档维护约定](../README.md#文档维护约定) |
| `Docs/plans/2026-12-24-spatial-anchor-handoff.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-angles.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-field.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-general.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-iterations.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-latency.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-online.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-preview.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/2026-12-25-spatial-window.md` | [空间锚点与方向提示](../architecture/SpatialAnchors.md) |
| `Docs/plans/AutoRoutePlanningTests_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/plans/CloudWutheringAdaptationPlan_20261103.md` | [云鸣潮采集与诊断](../MemoryDiagnostics.md#云鸣潮) |
| `Docs/plans/CoordinateHandoffStability_20261016_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/KuroPsMaptest-Handoff.md` | [地图地区与点位归属](../../map-regions/README.md) |
| `Docs/plans/NativeRoutePlanningMap_20260928.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/plans/NoExtrapolationPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/OcrAsyncFloorPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/OcrDelayPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/OldPcLocalizationPlan_20261031.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/plans/PerformanceMemoryPlan_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/plans/PerformanceOptimizationPlan_zh-Hans.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/plans/PixelAnchorHandoffRecovery_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/ReproCaptureReliabilityPlan_20261031.md` | [测试与回归](Testing.md) |
| `Docs/plans/RouteCollectionsAndTransfer_20261001.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/plans/RuntimeMemoryPlan_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/plans/StatefulDisplayPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/plans/VisibilityAndDeltaPlan_20261031.md` | [点位、筛选与完成记录](../architecture/Markers.md) |
| `Docs/plans/VisualIndexVocabularySharing.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/releases/Release-2026.10.1.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.10.1.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.10.3.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.10.4.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.10.4.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.10.6.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.19.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.19.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.21.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.22.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.23.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.25.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.25.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.26.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.26.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.26.3.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.27.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.28.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.28.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.28.3.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.28.4.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/releases/Release-2026.9.30.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/research/ClientCaptureCropFix_20261024.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/research/CloudWutheringCaptureValidation_20261103.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/research/CoordinateAnnotationExpansion_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateExpandedEvaluation_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateFinetune_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateFlightEffectRetrain_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateImageGap_20261015_zh-Hans.md` | [坐标识别样本采集工具](../CoordinateSampleCapture_zh-Hans.md) |
| `Docs/research/CoordinateIndependentEvaluation_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateInputAlignment_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateOwnYoloXY_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinatePairedFinetune_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateRegressionRecovery_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateSignLayout_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateSignRecovery_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateStationaryGrass_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateTargetedRetrain_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CoordinateYoloIntegration_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/CpuMemoryInvestigation_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/research/DiagnosticReproCapture_20261023.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/research/DocumentationContentAudit_20261112.md` | [文档维护约定](../README.md#文档维护约定) |
| `Docs/research/FeatureSizeComparison-20261002.md` | [构建地图地区包](KuroTileFeaturePacks.md) |
| `Docs/research/GamepadCursor_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/research/HandDrawnFreePoints_20261004.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/research/HandRouteEditing_20261005.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/research/ImageAnchoredOverlay_20260908.md` | [地图坐标与屏幕投影](../architecture/Coordinates.md) |
| `Docs/research/KuroPointChanges_20261006.md` | [更新库街区点位](KuroMapDataSource.md) |
| `Docs/research/LayeredFloorIndexFrame_20260926.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/research/LayeredFloorRetention_20261001.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/research/MapMarkerFlickerAudit_20261031.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MapMarkerFlicker_20260928.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MapMarkerFlicker_20260928_evening_playerlog.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MapMarkerFlicker_20261013_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MapMarkerFlicker_20261014_even_diagnostic.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MapRecognitionAudit_20260906.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/research/MarkerDetectabilityCollection_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/research/MarkerDetectabilitySpike_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/research/MarkerDetectabilityV2_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/research/MarkerGuideLayout_20260908.md` | [攻略窗口与路线目标](../research/MarkerGuideWindow_20260908.md) |
| `Docs/research/MinimapMarkerFlickerFix_20261019_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MinimapMarkerFlicker_20261018_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/MinimapReadoutProjection_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/MinimapReadoutPublication_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/OcrSignWitness_20260930.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/research/OfflinePerformance_20261213.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/research/OverlayContinuityFix_20260908.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/OverlayDragRecovery_20261004.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/research/OverlayFocusStateFix_20261004.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/research/PerformanceAndFloors_20261214.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/research/PerformanceExploration_20261214.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/research/PlayerCursorStutter_20261020.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/research/PreReleaseAudit_20261215.md` | [测试与回归](Testing.md) |
| `Docs/research/ProgramUpdateDiskReuse_20261010.md` | [IMao 程序安装与更新](../ProgramUpdates.md) |
| `Docs/research/ProjectAudit_20260907.md` | [测试与回归](Testing.md) |
| `Docs/research/ReadoutContinuity_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/ReadoutDirectTest_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/ReadoutJitterFix_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/ReadoutMotion_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/ReadoutScheduling_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/Refactor_20260907.md` | [IMao 系统架构](../architecture/Overview.md) |
| `Docs/research/RouteLibraryAndHandDrawn_20260928.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/research/RouteUiTrimAudit_20261001.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/research/RouteUsability_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/research/RuntimePerformance_20261118.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/research/TeleportRecovery_20261215.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/research/TestResourceStateIncident_20261020.md` | [地图资源的打包、选择与更新](../ResourceUpdates.md) |
| `Docs/research/VideoReplay.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/research/ViewportColdStartRanking_20261008.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/research/VisualIndexRebuildRegression_20261008.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |

## 地区、定位与历史验收

下列文件名仅供检索旧引用。现行规则、可复现的验证方法及更正见右侧页面。

| 旧路径 | 当前主题 |
|---|---|
| `Docs/architecture/MapRegionOnDemandHandoff.md` | [地图资源安装与移除](../ResourceUpdates.md) |
| `Docs/archive/DreamzhouCandidateFeaturePack.md` | [视觉定位与地区包](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/archive/GamepadAdaptationDesign_20260908.md` | [手柄操作与输入焦点](../research/MapTools_20260908.md) |
| `Docs/research/CandidatePackRedundancy.md` | [地区包的定位验证](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/research/DetectorMigrationDecision_20261008.md` | [特征匹配与定位验证](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/research/LayeredMapFalsePositive_Hukou_20260926.md` | [楼层误判与地表证据](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/research/LayeredMapFeatureMeasurement_20260922.md` | [分层特征与合成图](../architecture/LayeredMapFeaturePackPlan.md) |
| `Docs/research/MengshuTianluo_20260930.md` | [独立场景校准](KuroSceneCalibrationSamples.md) |
| `Docs/research/MinimapRetrievalAudit_20260907.md` | [跨区域恢复与回归来源](../research/MinimapRecoveryFix_20260907.md) |
| `Docs/research/ResourcePackagePickerFix-20260909.md` | [离线导入与文件选择](Testing.md) |
| `Docs/research/ResourceUpdateValidation.md` | [地图资源更新与验证](../ResourceUpdates.md) |
| `Docs/research/RoyMaps_20260909.md` | [独立场景比例与校准](KuroSceneCalibrationSamples.md) |
| `Docs/research/SparseMinimapFusion_20260909.md` | [地形与读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/research/TethysCalibration_20260909.md` | [独立场景四点校准](KuroSceneCalibrationSamples.md) |
| `Docs/research/ZscjLayerAttribute_20260927.md` | [开放层与无楼层属性的点位](../architecture/LayeredMapOpenness_20260927.md) |

## 更早的文件名

较早的文档曾从 `Docs/` 根目录和旧计划目录集中到子目录。如果旧链接来自那次调整之前，使用第二列的路径读取上述提交，第三列直接打开现行入口。

| 早期路径 | 原稿所在路径 | 当前主题 |
|---|---|---|
| `Docs/AutoRoutePlanningTests_20260908.md` | `Docs/plans/AutoRoutePlanningTests_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/Build_zh-Hans.md` | `Docs/guides/Build_zh-Hans.md` | [Windows 开发环境与构建](Build_zh-Hans.md) |
| `Docs/CandidatePackRedundancy.md` | `Docs/research/CandidatePackRedundancy.md` | [地区包的定位验证](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/ClientCaptureCropFix_20261024.md` | `Docs/research/ClientCaptureCropFix_20261024.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/CloudWutheringAdaptationPlan_20261103.md` | `Docs/plans/CloudWutheringAdaptationPlan_20261103.md` | [云鸣潮采集与诊断](../MemoryDiagnostics.md#云鸣潮) |
| `Docs/CloudWutheringCaptureValidation_20261103.md` | `Docs/research/CloudWutheringCaptureValidation_20261103.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/CloudWuthering_zh-Hans.md` | `Docs/guides/CloudWuthering_zh-Hans.md` | [云鸣潮使用说明](https://kahvia-d.github.io/IMAO-Docs/windows/cloud/) |
| `Docs/Compile_en.md` | `Docs/archive/Compile_en.md` | [Compile_en](../archive/Compile_en.md) |
| `Docs/Compile_zh-Hans.md` | `Docs/archive/Compile_zh-Hans.md` | [Compile_zh-Hans](../archive/Compile_zh-Hans.md) |
| `Docs/CoordinateAnnotationExpansion_20261015_zh-Hans.md` | `Docs/research/CoordinateAnnotationExpansion_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateCaptureStudy_20261014_zh-Hans.md` | `Docs/research/CoordinateCaptureStudy_20261014_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateCoverageFinetune_20261015_zh-Hans.md` | `Docs/research/CoordinateCoverageFinetune_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateExpandedEvaluation_20261015_zh-Hans.md` | `Docs/research/CoordinateExpandedEvaluation_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateFinetune_20261015_zh-Hans.md` | `Docs/research/CoordinateFinetune_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateFlightEffectRetrain_20261016_zh-Hans.md` | `Docs/research/CoordinateFlightEffectRetrain_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateHandoffStability_20261016_zh-Hans.md` | `Docs/plans/CoordinateHandoffStability_20261016_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/CoordinateImageGap_20261015_zh-Hans.md` | `Docs/research/CoordinateImageGap_20261015_zh-Hans.md` | [坐标识别样本采集工具](../CoordinateSampleCapture_zh-Hans.md) |
| `Docs/CoordinateIndependentEvaluation_20261016_zh-Hans.md` | `Docs/research/CoordinateIndependentEvaluation_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateInputAlignment_20261015_zh-Hans.md` | `Docs/research/CoordinateInputAlignment_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateLineExperiment_20261015_zh-Hans.md` | `Docs/research/CoordinateLineExperiment_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateOwnYoloExpansion_20261015_zh-Hans.md` | `Docs/research/CoordinateOwnYoloExpansion_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateOwnYoloPilot_20261015_zh-Hans.md` | `Docs/research/CoordinateOwnYoloPilot_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateOwnYoloXY_20261015_zh-Hans.md` | `Docs/research/CoordinateOwnYoloXY_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinatePairedFinetune_20261015_zh-Hans.md` | `Docs/research/CoordinatePairedFinetune_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateRegressionRecovery_20261016_zh-Hans.md` | `Docs/research/CoordinateRegressionRecovery_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateSignLayout_20261015_zh-Hans.md` | `Docs/research/CoordinateSignLayout_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateSignRecovery_20261016_zh-Hans.md` | `Docs/research/CoordinateSignRecovery_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateStationaryGrass_20261015_zh-Hans.md` | `Docs/research/CoordinateStationaryGrass_20261015_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateTargetedRetrain_20261016_zh-Hans.md` | `Docs/research/CoordinateTargetedRetrain_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateYoloCropRobustness_zh-Hans.md` | `Docs/research/CoordinateYoloCropRobustness_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateYoloIntegration_20261016_zh-Hans.md` | `Docs/research/CoordinateYoloIntegration_20261016_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CoordinateYoloResume_zh-Hans.md` | `Docs/guides/CoordinateYoloResume_zh-Hans.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/CpuMemoryInvestigation_20261020.md` | `Docs/research/CpuMemoryInvestigation_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/DetectorMigrationDecision_20261008.md` | `Docs/research/DetectorMigrationDecision_20261008.md` | [特征匹配与定位验证](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/DiagnosticReproCapture_20261023.md` | `Docs/research/DiagnosticReproCapture_20261023.md` | [诊断采集与录像回放](../MemoryDiagnostics.md) |
| `Docs/DreamzhouCandidateFeaturePack.md` | `Docs/archive/DreamzhouCandidateFeaturePack.md` | [视觉定位与地区包](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/FarmMode_20260927.md` | `Docs/research/FarmMode_20260927.md` | [刷怪采集与每日进度](../research/FarmMode_20260927.md) |
| `Docs/FeatureSizeComparison-20261002.md` | `Docs/research/FeatureSizeComparison-20261002.md` | [构建地图地区包](KuroTileFeaturePacks.md) |
| `Docs/GamepadCursor_20260908.md` | `Docs/research/GamepadCursor_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/HandDrawnFreePoints_20261004.md` | `Docs/research/HandDrawnFreePoints_20261004.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/HandRouteEditing_20261005.md` | `Docs/research/HandRouteEditing_20261005.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/ImageAnchoredOverlay_20260908.md` | `Docs/research/ImageAnchoredOverlay_20260908.md` | [地图坐标与屏幕投影](../architecture/Coordinates.md) |
| `Docs/KuroMapDataSource.md` | `Docs/guides/KuroMapDataSource.md` | [更新库街区点位](KuroMapDataSource.md) |
| `Docs/KuroMapSyncStoreListing.md` | `Docs/guides/KuroMapSyncStoreListing.md` | [库街区扩展的商店发布与桌面桥接](KuroMapSyncStoreListing.md) |
| `Docs/KuroPointChanges_20261006.md` | `Docs/research/KuroPointChanges_20261006.md` | [更新库街区点位](KuroMapDataSource.md) |
| `Docs/KuroPsMaptest-Handoff.md` | `Docs/plans/KuroPsMaptest-Handoff.md` | [地图地区与点位归属](../../map-regions/README.md) |
| `Docs/KuroSceneCalibrationSamples.md` | `Docs/guides/KuroSceneCalibrationSamples.md` | [独立场景的坐标校准](KuroSceneCalibrationSamples.md) |
| `Docs/KuroSyncCredentialNaming_20260927.md` | `Docs/research/KuroSyncCredentialNaming_20260927.md` | [进度同步故障案例：已经连接，为什么仍然不能同步](../research/KuroSyncCredentialNaming_20260927.md) |
| `Docs/KuroTileFeaturePacks.md` | `Docs/guides/KuroTileFeaturePacks.md` | [构建地图地区包](KuroTileFeaturePacks.md) |
| `Docs/LayeredFloorIndexFrame_20260926.md` | `Docs/research/LayeredFloorIndexFrame_20260926.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/LayeredFloorRetention_20261001.md` | `Docs/research/LayeredFloorRetention_20261001.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/LayeredMapFalsePositive_Hukou_20260926.md` | `Docs/research/LayeredMapFalsePositive_Hukou_20260926.md` | [楼层误判与地表证据](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/LayeredMapFeatureMeasurement_20260922.md` | `Docs/research/LayeredMapFeatureMeasurement_20260922.md` | [分层特征与合成图](../architecture/LayeredMapFeaturePackPlan.md) |
| `Docs/LayeredMapFeaturePackPlan.md` | `Docs/architecture/LayeredMapFeaturePackPlan.md` | [分层特征包](../architecture/LayeredMapFeaturePackPlan.md) |
| `Docs/LayeredMapOpenness_20260927.md` | `Docs/architecture/LayeredMapOpenness_20260927.md` | [分层地图的显示规则](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/LegacyDataRecovery_20260927.md` | `Docs/research/LegacyDataRecovery_20260927.md` | [旧版点位恢复](../research/LegacyDataRecovery_20260927.md) |
| `Docs/LocalAccounts_20260926.md` | `Docs/research/LocalAccounts_20260926.md` | [本地点位记录本与库街区同步](../research/LocalAccounts_20260926.md) |
| `Docs/MapMarkerFlickerAudit_20261031.md` | `Docs/research/MapMarkerFlickerAudit_20261031.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MapMarkerFlicker_20260928.md` | `Docs/research/MapMarkerFlicker_20260928.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MapMarkerFlicker_20260928_evening_playerlog.md` | `Docs/research/MapMarkerFlicker_20260928_evening_playerlog.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MapMarkerFlicker_20261013_even.md` | `Docs/research/MapMarkerFlicker_20261013_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MapMarkerFlicker_20261014_even_diagnostic.md` | `Docs/research/MapMarkerFlicker_20261014_even_diagnostic.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MapRecognitionAudit_20260906.md` | `Docs/research/MapRecognitionAudit_20260906.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/MapRegionOnDemandHandoff.md` | `Docs/architecture/MapRegionOnDemandHandoff.md` | [地图资源安装与移除](../ResourceUpdates.md) |
| `Docs/MapTools_20260908.md` | `Docs/research/MapTools_20260908.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/MarkerDetectabilityCollection_20261029.md` | `Docs/research/MarkerDetectabilityCollection_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/MarkerDetectabilityMaintenance.md` | `Docs/guides/MarkerDetectabilityMaintenance.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/MarkerDetectabilitySpike_20261029.md` | `Docs/research/MarkerDetectabilitySpike_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/MarkerDetectabilityV2_20261029.md` | `Docs/research/MarkerDetectabilityV2_20261029.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/MarkerDetectabilityWorkflow_zh-Hans.md` | `Docs/guides/MarkerDetectabilityWorkflow_zh-Hans.md` | [查漏补缺名录](MarkerDetectabilityMaintenance.md) |
| `Docs/MarkerGuideLayout_20260908.md` | `Docs/research/MarkerGuideLayout_20260908.md` | [攻略窗口与路线目标](../research/MarkerGuideWindow_20260908.md) |
| `Docs/MarkerGuideWindow_20260908.md` | `Docs/research/MarkerGuideWindow_20260908.md` | [攻略窗口与路线目标](../research/MarkerGuideWindow_20260908.md) |
| `Docs/MengshuTianluo_20260930.md` | `Docs/research/MengshuTianluo_20260930.md` | [独立场景校准](KuroSceneCalibrationSamples.md) |
| `Docs/MiniMapOverlayDesign_zh-Hans.md` | `Docs/plans/MiniMapOverlayDesign_zh-Hans.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/MinimapMarkerFlickerFix_20261019_even.md` | `Docs/research/MinimapMarkerFlickerFix_20261019_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MinimapMarkerFlicker_20261018_even.md` | `Docs/research/MinimapMarkerFlicker_20261018_even.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/MinimapMarkerRenderPerfPlan_zh-Hans.md` | `Docs/plans/MinimapMarkerRenderPerfPlan_zh-Hans.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/MinimapReadoutProjection_20261018_zh-Hans.md` | `Docs/research/MinimapReadoutProjection_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/MinimapReadoutPublication_20261018_zh-Hans.md` | `Docs/research/MinimapReadoutPublication_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/MinimapRecoveryFix_20260907.md` | `Docs/research/MinimapRecoveryFix_20260907.md` | [跨区域找回位置](../research/MinimapRecoveryFix_20260907.md) |
| `Docs/MinimapRetrievalAudit_20260907.md` | `Docs/research/MinimapRetrievalAudit_20260907.md` | [跨区域恢复与回归来源](../research/MinimapRecoveryFix_20260907.md) |
| `Docs/MirrorChyanIntegration.md` | `Docs/architecture/MirrorChyanIntegration.md` | [Mirror 酱的下载源选择与兼容性](../architecture/MirrorChyanIntegration.md) |
| `Docs/NativeRoutePlanningMap_20260928.md` | `Docs/plans/NativeRoutePlanningMap_20260928.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/NoExtrapolationPlan_20261101.md` | `Docs/plans/NoExtrapolationPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/OcrAsyncFloorPlan_20261101.md` | `Docs/plans/OcrAsyncFloorPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/OcrDelayPlan_20261101.md` | `Docs/plans/OcrDelayPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/OcrSignWitness_20260930.md` | `Docs/research/OcrSignWitness_20260930.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/OldPcLocalizationPlan_20261031.md` | `Docs/plans/OldPcLocalizationPlan_20261031.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/OverlayContinuityFix_20260908.md` | `Docs/research/OverlayContinuityFix_20260908.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/OverlayDragRecovery_20261004.md` | `Docs/research/OverlayDragRecovery_20261004.md` | [地图标记闪烁与错位](MarkerFlickerDiagnosis.md) |
| `Docs/OverlayFocusStateFix_20261004.md` | `Docs/research/OverlayFocusStateFix_20261004.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/PerformanceMemoryPlan_20261020.md` | `Docs/plans/PerformanceMemoryPlan_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/PerformanceOptimizationPlan_zh-Hans.md` | `Docs/plans/PerformanceOptimizationPlan_zh-Hans.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/PixelAnchorHandoffRecovery_20261018_zh-Hans.md` | `Docs/plans/PixelAnchorHandoffRecovery_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/PlayerCursorStutter_20261020.md` | `Docs/research/PlayerCursorStutter_20261020.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/ProgramShardIncrementalPlan.md` | `Docs/architecture/ProgramShardIncrementalPlan.md` | [程序分片与验证](../architecture/ProgramShardIncrementalPlan.md) |
| `Docs/ProgramUpdateDiskReuse_20261010.md` | `Docs/research/ProgramUpdateDiskReuse_20261010.md` | [IMao 程序安装与更新](../ProgramUpdates.md) |
| `Docs/ProjectAudit_20260907.md` | `Docs/research/ProjectAudit_20260907.md` | [测试与回归](Testing.md) |
| `Docs/ReadoutContinuity_20261018_zh-Hans.md` | `Docs/research/ReadoutContinuity_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/ReadoutDirectTest_20261018_zh-Hans.md` | `Docs/research/ReadoutDirectTest_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/ReadoutJitterFix_20261018_zh-Hans.md` | `Docs/research/ReadoutJitterFix_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/ReadoutMotion_20261018_zh-Hans.md` | `Docs/research/ReadoutMotion_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/ReadoutScheduling_20261018_zh-Hans.md` | `Docs/research/ReadoutScheduling_20261018_zh-Hans.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/Refactor_20260907.md` | `Docs/research/Refactor_20260907.md` | [IMao 系统架构](../architecture/Overview.md) |
| `Docs/Release-2026.10.1.1.md` | `Docs/releases/Release-2026.10.1.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.10.1.2.md` | `Docs/releases/Release-2026.10.1.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.10.2.1.md` | `Docs/releases/Release-2026.10.2.1.md` | [Release-2026.10.2.1](../releases/Release-2026.10.2.1.md) |
| `Docs/Release-2026.10.2.2.md` | `Docs/releases/Release-2026.10.2.2.md` | [Release-2026.10.2.2](../releases/Release-2026.10.2.2.md) |
| `Docs/Release-2026.10.3.1.md` | `Docs/releases/Release-2026.10.3.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.10.4.1.md` | `Docs/releases/Release-2026.10.4.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.10.4.2.md` | `Docs/releases/Release-2026.10.4.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.10.6.1.md` | `Docs/releases/Release-2026.10.6.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.18.1.md` | `Docs/releases/Release-2026.9.18.1.md` | [Release-2026.9.18.1](../releases/Release-2026.9.18.1.md) |
| `Docs/Release-2026.9.19.1.md` | `Docs/releases/Release-2026.9.19.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.19.2.md` | `Docs/releases/Release-2026.9.19.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.21.1.md` | `Docs/releases/Release-2026.9.21.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.22.1.md` | `Docs/releases/Release-2026.9.22.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.23.1.md` | `Docs/releases/Release-2026.9.23.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.25.1.md` | `Docs/releases/Release-2026.9.25.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.25.2.md` | `Docs/releases/Release-2026.9.25.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.26.1.md` | `Docs/releases/Release-2026.9.26.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.26.2.md` | `Docs/releases/Release-2026.9.26.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.26.3.md` | `Docs/releases/Release-2026.9.26.3.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.27.1.md` | `Docs/releases/Release-2026.9.27.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.27.2.md` | `Docs/releases/Release-2026.9.27.2.md` | [Release-2026.9.27.2](../releases/Release-2026.9.27.2.md) |
| `Docs/Release-2026.9.28.1.md` | `Docs/releases/Release-2026.9.28.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.28.2.md` | `Docs/releases/Release-2026.9.28.2.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.28.3.md` | `Docs/releases/Release-2026.9.28.3.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.28.4.md` | `Docs/releases/Release-2026.9.28.4.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.30.1.md` | `Docs/releases/Release-2026.9.30.1.md` | [发行历史](https://github.com/kahvia-d/IMAO/releases) |
| `Docs/Release-2026.9.9.3.md` | `Docs/releases/Release-2026.9.9.3.md` | [Release-2026.9.9.3](../releases/Release-2026.9.9.3.md) |
| `Docs/ReproCaptureReliabilityPlan_20261031.md` | `Docs/plans/ReproCaptureReliabilityPlan_20261031.md` | [测试与回归](Testing.md) |
| `Docs/ResearchArtifactRetention_zh-Hans.md` | `Docs/guides/ResearchArtifactRetention_zh-Hans.md` | [研究材料与可复现性](ResearchArtifactRetention_zh-Hans.md) |
| `Docs/ResourcePackagePickerFix-20260909.md` | `Docs/research/ResourcePackagePickerFix-20260909.md` | [离线导入与文件选择](Testing.md) |
| `Docs/ResourceUpdateValidation.md` | `Docs/research/ResourceUpdateValidation.md` | [地图资源更新与验证](../ResourceUpdates.md) |
| `Docs/RouteCollectionsAndTransfer_20261001.md` | `Docs/plans/RouteCollectionsAndTransfer_20261001.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/RouteGuideFallbackAndSkip_zh-Hans.md` | `Docs/guides/RouteGuideFallbackAndSkip_zh-Hans.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/RouteLibraryAndHandDrawn_20260928.md` | `Docs/research/RouteLibraryAndHandDrawn_20260928.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/RouteUiTrimAudit_20261001.md` | `Docs/research/RouteUiTrimAudit_20261001.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/RouteUsability_20260908.md` | `Docs/research/RouteUsability_20260908.md` | [路线规划与导航](../architecture/Routes.md) |
| `Docs/RoyMaps_20260909.md` | `Docs/research/RoyMaps_20260909.md` | [独立场景比例与校准](KuroSceneCalibrationSamples.md) |
| `Docs/RuntimeMemoryPlan_20261020.md` | `Docs/plans/RuntimeMemoryPlan_20261020.md` | [性能测量与结果解释](PerformanceValidation.md) |
| `Docs/SparseMinimapFusion_20260909.md` | `Docs/research/SparseMinimapFusion_20260909.md` | [地形与读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/StatefulDisplayPlan_20261101.md` | `Docs/plans/StatefulDisplayPlan_20261101.md` | [地形匹配与坐标读数的交接](../architecture/CoordinateHandoff.md) |
| `Docs/TestResourceStateIncident_20261020.md` | `Docs/research/TestResourceStateIncident_20261020.md` | [地图资源的打包、选择与更新](../ResourceUpdates.md) |
| `Docs/TethysCalibration_20260909.md` | `Docs/research/TethysCalibration_20260909.md` | [独立场景四点校准](KuroSceneCalibrationSamples.md) |
| `Docs/ViewportColdStartRanking_20261008.md` | `Docs/research/ViewportColdStartRanking_20261008.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/VisibilityAndDeltaPlan_20261031.md` | `Docs/plans/VisibilityAndDeltaPlan_20261031.md` | [点位、筛选与完成记录](../architecture/Markers.md) |
| `Docs/VisualIndexRebuildRegression_20261008.md` | `Docs/research/VisualIndexRebuildRegression_20261008.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/VisualIndexVocabularySharing.md` | `Docs/plans/VisualIndexVocabularySharing.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/VisualLocalization_zh-Hans.md` | `Docs/architecture/VisualLocalization_zh-Hans.md` | [视觉定位](../architecture/VisualLocalization_zh-Hans.md) |
| `Docs/ZscjLayerAttribute_20260927.md` | `Docs/research/ZscjLayerAttribute_20260927.md` | [开放层与无楼层属性的点位](../architecture/LayeredMapOpenness_20260927.md) |
| `Docs/superpowers/plans/2026-10-14-english-coordinate-model.md` | `Docs/plans/2026-10-14-english-coordinate-model.md` | [坐标识别回放与样本核验](CoordinateReplay.md) |
| `Docs/superpowers/plans/2026-11-11-overlay-sizing.md` | `Docs/plans/2026-11-11-overlay-sizing.md` | [局内地图工具与手柄输入](../research/MapTools_20260908.md) |
| `Docs/superpowers/plans/2026-11-11-startup-latency.md` | `Docs/plans/2026-11-11-startup-latency.md` | [IMao 程序安装与更新](../ProgramUpdates.md) |
| `Docs/superpowers/plans/2026-11-11-window-placement.md` | `Docs/plans/2026-11-11-window-placement.md` | [测试与回归](Testing.md) |
