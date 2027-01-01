# IMao 功能验证与历史更正

按要核实的问题选择文档。当前可复现的检查和适用范围列在下表。仍待实机确认的内容见[待验证事项](../OpenWork.md)。从旧文件名查找现行说明时使用[路径对照](../guides/DocumentationPathMap.md)。

## 地图坐标、地区与楼层

| 要核对的问题 | 检查入口 |
|---|---|
| 独立场景的标定能否复用 | [坐标换算](../architecture/Coordinates.md)与[四点校准](../guides/KuroSceneCalibrationSamples.md)。分别核对地图投影、小地图比例和独立参考图 |
| 移除旧基础库后能否定位 | [地区包验证](../MapRegionRefactor-Handoff.md)与[构建指南](../guides/KuroTileFeaturePacks.md)。预检成功后还需独立定位样本 |
| 地表与楼层共享底图 | [逐层合成](../architecture/LayeredMapFeaturePackPlan.md)与[显示规则](../architecture/LayeredMapOpenness_20260927.md)。分别验证平面位置、楼层身份、可见性与完成资格 |

## 定位与跨区恢复

| 要核对的问题 | 检查入口 |
|---|---|
| 传送后仍在搜索旧位置 | [检索流程](../architecture/VisualLocalization_zh-Hans.md)与[跨区回归](MinimapRecoveryFix_20260907.md)。回放能检查恢复行为，不能代替独立真值 |
| 稀疏地形或读数不完整 | [地形与读数](../architecture/CoordinateHandoff.md)。区分候选、跨帧确认与可显示的位置 |

## 坐标读数与模型

[样本采集](../CoordinateSampleCapture_zh-Hans.md)、[离线计分](../CoordinateOfflineEvaluation_zh-Hans.md)和[CTC 回放](../guides/CoordinateReplay.md)分别回答输入是否可用、分母如何确定和现行实现如何验证。见[研究材料的复现范围](../guides/ResearchArtifactRetention_zh-Hans.md)。

## 采集、覆盖层与帧率

[截图回读](../GameFrameDropAnalysis_20260917.md)与[游戏帧率](../GameFrameCostAnalysis_20260918.md)需要分别测量。早期呈现方式的帧率比较已经[更正](../releases/Release-2026.9.18.1.md)。复测采用[交替对照](../guides/PerformanceValidation.md)。

## 局内操作与进度同步

- [刷怪采集](FarmMode_20260927.md)说明游戏日边界、完成和恢复。
- [地图工具与手柄](MapTools_20260908.md)说明输入焦点和选点。[攻略窗口](MarkerGuideWindow_20260908.md)说明任务目标、完成与跳过。
- [本地记录本](LocalAccounts_20260926.md)、[身份不一致](KuroSyncCredentialNaming_20260927.md)及[旧版进度恢复](LegacyDataRecovery_20260927.md)分别说明绑定、改绑和历史数据导入。

## 程序与地图更新

[资源安装与移除](../ResourceUpdates.md)按地区和快照验证。[程序分片](../architecture/ProgramShardIncrementalPlan.md)按文件集合验证。检查失败时先判断故障发生在选择文件、下载、校验、组装还是启用阶段。

返回[开发文档](../README.md)。
