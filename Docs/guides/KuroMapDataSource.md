# 更新库街区点位

普通点位更新调整已有场景的类别、坐标、图标和楼层信息，不改变场景的开放范围。需要新增坐标平面或定位图像时，使用[区域包流程](KuroTileFeaturePacks.md)。

## 数据来源与生成文件

[Sync-KuroMapData.ps1](../../scripts/Sync-KuroMapData.ps1)从库街区公开地图接口取得各地图的数据，保留原始归档并生成应用使用的文件。点位和地图定位特征分开发行。

| 数据 | 写入位置 | 负责生成的脚本 |
|---|---|---|
| 原始地图数据、分类和图标 | [Assets/KuroMap](../../Assets/KuroMap) | `Sync-KuroMapData.ps1` |
| 大世界、泰缇斯、隐海试验场、阿维纽林、拉海洛 | [IMao-Core/src/Resource](../../IMao-Core/src/Resource) 中的 `itemsData_*.json` | `Sync-KuroMapData.ps1` |
| 下层金库、黯原、时隙废都、梦枢天罗 | [Assets/KuroMap/runtime](../../Assets/KuroMap/runtime) 中的 `itemsData_*.json` | [Publish-KuroMapNewStates.ps1](../../scripts/Publish-KuroMapNewStates.ps1) |
| 本机游戏场景实体的高度及精确位置 | [MarkerElevation.inc](../../IMao-Core/src/Runtime/MarkerElevation.inc)、[AnchorPositions.inc](../../IMao-Core/src/Runtime/AnchorPositions.inc) | `Sync-KuroMapData.ps1 -Apply` 调用[高度生成工具](../../tools/MarkerElevation/refresh.py) |

名称带 `Publish` 的这个脚本只从本地归档生成场景文件，不向线上发布。

[分类合并脚本](../../scripts/KuroMapPointCatalog.ps1)汇总所有场景的分类目录，用点位类型 ID 关联名称、图标和分类。角色、武器快捷筛选及声骸套装的编号可能与点位类型重复。原始点位文件按上游字节归档，运行时只从中取点位列表和身份信息，类型名称与图标取自分类目录。

## 1. 检查上游差异

在仓库根目录运行。检查模式会访问上游，下载到临时目录，不改写仓库。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Sync-KuroMapData.ps1 -Check
```

对照区域、类别和点位数量。抽查同一个 `stateId + pointId` 的坐标、类别、`floorId`、`level` 和图标。大范围删除或类别整体改名时，先确认上游返回完整。已有点位的身份约定见[点位模型](../architecture/Markers.md)。

## 2. 写入点位数据

上游资源版本号相同也可能有点位变化。写入前核对大世界点位文件的 SHA-256 和点数，按[已确认的快照](../../scripts/KuroMapSnapshotBaselines.ps1)区分同一版本下的不同数据，保留旧快照的校验记录。

确认差异后执行以下命令，再检查实际写入的结果。两次请求之间上游数据可能变化。写入需要 Python 3.10 或更高版本，以及本机游戏的 `Client` 目录。游戏安装在其他位置时，通过 `-GameClient` 或环境变量 `IMAO_GAME_CLIENT` 指定该目录。

```powershell
.\scripts\Sync-KuroMapData.ps1 -Apply
.\scripts\Publish-KuroMapNewStates.ps1 -Check
```

如果后四个场景也有变化，先复核[已确认的场景基线](../../scripts/KuroMapSnapshotBaselines.ps1)。生成脚本遇到未确认的快照会停止。初次生成使用 `-Apply`。只有确定需要替换既有输出时才使用 `-Apply -ReplacePublished`。

## 3. 核对高度与空间锚点

`-Apply` 先用本次下载的所有场景和分类目录匹配本机基础包、当前补丁中可直接读取的场景位置。匹配成功并校验两张表后才写入点位。补丁中的同编号实体覆盖基础包记录，即使补丁记录缺少可用坐标也不沿用旧值。缺少游戏包或存在多个候选补丁时，先检查安装与版本。上游差异检查 `-Check` 和离线校验不需要安装游戏。

游戏补丁单独更新时，使用已有点位归档重新生成两张表，无需再次下载点位。

```powershell
.\scripts\Sync-KuroMapData.ps1 -ElevationsOnly
```

检查 `out/height-coverage/current/all-points-z.csv` 和[生成记录](../../tools/MarkerElevation/snapshot.json)。比较旧点高度的增加、删除、变化，并单独核对新增点。相同地图和类型在 2 米内双向唯一时优先匹配，再检查 10 米内双向唯一的候选。缺少显式 Z 或有多个可能对应关系时留空。分层编号不能充当高度。别名推断只提供近似高度，精确三维位置还要满足[空间锚点校验](../architecture/SpatialAnchors.md)。

「怪客悬赏令」（类型 `94`）与游戏内的「怪人通缉令碎片」已确认是同一物品。匹配时核对实体类型和完整场景名称，允许名称末尾带实例编号。2 米内双向唯一且通过高度校验的实体可用于精确锚点。仅名称片段相符或超过 2 米时仍按近似高度处理。

点位更新提交应包含变动的两张表和生成记录。原生程序编译时会嵌入两张表，更新后需要重新构建 CoreHost。仅分发地图资源不会更新程序内的高度。

## 4. 验证筛选与分发

```powershell
.\scripts\Test-KuroMapData.ps1
.\scripts\Test-KuroMapNewStates.ps1
python -B -m unittest discover -s tools/MarkerElevation
python tools/MarkerDetectability/generate.py --check
```

- 主筛选表 `filter-items.json` 中的类别直接进入筛选页。附加表 `new-state-filter-items.json` 依赖 `new-state-item-scenes.json` 和场景开放状态。脚本里的 `supported=false` 表示交给另一条生成流程处理。
- `Test-KuroMapData.ps1` 离线核对所有点位的匹配输入、匹配规则及两张表的摘要。点位数量相同或上游版本号相同也要核对。需要从原始场景独立复核 XYZ 时，可执行 `python -B tools/MarkerElevation/generate.py --check --anchor-client <Client目录>`。
- [查漏补缺](MarkerDetectabilityMaintenance.md)内的点位 ID 如果失效，先查上游是否改号或合并。附近另一个同类点不能直接替补。
- [资源暂存](../../scripts/Stage-UpdateResources.ps1)将图标整理到独立的资源包。更新源码后还要[重新构建](Build_zh-Hans.md)并核对被测目录的快照。新类别配旧图标时可能出现 `point category missing icon reference`。

用改动地区和一个未变地区分别验证类别筛选、图标显示和旧记录可读。新场景是否开放仍由[场景验收](KuroSceneCalibrationSamples.md)决定。

## 日常点位变更如何留证

提交说明记录来源版本、受影响地区、增删改数量、异常和抽查结果。逐点差异由 Git 保留。例如以下提交增加了梦枢天罗的 31 个点和 2 类物品，可以直接核对已有 243 个点是否被改写。

```powershell
git diff be67735^ be67735 -- Assets/KuroMap/runtime/itemsData_MengshuTianluo.json
```
