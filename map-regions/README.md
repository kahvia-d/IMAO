# 地图地区与点位归属

《鸣潮》的大世界是一张连续地图，今州和拉古那共用这张地图的坐标。下层金库有自己的地图，即使它与拉古那使用了相同的地区编号，两者的坐标也不能直接比较。

IMao 用地区划分下载范围，用场景选择定位数据，用楼层描述同一位置的上下关系。三者分别解决不同的问题。

## 地图层级

| 概念 | 项目中的表示 | 例子 |
|---|---|---|
| 坐标平面 | `frame`，取自库街区顶层 `stateId` | 大世界是 8，梦枢天罗是 912 |
| 运行时场景 | `SceneDefinition` 中的 ID 和名称 | 大世界为 `1 / World`，梦枢天罗为 `9 / MengshuTianluo` |
| 地区 | `(frame, mapState)`，注册表记录对应的 `id` | 梦州为 `(8, 8)`，梦枢天罗为 `(912, 8)` |
| 子区域 | 上游区域层级及其坐标锚点 | 供大世界点位归属和首页统计使用 |
| 楼层 | 点位的 `floorId` 和 `level`，结合所属建筑解释 | 星炬学院多个楼层共享同一地区和场景 |

例如 `mapState=3` 同时出现在拉古那、下层金库、阿维纽林和隐海试验场。结合坐标平面才能分清这四个地区。一个地区只属于一个坐标平面。国家标签 `countryId` 保留数据来源信息，不能单独当作地区主键。完整对应关系见[地区注册表](regions.json)，原生场景编号见[场景定义](../IMao-Core/src/Coordinate/CoordinateStruct.h)。

## 点位归属算法

[注册表生成器](../scripts/New-MapRegionRegistry.ps1)按点位自己的 `stateId` 选择平面。独立小世界在各自平面内归属相应地区。对于大世界，生成器在所有二级区域锚点中寻找最近的一处，使用该锚点的 `mapState`。

首页统计同时使用二、三级区域锚点。两者都不预先按国家缩小范围。以 4.0 数据为例，19 个标为瑝珑的点按距离落在布法罗山脉，其中 18 个计入首页收集进度。比较两个数字前要选定相同的统计对象。

## 地区清单

下表对应 [regions.json](regions.json) 和各地区的包清单。`mapState` 是上游的地区编号，空值沿用上游定义。构建脚本的 `-RegionId` 接受地区 ID，资源快照用清单的 `packId` 标识具体的包。

| 地区 | 平面 | 地区编号 | 地区 ID | 资源包 ID |
|---|---:|---:|---|---|
| 今州 | 8 | 1 | `jinzhou` | `jinzhou-kurotiles` |
| 梦州 | 8 | 8 | `mengzhou` | `mengzhou-kurotiles` |
| 拉古那 | 8 | 3 | `laguna` | `laguna-kurotiles` |
| 七丘 | 8 | 4 | `qiqiu` | `qiqiu-kurotiles` |
| 冰原地表 | 8 | 6 | `roysurface` | `roysurface-kurotiles` |
| 布法罗山脉 | 8 | 9 | `buffalo` | `buffalo-kurotiles` |
| 黑海岸群岛 | 8 | 空 | `blackshores` | `blackshores-kurotiles` |
| 拉海洛 | 906 | 5 | `lahai` | `lahai-kurotiles` |
| 黯原 | 909 | 7 | `darkplain` | `darkplain-kurotiles` |
| 下层金库 | 902 | 3 | `lowervault` | `lowervault-kurotiles` |
| 阿维纽林 | 903 | 3 | `avinoleum` | `avinoleum-kurotiles` |
| 隐海试验场 | 905 | 3 | `fabricatorium` | `fabricatorium-kurotiles` |
| 泰缇斯之底 | 900 | 空 | `tethys` | `tethys-kurotiles` |
| 时隙废都 | 910 | 空 | `timeriftruins` | `timeriftruins-kurotiles` |
| 梦枢天罗 | 912 | 8 | `mengshutianluo` | `mengshutianluo-kurotiles` |

## 地区包的空间范围

一个地区的采集点决定了大致范围，玩家能站到的地方还包括点位稀少的海岸和边缘。初始窗口取点位横纵坐标的第 1 到第 99 百分位，再向四周各扩展两块瓦片。最终范围可以来自实测。具体来源查 `tileBounds.basis`。

瓦片范围和坐标校准分别需要证据。上游有时为无内容的格子返回透明图片。即使找齐有图的格子，也要用实机位置验证地图换算。[坐标系统](../Docs/architecture/Coordinates.md)给出两套换算的输入和单位。

| 证据 | 用途 |
|---|---|
| `footprints/` | 独立场景实际有图的格子及文件身份 |
| `origins/` | 用实测地点复核原点。至少四个样本按各自允许误差检查 |
| `anchors/` | 记录拍摄参考图时的真实站位，供参考图定位误差检查 |
| `tiles/world.manifest.json`、`layers/layers.manifest.json` | 记录地表和分层的来源版本。按平面核对同一批图像 |
| [区域包注册表](../Assets/FeaturesDatas/kuro-tile-packs.json) | 程序用于装载的区域包集合，与地区划分表分开维护 |

瓦片缓存、重建输出和本机截图有独立的保存范围。只拿到仓库中的文件清单时，还需要确认原始图像是否可用。

## 独立场景的回归边界

两个独立场景即使数值范围重叠也要分别匹配。局部跟踪使用已确认场景，丢失后重新检索已安装、可用且已开放的候选。多个场景同样可信时应拒绝本次结果。诊断模式能加载的未验证包不能直接加入生产快照。

新增地区的完整步骤见[制包指南](../Docs/guides/KuroTileFeaturePacks.md)。四点采样和开放条件见[场景校准](../Docs/guides/KuroSceneCalibrationSamples.md)。楼层显示规则见[分层地图](../Docs/architecture/LayeredMapOpenness_20260927.md)。
