# 地图地区注册表

由 `scripts/New-MapRegionRegistry.ps1` 生成，数据源 `Assets/KuroMap`（Kuro resource version `3538E23D9AF44531BB17D2486E8DF487`）。

瓦片换算经过地面真值验证：15 个独立小世界子区域锚点（拉海洛 9、黯原 4、泰缇斯之底 1、梦枢天罗 1）全部落在其既有包的瓦片矩形内。

| 地区 | id | 类型 | frame | mapState | 子区域 | 点数 | 瓦片窗口 | 窗口格数 | 实际有图 | 置信度 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 今州 | `jinzhou` | overworld | 8 | 1 | 11 | 8763 | x -4..6, y -8..4 | 65 | 65 | validated |
| 梦州 | `mengzhou` | overworld | 8 | 8 | 4 | 1545 | x -12..-3, y -2..4 | 63 | 63 | validated |
| 拉古那 | `laguna` | overworld | 8 | 3 | 10 | 5619 | x 5..15, y -12..0 | 79 | 79 | validated |
| 七丘 | `qiqiu` | overworld | 8 | 4 | 2 | 1437 | x 12..17, y -16..-10 | 30 | 30 | validated |
| 冰原地表 | `roysurface` | overworld | 8 | 6 | 5 | 1531 | x -4..2, y 4..13 | 68 | 68 | validated |
| 布法罗山脉 | `buffalo` | overworld | 8 | 9 | 7 | 2753 | x 13..18, y 3..8 | 32 | 32 | validated |
| 黑海岸群岛 | `blackshores` | overworld | 8 |  | 1 | 353 | x 3..7, y -2..2 | 16 | 16 | validated |
| 拉海洛 | `lahai` | subworld | 906 | 5 | 9 | 2536 | x -7..4, y 3..13 | 132 | 110 | calibrated |
| 黯原 | `darkplain` | subworld | 909 | 7 | 4 | 706 | x -2..5, y -3..3 | 56 | 25 | calibrated |
| 下层金库 | `lowervault` | subworld | 902 | 3 | 1 | 238 | x 1..11, y -5..3 | 99 | 9 | calibrated |
| 阿维纽林 | `avinoleum` | subworld | 903 | 3 | 1 | 462 | x -3..16, y -15..4 | 400 | 36 | uncalibrated |
| 隐海试验场 | `fabricatorium` | subworld | 905 | 3 | 1 | 236 | x -5..7, y -4..4 | 117 | 84 | uncalibrated |
| 泰缇斯之底 | `tethys` | subworld | 900 |  | 1 | 415 | x -2..3, y -3..2 | 36 | 13 | calibrated |
| 时隙废都 | `timeriftruins` | subworld | 910 |  | 1 | 59 | x -2..3, y -2..3 | 36 | 4 | calibrated |
| 梦枢天罗 | `mengshutianluo` | subworld | 912 | 8 | 1 | 473 | x -2..3, y -2..3 | 36 | — | calibrated |

- 点位合计：**27126**（大世界 22001）
- 窗口格数合计：**1265**（点位推导的窗口含每侧 2 块覆盖边距，实测足迹的窗口不含边距）
- 实际有图瓦片共 **634** 张，覆盖 14 个地区。大世界按 `tiles/world.manifest.json` 统计，其他地区按 `tiles/tiles.manifest.json` 和 `footprints/` 统计。
- 相邻地区的窗口在 frame 8 上会交叠。估算下载量时按归档的唯一文件计数，排除上游缺失的格子。
- 触发 256 上限的地区：阿维纽林(400)

瓦片窗口由点位分位数推导后**每侧外扩 2 块**。分位数只保证覆盖收集品所在处，最小地图匹配必须在玩家能站到的任何位置工作，所以窗口是下界加上行走边距。

## 置信度

- `validated`：frame 8（大世界）。换算用 6 个既有包的锚点/矩形做过地面真值验证。
- `calibrated`：该 frame 有通过的四点校准。
- `footprint-measured`：窗口取**实测**的上游有图瓦片包围盒（`map-regions/footprints/<id>.json`）。窗口与原点无关，因此可信；但该 frame 的 raw→game 原点仍未证实，**打包可以，开放不行**。
- `uncalibrated`：无校准，窗口只是猜测，**不得据此发布资源包**。
- `blocked`：frame 原点仍是编译期占位值 `(0, 0)`。

### 窗口来自实测足迹的地区

无。

### 需要先补校准的地区

- 阿维纽林（`avinoleum`, frame 903）— 推导窗口 400 块，未经校准不可信
- 隐海试验场（`fabricatorium`, frame 905）— 推导窗口 117 块，未经校准不可信

### 被阻塞的地区

无。
