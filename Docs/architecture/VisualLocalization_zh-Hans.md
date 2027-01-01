# 视觉定位

视觉定位把窗口截图中的地形与已安装地区的地图图像对应起来。大地图需要知道窗口正对地图的哪一块、放大了多少。小地图需要知道角色附近的地形对应哪个位置。两条路径共享地图特征，各自维护画面与定位状态。

## 从截图得到位置

| 阶段 | 小地图 | 大地图 |
|---|---|---|
| 判断画面 | 识别游戏界面和小地图有效区域 | 识别罗盘、控件和大地图状态，区分键鼠、手柄画面 |
| 提出候选 | 已定位时先在附近找，失锁后扩大检索 | 根据当前视口和候选窗口查找可见地图 |
| 检验匹配 | 检查特征是否能解释同一个几何变换 | 检查视口中心、缩放、场景和候选歧义 |
| 使用结果 | 更新角色位置，提供路线与周围点位的投影中心 | 更新大地图视口，处理拖动、缩放和选点 |

检索找到的候选只代表图案相似。几何验证还要看多个匹配点能否同时支持一个位置。支持同一变换的匹配点称为内点。海面、重复地形或跨场景歧义都可能导致本帧没有可用结果。

## 两条代码路径

- 小地图从 [MinimapPass::Run](../../IMao-Core/src/App/MinimapPass.cpp) 进入，分别处理[近处跟踪](../../IMao-Core/src/App/MinimapTracking.cpp)和[扩大搜索](../../IMao-Core/src/App/MinimapSearch.cpp)。[MinimapCommit](../../IMao-Core/src/App/MinimapCommit.cpp)负责几何检查、来源确认和位置提交。
- 大地图由 [MapUiStateController](../../IMao-Core/src/App/MapUiStateController.cpp) 判断当前界面。[MapViewportLocalizer](../../IMao-Core/src/App/MapViewportLocalizer.cpp)定位视口，[App](../../IMao-Core/src/App/App.cpp)提交与当前画面相符的结果。视口中心在拖动时会移动，不能当作人物实际位置。
- 游戏中的坐标数字是另一种观测。数字识别可以在满足条件时接替地形匹配，不能自行切换可信场景。详见[坐标读数与定位交接](CoordinateHandoff.md)。

## 全局检索与跨区恢复

传送后，原位置只适合解释传送前的画面。恢复搜索要给可用地区实际的检查机会。如果只看排序最前的几块地方，旧位置反复排在前面时，新地区可能一直得不到验证。

按[恢复调度](../../IMao-Core/src/App/MinimapRecoverySchedule.h)区分等待下一次搜索、执行搜索和确认新位置。使用同一段录像比较各阶段耗时，并记录最后搜索到哪些地区。以泰缇斯海面为例，有附近地图作参照时可以跟踪，单张小地图仍可能缺少足够证据。这两种情况应分别验收。

特征稀疏时，一张图的强候选仍需后续截图确认。分别验证没有近期位置、切图和已有可靠参考的情况。见[地形与读数的交接](CoordinateHandoff.md)及[跨区恢复回归](../research/MinimapRecoveryFix_20260907.md)。

## 共享词汇表与新区域包

建库时先把图案转成特征，再用共享词汇表把相似特征分组。每个地区包保存自己的特征文件和视觉索引，程序只组合当前启用并且通过装载检查的地区。[RuntimeFeatureRepository](../../IMao-Core/src/Feature/RuntimeFeatureRepository.h)管理这些输入。

重建索引要复用基线里的 `Map_visual_vocabulary.imx`。即使重新训练使用同一个随机种子，也需要重新确认词表身份。新包加载成功后，还要在相同输入上比较匹配质量和位置。

## 如何比较定位结果

[全局定位器](../../IMao-Core/src/Coordinate/VisualLocalization/GlobalVisualLocalizer.cpp)使用 SURF 提取小地图特征。复测时固定画面、地图版本、有效参考位置和匹配条件，分别观察召回、几何验证与定位误差。没有有效真值的样本单列，不能据此比较漏检率。

梦州的早期候选特征包已经退役。旧测试若使用该包自身的参考图，只能说明对这组输入的匹配情况。现有地区包应使用独立的游戏截图复测，见[地区包加载与验证](../MapRegionRefactor-Handoff.md)。

## 离线验证

在仓库根目录对实际构建输出执行资源自检。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\x64\Release\IMao-CoreHost.exe --check-resources .\x64\Release\Assets
```

核对进程退出码为 0，`resourcesReady`、`visualReady`、`viewportReady` 均为真。随后按[录像回放](../MemoryDiagnostics.md)检查正确定位、拒绝错误候选和跨区恢复。自检不提供实机定位精度。
