# IMao 开发文档

IMao 是《鸣潮》的桌面地图工具。它从游戏画面判断玩家或地图视口的位置，把库街区点位投影到大地图和小地图，并在本地保存探索进度与路线。

[系统架构](architecture/Overview.md)以一只宝箱为例，从点位数据讲到屏幕绘制和完成记录。第一次运行项目时，按[开发环境与构建](guides/Build_zh-Hans.md)准备 Windows x64 环境，再看[测试与回归](guides/Testing.md)。安装和使用说明见[玩家文档网站](https://kahvia-d.github.io/IMAO-Docs/)。

## 地图与定位

文档中的“地区”决定点位的地理归属，“场景”决定使用哪张地图和坐标变换，“楼层”决定同一位置的点位怎样显示。三者经常一起出现，判断依据各不相同。

| 主题 | 主要内容 |
|---|---|
| [地图地区与点位归属](../map-regions/README.md) | 地区分级、点位归属顺序、地区边界和地图包的覆盖范围 |
| [地图坐标与屏幕投影](architecture/Coordinates.md) | 游戏坐标、库街区数据、地图像素和窗口像素的换算 |
| [视觉定位](architecture/VisualLocalization_zh-Hans.md) | 从截图识别位置、跟踪移动、传送后重新搜索 |
| [HUD 坐标的字符定位与分轴解码](architecture/CoordinateFields.md) | 取图、位置拟合、日期分隔、可选高度与拒读条件 |
| [地形匹配与坐标读数](architecture/CoordinateHandoff.md) | 两种定位结果怎样接替，何时停止使用上一帧的位置 |
| [分层地图](architecture/LayeredMapOpenness_20260927.md) | 点位楼层、开放层与封闭层、跨层导航如何显示和判定完成 |
| [空间锚点与方向提示](architecture/SpatialAnchors.md) | 点位高度和精确三维位置的区别、锚点与箭头怎样切换 |

## 探索功能与玩家数据

| 主题 | 主要内容 |
|---|---|
| [点位、筛选与完成记录](architecture/Markers.md) | 地图编号、类别编号和点位 ID 分别用在哪里 |
| [路线规划与导航](architecture/Routes.md) | 自动规划、手绘保存条件、合集轮换、重排及导入导出 |
| [刷怪采集](research/FarmMode_20260927.md) | 每日进度、游戏日边界、自动完成和暂停恢复 |
| [局内工具与手柄](research/MapTools_20260908.md) | 窗口职责、输入焦点、选点与操作退出 |
| [攻略窗口](research/MarkerGuideWindow_20260908.md) | 内容来源、目标切换、完成和跳过的差别 |
| [本地记录本与库街区同步](research/LocalAccounts_20260926.md) | 存储范围、账号绑定、合并规则、云端撤回和换绑 |
| [旧版点位恢复](research/LegacyDataRecovery_20260927.md) | 哪些旧记录可以导入，怎样核验和恢复 |

## 地图数据维护

| 工作 | 操作与检查 |
|---|---|
| 游戏更新后核对点位 | 按[库街区数据同步](guides/KuroMapDataSource.md)比较增删、改类和坐标变化，再检查运行时数据 |
| 增加地区或独立地图 | 确认地区和场景，完成[坐标校准](guides/KuroSceneCalibrationSamples.md)，[构建地区包](guides/KuroTileFeaturePacks.md)并验证参考图和实机定位 |
| 维护查漏补缺 | [核对奖励、更新不可探测名录并生成运行清单](guides/MarkerDetectabilityMaintenance.md) |
| 调整坐标识别 | [采集同帧样本](CoordinateSampleCapture_zh-Hans.md)，[回放坐标识别结果](guides/CoordinateReplay.md)，检查裁剪、缩放与负号 |

## 诊断与验证

- [诊断采集与录像回放](MemoryDiagnostics.md)列出内存、启动会话、截图和录像各能回答哪些问题。
- [地图标记闪烁与错位](guides/MarkerFlickerDiagnosis.md)按受影响的范围，区分定位、筛选和绘制故障。
- [性能测量](guides/PerformanceValidation.md)说明怎样比较游戏帧率、采集耗时、内存和延迟。
- [待验证事项](OpenWork.md)单列仍需实机复核的问题、已知限制和反馈条件。

## 更新与发行

| 主题 | 内容 |
|---|---|
| [程序安装与更新](ProgramUpdates.md) | 启动器、分片组装、候选确认、回退与中英文资源 |
| [地图资源更新](ResourceUpdates.md) | 包版本、资源快照、地区选择、离线导入和兼容检查 |
| [正式发布](CloudRelease.md) | 构建来源、签名、审批与发布结果 |
| [本次发布公告](CloudReleaseNotes.md) | 发布流程直接读取的玩家正文 |
| [浏览器扩展发布](guides/KuroMapSyncStoreListing.md) | 渠道身份、权限和桌面桥接。公开页面包括[安装入口](KuroMapSyncInstall.md)和[隐私说明](KuroMapSyncPrivacy.md) |
| [WebDAV 同步协议](guides/KuroWebDavCredentialSync.md) | 多设备登录信息的文件格式和兼容约定 |

## 研究与历史资料

[研究索引](research/README.md)按主题列出可复现的检查、适用范围和历史更正。按旧文件名查资料时用[旧路径对照](guides/DocumentationPathMap.md)。完整版本历史见 [GitHub Releases](https://github.com/kahvia-d/IMAO/releases)。

<details>
<summary>浏览验证方法、旧版编译指南和发行存档</summary>

| 方向 | 历史资料 |
|---|---|
| 地图坐标、地区与楼层 | [地区包加载与验证](MapRegionRefactor-Handoff.md) · [场景校准](guides/KuroSceneCalibrationSamples.md) · [分层特征包](architecture/LayeredMapFeaturePackPlan.md) · [楼层显示规则](architecture/LayeredMapOpenness_20260927.md) |
| 定位与跨区恢复 | [定位与跟踪](architecture/VisualLocalization_zh-Hans.md) · [跨区域找回位置](research/MinimapRecoveryFix_20260907.md) |
| 坐标读数与模型 | [坐标样本评测](CoordinateOfflineEvaluation_zh-Hans.md) · [读数与定位的交接](architecture/CoordinateHandoff.md) |
| 采集、覆盖层与帧率 | [截图回读的成本](GameFrameDropAnalysis_20260917.md) · [覆盖层与游戏帧率](GameFrameCostAnalysis_20260918.md) · [性能验证](guides/PerformanceValidation.md) |
| 局内操作与进度同步 | [手柄操作](research/MapTools_20260908.md) · [浏览器扩展与桌面同步](archive/KuroProgressSyncPlan_20260916.md) · [已连接却无法同步](research/KuroSyncCredentialNaming_20260927.md) |
| 程序与地图更新 | [安装、移除与离线导入](ResourceUpdates.md) · [程序分片与验证](architecture/ProgramShardIncrementalPlan.md) · [Mirror 酱更新渠道](architecture/MirrorChyanIntegration.md) |
| 早期编译方式 | [中文](archive/Compile_zh-Hans.md) · [English](archive/Compile_en.md) |
| 早期发行附件 | [v1.0.2 清单](ReleaseAssets_v1.0.2.md) · [SHA-256](ReleaseAssets_v1.0.2.sha256) |
| 首次更新与进度同步 | [9.9.3 候选](releases/Release-2026.9.9.3.md) · [9.9.5 攻略快捷键](archive/Release-2026.9.9.5.md) · [9.17.1 同步](archive/Release-2026.9.17.1.md) · [扩展 0.1.1](archive/Release-KuroMapSync-0.1.1.md) |
| 发行说明中的更正与迁移 | [9.18.1 帧率结论更正](releases/Release-2026.9.18.1.md) · [9.27.2 镜像](releases/Release-2026.9.27.2.md) · [10.2.1 重新启用地区](releases/Release-2026.10.2.1.md) · [10.2.2 更新日志](releases/Release-2026.10.2.2.md) |

</details>

## 文档维护约定

长期有效的定义写在对应功能页。操作步骤归入维护指南。修改行为时同步修改原章节，新建文档时在本页登记。日常点位更新和一般缺陷修复用提交记录变更与测试。需要长期复核的实验按[研究资料留存方法](guides/ResearchArtifactRetention_zh-Hans.md)保存输入、结果和适用范围。
