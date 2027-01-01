# 构建地图地区包

地区包让程序能从截图中识别一块地图。上游点位表提供宝箱和材料的位置，瓦片提供街道、海岸和建筑图案。两种数据需要落在同一坐标平面。

## 地区包的组成

| 文件 | 作用 |
|---|---|
| `manifest.json` | 包的身份、来源和参考图验证信息 |
| `features.imf` | 由地表与楼层图像提取的特征，供几何匹配使用 |
| `visual-index.imx` | 从当前画面检索可能匹配的瓦片，使用共享词汇表 |
| `layered-floors/floor-index.json` | 有楼层的地区用它标明哪些特征属于各层 |

[地区注册表](../../map-regions/regions.json)描述应该怎样划分地图。[包注册表](../../Assets/FeaturesDatas/kuro-tile-packs.json)决定构建和装载使用哪些包。运行中的程序还受实际资源快照和场景开放状态限制。

## 重建一个已有地区

在仓库根目录加载 `. .\scripts\Enter-DevEnvironment.ps1`。重建前核对所选地区、地表与图层的来源版本，以及本地归档是否覆盖需要的格子。缺少归档时先确认需要补齐哪些文件。

1. 使用[注册表检查](../../scripts/Test-MapRegionRegistry.ps1)确认点位归属和瓦片范围。不确定地区编号时查[地区对照表](../../map-regions/README.md)。
2. 使用[地区重建脚本](../../scripts/Invoke-MapRegionRebuild.ps1)，先看它列出的地区、场景、瓦片范围和跳过项。默认只检查计划，显式加 `-Apply` 才会生成包。已有地区可以用 `-UseShippedReference` 复用同一地区的锚点和参考图。
3. 有楼层时，使用[分层构建脚本](../../scripts/Invoke-LayeredMapRollout.ps1)生成合成图像和索引。逐个 `frame` 读取图层清单里的 `resourceVersion`，与该平面的地表版本配对。不同平面可以存放在不同代次目录。关联瓦片时先把坐标解析为整数，避免 `0_0.png` 和 `-0_0.png` 拼写不同导致漏层。
4. 检查输出包，再对同一批真实截图重跑定位。比较正确场景、几何匹配数量和最终位置。仅成功解析索引不足以证明能定位。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Test-MapRegionRegistry.ps1
.\scripts\Invoke-MapRegionRebuild.ps1 -RegionId lowervault -UseShippedReference
```

上面两步只检查注册表和计划。检查输出的 `frame`、范围、素材代次和跳过项。出现代次替换警告时，先核对 `tiles.manifest.json` 里记录的逐文件比对依据。

下层金库有分层地图。下面的构建示例假设本机已有与地表匹配的图层归档，用 `-RebuildLayers` 一并重建各层合成图。已有经过核对的同代合成图时可以复用。若没有合成图，也没有要求重建，脚本可能只生成地表内容。

```powershell
.\scripts\Invoke-MapRegionRebuild.ps1 -RegionId lowervault -UseShippedReference -RebuildLayers -Apply
.\scripts\Test-KuroMapFeaturePack.ps1 -PackRoot .\out\map-regions\packs\lowervault
```

验证时换成当次生成的目录，默认是 `out/map-regions/packs/<地区编号>`。核对清单、参考图和 `layeredFloors`。例如仓库中的下层金库包包含 10 个楼层条目。改动前后数量不同时，逐层检查变化。若只运行了计划检查，目录里看到的可能还是上次的文件。

## 新增独立场景

| 阶段 | 操作 | 进入下一步的依据 |
|---|---|---|
| 地区身份 | [同步点位](KuroMapDataSource.md)，在[场景定义](../../IMao-Core/src/Coordinate/CoordinateStruct.h)登记独立平面，设置 `requiresGameValidation` | 注册表已能定位到要测量的候选范围 |
| 覆盖范围 | 用[瓦片测量脚本](../../scripts/Get-MapTileFootprint.ps1)确认有内容的格子，归档并重新生成注册表 | 有明确的版次和实测覆盖，能先做离线包 |
| 坐标与参考图 | [四点校准](KuroSceneCalibrationSamples.md)，记录锚点和参考图，重新生成包 | 正确场景、参考图验证通过，误差符合限制 |
| 楼层 | 按需[归档图层](../../scripts/Get-MapLayerArchive.ps1)并构建分层索引 | 地表和内部楼层都有能够区分的证据 |
| 开放 | 区分本地采集试用与[完整实机验收](KuroSceneCalibrationSamples.md)，复核批准范围 | 实际资源、场景批准和包注册表相互一致 |

## 单包工具

单独调用[单包脚本](../../scripts/Sync-KuroMapFeaturePack.ps1)时必须指定场景、地图编号、校准值和实测锚点。以下为参数模板，尖括号内替换为本次数据。试验时指定新的 `-OutputRoot`。省略这个参数再执行 `-Apply`，默认会写入仓库的 `Assets/FeaturesDatas/KuroTilePacks/`。

```powershell
.\scripts\Sync-KuroMapFeaturePack.ps1 -Apply -OutputRoot .\out\single-pack-trial `
    -PackId lowervault -Scene LowerVault -State 902 `
    -TileArchive .\map-regions\tiles\<本地瓦片代次> `
  -AnchorWorldX <锚点游戏X> -AnchorWorldY <锚点游戏Y> `
  -TransformOriginX <校准原点X> -TransformOriginY <校准原点Y> -TransformScale <校准缩放> `
  -ReferencePath <正常游戏小地图截图>
```

`-TileArchive` 指向本机已归档的那一代瓦片，省略后脚本会访问上游。这个模板只构建锚点附近的样本。要覆盖完整地区以及各楼层，按前面的地区重建步骤操作。

新包复用同一份视觉词汇表。旧基础图库的构建命令不适合直接重建区域索引。详见[视觉定位](../architecture/VisualLocalization_zh-Hans.md)和[资源打包](../ResourceUpdates.md)。

## 跨版本检查

独立场景的瓦片、变换和参考图按场景隔离。核对新包要求的最低程序版本，并在不兼容版本上确认旧程序不会装载该包。重装、撤回和文件占用时的检查见[地区包加载与验证](../MapRegionRefactor-Handoff.md)。
