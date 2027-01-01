# 独立场景的坐标校准

场景校准求出两项信息。游戏坐标的原点落在地图上的哪里，以及一个游戏单位对应多少地图像素。这一步需要四个不同位置，每个位置一张正常游戏截图和一张大地图截图。

在仓库根目录用 PowerShell 7 操作。以“下层金库”为例，采集与校准按场景名 `-Scene LowerVault` 查找样本，审批按地区编号 `-Region lowervault` 查找资源包。证据中的 `scene` 仍填 `LowerVault`，`state` 填地图编号 `902`。

## 采集四个位置

选取分布在地图各方向的地点，避免四个点都在一条道路上。每处停稳后采集，打开大地图前后保持人物位置不变。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Start-KuroCaptureAssistant.ps1 -Scene LowerVault -Sample 01
```

| 快捷键 | 保存内容 | 什么时候按 |
| --- | --- | --- |
| `Ctrl+Alt+F9` | `normal.png` | 正常游戏画面，小地图和位置数字清晰时。 |
| `Ctrl+Alt+F10` | `map.png` | 按 `M` 后，大地图玩家箭头清晰时。人物在两张图之间不要移动。 |
| `Ctrl+Alt+F11` | `move.mp4` | 开始/停止 15 FPS 无声录像；忘记停止时最多自动录制 `--max-seconds` 秒。 |

第二至第四处分别使用 `02`、`03`、`04`。助手将原始画面保存在本机 `out/kuro-captures/`。保留包含小地图、位置读数和大地图箭头的原始画面。单独录一段 5–10 秒正常移动，用于验证连续跟踪。

## 从两张图取数

每个样本包含 `game`、`map` 和 `capture`。`game` 取正常画面的平面坐标，保留负号。`capture` 使用可识别的文件名或相对路径。原始素材和本机绝对路径留在本地。`map` 取大地图中玩家所在位置对应的内部地图像素。

### 用大地图确定地图像素

用 [IMaoVisualRegression](../../IMao-Core/tools/VisualRegression) 对大地图截图做离线视口匹配。诊断包需明确列在本次回放使用的清单内，不要为测量临时开放生产场景。

匹配得到视口中心与裁剪区四角 `captureCorners`。如果开图时人物在窗口中心，采用视口中心。拖动过地图时按箭头相对中心的偏移修正。屏幕 Y 轴向下，地图 Y 轴向上。

```text
每地图像素的屏幕宽度 = 裁剪宽度 / (右下角地图 X − 左上角地图 X)
mapX = 中心地图 X + (箭头屏幕 X − 窗口中心 X) / 每地图像素的屏幕宽度
mapY = 中心地图 Y − (箭头屏幕 Y − 窗口中心 Y) / 每地图像素的屏幕宽度
```

梦枢天罗的一组样本中，直接使用居中视口的最大误差为 0.534 像素，使用箭头着色像素的重心则为 2.247 像素。箭头图案的视觉中心会偏离实际锚点。该对照适用于确认人物居中的截图。

## 解算和写入

样本文件使用以下结构。零值仅表示字段位置，必须换成四组实际读数。

```json
{
  "formatVersion": 1,
  "scene": "LowerVault",
  "state": 902,
  "samples": [
    { "game": { "x": 0, "y": 0 }, "map": { "x": 0, "y": 0 }, "capture": "samples/LowerVault/01" },
    { "game": { "x": 0, "y": 0 }, "map": { "x": 0, "y": 0 }, "capture": "samples/LowerVault/02" },
    { "game": { "x": 0, "y": 0 }, "map": { "x": 0, "y": 0 }, "capture": "samples/LowerVault/03" },
    { "game": { "x": 0, "y": 0 }, "map": { "x": 0, "y": 0 }, "capture": "samples/LowerVault/04" }
  ]
}
```

先用 `-Check` 查看四个样本的残差。最大误差超过 8 个内部地图像素时，复核读数、图像配对、箭头偏移和场景编号。确认结果后才使用 `-Apply` 写入[场景校准表](../../Assets/KuroMap/scene-calibrations.json)。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Set-KuroSceneCalibration.ps1 -Scene LowerVault -SamplesPath .\Assets\KuroMap\samples\LowerVault.json -Check
```

逐点核对残差和场景，确定要更新校准表后再写入。

```powershell
.\scripts\Set-KuroSceneCalibration.ps1 -Scene LowerVault -SamplesPath .\Assets\KuroMap\samples\LowerVault.json -Apply
```

## 参考图和场景批准

参考图验证使用拍摄那一刻人物实际所在的位置。把它记在 `map-regions/anchors/` 的观测文件里，再按[地区包构建流程](KuroTileFeaturePacks.md)重建。锚点不能用程序预测的坐标反过来填写。

### 先看批准范围

[批准表](../../Assets/KuroMap/scene-validation.json)里要同时看 `approved` 和 `validationScope`。写入校准结果只完成了坐标换算，不能证明移动时还能跟上，也不能证明标记画得准。

| 范围 | 证据能说明什么 |
|---|---|
| `local-capture-trial` | 用 `-LocalCaptureTrial` 核对四组原图、文件摘要和大小地图回放报告，供本地试用。连续移动和实机标记仍需验证 |
| `full-game-validation` | 四点校准、地区包、四项实机检查和 113 张回归通过了完整审批 |

### 正式验收要记录什么

[审批脚本](../../scripts/Approve-KuroSceneRelease.ps1)会读取仓库中 `Assets/FeaturesDatas/KuroTilePacks/<地区编号>` 下的包。先确认它和实测的是同一版。校准要有四组样本、结果通过且最大误差不超过 8 像素。包还要通过文件摘要、二进制特征和参考小地图的检查。

1. 在游戏中先确认小地图能够初次定位，再连续移动检查跟踪。分别打开大地图和小地图，核对相同目标在两张图上的标记。保存能看清移动过程和标记位置的画面。
2. 在同一组 **113 张**样本上比较基线与候选版本。最终接受数不能减少，误接受数不能增加，错场景和远距离误接受都必须为 0。缺图时记录缺口，不能把缺失项记成通过。
3. 把实测结果写入独立的证据文件。下面是待填写的结构。四项检查初始为 `false`，计数留空。逐项填入实测布尔值、整数和画面路径后再检查。脚本会把某些空值转换成零，仍需人工核对原报告。

```json
{
  "formatVersion": 1,
  "scene": "LowerVault",
  "state": 902,
  "calibrationPairCount": 4,
  "checks": {
    "minimapLocalization": false,
    "continuousTracking": false,
    "gameMapMarkers": false,
    "minimapMarkers": false
  },
  "visualRegression": {
    "sampleCount": null,
    "baselineFinalAccepted": null,
    "currentFinalAccepted": null,
    "baselineFalseAccepted": null,
    "currentFalseAccepted": null,
    "wrongSceneAccepted": null,
    "distantWrongAccepted": null
  },
  "captures": []
}
```

假设实测文件已经保存为 `out/scene-evidence/LowerVault.json`，先只检查证据。

```powershell
.\scripts\Approve-KuroSceneRelease.ps1 -Region lowervault -GameEvidencePath .\out\scene-evidence\LowerVault.json -Check
```

确认实测范围、文件和检查结果后，需要写入正式批准记录时才执行下面的命令。它会改动 `Assets/KuroMap/scene-validation.json`。写入后另查包注册表和实际加载结果。

```powershell
.\scripts\Approve-KuroSceneRelease.ps1 -Region lowervault -GameEvidencePath .\out\scene-evidence\LowerVault.json -Apply
```

## 合成检查通过但真实画面偏移

固定同一地点，分别验证原图、不同缩放比例和人物离开窗口中心后的结果。所有点等量偏移时复核原点，越远越偏时复核比例，仅小地图异常时单独检查场景的 `minimapScale`。每个场景单独验证比例，不能套用另一个场景的结果。校准所用四点与验收参考应分开。静态图验证位置和投影后，另测连续移动与跨区恢复。参见[坐标与投影](../architecture/Coordinates.md)及[地区包验证](KuroTileFeaturePacks.md)。
