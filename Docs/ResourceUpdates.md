# 地图资源的打包、选择与更新

在 IMao 的设置中可以选择地图地区、检查新资源或导入离线包。按界面提示重启后生效。切换程序版本和回退地图是两项独立操作，个人进度与路线会保留。安装步骤见[玩家指南](https://kahvia-d.github.io/IMAO-Docs/start/install/)。

## 一次点位更新会改变什么

假设某个宝箱的位置有误，只改了点位坐标。构建后，点位数据包的内容和版本会变化，原有图标和各地区的地图特征仍可使用。客户端应能复用这些文件。若它提示重新下载所有地区，首先比较内置快照与线上清单里同一个包的版本。

资源更新涉及三个不同对象。

| 对象 | 作用 | 例子 |
|---|---|---|
| 包 | 可以独立比较内容的文件集合 | 点位数据、图标、某个地区的瓦片特征 |
| 快照 | 一次启动共同使用的包、文件根目录和兼容信息 | 随程序提供的内置快照，或已安装的外部快照 |
| 发布清单 | 描述可下载的版本、文件摘要与兼容条件 | [稳定渠道清单](../updates/stable.json) |

## 从源数据到内置快照

### 资源组成

| 内容 | 主要输入 | 构建时的用途 |
|---|---|---|
| 基础资源 | 随程序交付的基础特征与索引 | 由 [Version.props](../Version.props) 的 `IMaoBaselineId` 标识兼容基础 |
| `map-data` | [库街区数据](../Assets/KuroMap)、场景与校准、运行时点位及本地攻略 | 存放类别、点位、场景准入等信息，运行时通过 `mapDataRoot` 找到 |
| `map-icons` | `icon-manifest.json` 和图标文件 | 经 `mapIconRoot` 加载。点位文本变化时无需连带更新图标 |
| `tile` | [瓦片包注册表](../Assets/FeaturesDatas/kuro-tile-packs.json) 和各包的清单、特征文件 | 按地区启用定位能力，可选择安装 |
| `candidate` | 已登记的候选包及其参考图 | 兼容候选定位资料，只有注册表列出实际包时才需处理 |

日常新增或修正点位从[数据同步](guides/KuroMapDataSource.md)开始。增加地区还需核对[区域归属](../map-regions/README.md)、[地图标定](guides/KuroSceneCalibrationSamples.md)和[瓦片特征](guides/KuroTileFeaturePacks.md)。仅向目录复制文件不会让地区自动开放。

### 哪些包能进入运行时

1. 登记的瓦片包应有 `manifest.json`，且 `referenceVerification.passed` 为真。核对二进制特征的来源、关键点数和内容摘要。
2. 需要实机验证的场景还要检查 [scene-validation.json](../Assets/KuroMap/scene-validation.json) 的批准记录。参考图匹配通过与游戏中实际定位通过是两项检查。
3. 打包时使用真实文件。对外发布的区域包目录不得是联接。快照内引用的每一项都必须能被本次核心加载，一个无效包就可能令整份快照失效。

WinUI 构建或发布时自动运行 [Stage-UpdateResources.ps1](../scripts/Stage-UpdateResources.ps1)。检查输出目录中的下列文件。

| 产物 | 检查项 |
|---|---|
| `build-info.json` | 程序版本、基础资源 ID、源码提交、工作区状态和源码树摘要 |
| `Assets/Updates/bundled-snapshot.json` | 内置快照的包 ID、版本、类型与相对目录 |
| `Assets/KuroMap/runtime/` | 本次构建实际提供的场景点位 |
| `Assets/KuroMapIcons/` | 图标清单与文件是否配套 |

### 包版本怎么确定

以包 ID 在上一份 `updates/stable.json` 中查找同名包，比较逐文件内容。暂存脚本可通过 `-PreviousCatalog` 指定比较基准。

| 与上次发布相比 | 本次内置包的版本 |
|---|---|
| 文件集合与内容完全相同 | 沿用原包版本 |
| 新增包，或任一文件发生变化 | 使用本次程序版本 |

发布清单与内置快照必须给同一内容分配相同版本。程序版本升高时，未变化的地图包仍可能沿用几个月前的版本。基础 IMF、IMX 等格式发生不兼容变化时，同时调整基础资源 ID 和程序版本。

## 启动时怎样确定启用的地区

[ResourceSnapshotService](../IMao-WinUI.Core/Updates/ResourceSnapshotService.cs)分两步决定加载什么。清单用包 ID、版本和内容摘要说明需要哪一份资源。包实际放在哪里取决于这台机器的磁盘，不能永久信任快照里记下的旧目录。

| 读取位置 | 回答的问题 |
|---|---|
| `AvailablePackages()` | 设置页可以展示哪些项目，包括已取消的可选地区 |
| `Current` | 当前资源组合来自哪份快照 |
| `CurrentRuntimeSnapshot` | 应用地区选择以后，哪些包实际交给核心 |
| `CurrentPath` | 启动核心时 `--resource-snapshot` 指向的描述文件 |

**先找文件。** `Rebind` 每次读取时先找更新目录下对应 ID 和版本的下载副本，再查身份匹配、目录仍在的内置包。两处都找不到时保留原记录交给后续检查。比如删除一个内置地区后重新下载，目录已经变了，包的身份可以不变。

**再应用选择。** `ApplySelection` 排除已取消或目录不存在的可选包。缺包仍可在设置页列出，不能传给[核心](../IMao-Core/src/Runtime/ResourceSnapshotContext.cpp)，否则一个缺失地区就可能影响整组加载。必需包不能这样跳过。启动后核对桌面端和核心的快照 ID。

### 兼容性和回退

- 内置快照使用 `formatVersion=1`。安装的外部快照使用 v2，带有 `minAppVersion` 与 `maxAppVersion`。
- 每次启动和程序回退时都重新检查允许的程序范围与基础资源 ID。早期缺少程序范围的外部 v1 快照无法按 v2 使用，需恢复兼容的内置资源，再导入匹配的离线包。
- 地图资源回退只改变资源组合。程序本身无法启动时，按[程序更新](ProgramUpdates.md)检查启动器状态。

## 本地验证

以下命令在仓库根目录的 PowerShell 7 中执行。先按[开发环境与构建](guides/Build_zh-Hans.md)准备独立的测试树。需要验证真实加载时，确认指定目录内有本次构建的 `IMao-CoreHost.exe` 和配套资源。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Test-ResourceUpdates.ps1 -StagedTree .\out\map-test
.\scripts\Test-ResourcePackagePicker.ps1
```

[资源测试](../scripts/Test-ResourceUpdates.ps1)先运行模拟场景，再尝试从指定测试树验证原生加载。如果输出 `Skipping native region selection check`，说明这次没有验证真实核心。[选择器测试](../scripts/Test-ResourcePackagePicker.ps1)单独检查本地文件选择环节。

### 资源选择回归

| 场景 | 观察结果 |
|---|---|
| 首次启动 | 随程序交付的资源正确识别，未额外下载内容相同的包 |
| 逐步取消可选地区并重启 | 设置中仍能选回这些地区。全部取消时，运行快照可没有可选地区，必需包仍须可用 |
| 删除内置副本后重新启用 | 缺失时不交给核心。补齐并验证后从下载目录加载，重启仍显示已安装，不重复下载 |
| 选择损坏或不兼容的离线包 | 明确报告原因，保持原有可用组合 |
| 更新后回退程序 | 重新判断快照兼容性，核对核心加载结果和个人进度 |
| 测试树切换地区 | 选择和下载状态留在测试实例的 `.maptest-state/ResourceUpdates` 范围内 |

### 离线资源与程序分片

离线资源集合用于导入地图，拒绝程序文件和脚本。程序分片用于装配完整程序。新增暂存文件时先在 [ShardMap.cs](../tools/UpdatePublisher/ShardMap.cs) 中核对归类，再用 `shard-map` 检查真实暂存目录。操作和验收标准见[程序打包](ProgramUpdates.md#打包边界)。

本地检查发布候选时，使用新的证据目录。以下命令验证暂存过程和分片绑定，不会执行生产发布。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Test-ResourceUpdateStaging.ps1 -OutputRoot out/check-resource-staging
.\scripts\Test-ProgramShardReleaseAssets.ps1 -OutputRoot out/check-program-shards
```

若已有准备好的发布目录，可向[分片验收脚本](../scripts/Test-ProgramShardReleaseAssets.ps1)传 `-RealPreparedRoot` 验证实际附件。再次运行使用不同输出目录，便于核对各次报告。

## 发布前核对

[正式发布流程](CloudRelease.md)从指定提交构建程序。准备发布时读取构建好的应用目录，不会重新抓取库街区数据，也不会自动批准新场景。

1. 比较上次稳定清单和目标快照，确认变化的包与本次修改范围相符。
2. 检查构建来源、程序范围、基础资源 ID 和内置包版本，核对实机验证结果。
3. 核对首装 ZIP、分片重组报告和附件摘要。公开检查失败时保持稳定清单不变。

### 公告与附件

[CloudReleaseNotes.md](CloudReleaseNotes.md) 的整个文件会成为本次公告。每次替换全文，标题版本与程序一致。正文用第三人称，只写玩家能看到的变化、影响范围和必要操作，不写内部机制和排查过程。

上传前仍检查同版本包内容身份、基础资源兼容、逐片长度/哈希及描述符绑定。已发布同名附件不同字节会拒绝覆盖；不能给 immutable Release 补写缺少附件。`-ProgramZip` 对应整包程序清单，与分片互斥；分片的完整安装 ZIP 使用 `-ManualInstallZip`，除同名 `.report.json` 外还必须在双签名批准的附件清单中，缺省时仅自动选取其中唯一获准安装包。

发布中断时沿用原事务的请求、响应与已核准文件，处理方式见[恢复步骤](CloudRelease.md#中断后从哪里继续)。
