# 回放坐标识别结果

坐标识别先从游戏画面裁出文字区域，读出带符号的坐标，再由[位置确认逻辑](../architecture/CoordinateHandoff.md)决定是否采用。排查一次定位错误时，先看原始裁图，再看文字读数，最后看程序实际采用的位置。

## 复测当前工程的坐标识别器

[识别器](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.cpp)使用内置的 Spread14 模型定位字符，按字距分开坐标和后缀。详见[坐标分轴解码](../architecture/CoordinateFields.md)。每次初始化还会加载一个 CTC 模型，按需复核。先核对 [构建检查](../../scripts/Test-BuildPrerequisites.ps1)要求的 `Assets/models/coordinate-ctc/` 目录。

| 文件 | 用处 |
|---|---|
| `coord_ctc_v1.onnx` | 标准复核模型 |
| `coord_ctc_v2.onnx` | 启动进程时 `IMAO_OCR_PROFILE=cloud` 选用的复核模型 |
| `onnxruntime.dll` | 两个模型共用的 CPU 推理库 |

### 用一张图检查回放工具

在仓库根目录用 PowerShell 7 操作。需要已有的 Release 版 `IMaoCoordinateRegression.exe` 和[黑海岸测试截图](../../Tests/MapUi/black-shores-gameplay.png)。示例创建一份只含一帧的清单，将两次回放写入不同文件。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$root = (Get-Location).Path
$run = New-Item -ItemType Directory -Path (Join-Path $root ("out/ctc-" + [guid]::NewGuid().ToString("N")))
$manifest = Join-Path $run.FullName 'frames.json'
'{"samples":[{"id":"black-shores","image":"Tests/MapUi/black-shores-gameplay.png"}]}' |
    Set-Content -LiteralPath $manifest -Encoding utf8NoBOM
$replay = Join-Path $root 'x64/Release/IMaoCoordinateRegression.exe'
& $replay --ctc-full $root $manifest (Join-Path $run.FullName 'full.json')
& $replay --ctc-hud $root $manifest (Join-Path $run.FullName 'hud.json')
& $replay --check-ctc-worker $root Tests/MapUi/black-shores-gameplay.png
```

`--ctc-full` 从完整画面裁出坐标，`--ctc-hud` 按局部采集路径取图。两份报告的 `summary.count` 都应为 1。按 `samples[].id` 找到同一帧，比较 `selected` 中的读数。最后一条命令单独检查后台识别线程，包括停止和重启。任一步返回非零退出码时先看该步报错。

### 核对同帧诊断

在清单最外层设置 `"includeDetections": true`。兼容命令名中的 `ctc` 现在运行完整识别流程。以每帧的 `selected` 为准，结合 `detection` 看拒读原因。

- `modelSha256` 记录内置模型摘要。`profile` 指明 CTC 复核配置，`verifier` 为 `none` 时没有调用复核模型。
- `origin`、`pitch` 和 `residual` 以归一化条带的像素为单位，分别表示拟合原点、字距与最大偏差。拟合前拒读的帧没有有效的几何量。
- `xyConflict` 和 `zConflict` 反映重影证据，`weakXY` 和 `weakZ` 标记笔画不清。`reason` 记录解码或复核结论，`mirrorBlocked` 另记镜像保护是否拦截。
- `maskedColumns` 记录 CTC 复核时遮去的右侧列数。`retryCount` 记录重试次数，`confirmedView` 为 `shift` 或 `sharpen` 时表示重采样或锐化后确认。
- `suffixGapCells` 是后缀间距，单位为字距。`heightWithheld` 为真时不能把缺失的 Z 当成零。

### 换成实测样本

用[同帧采集工具](../CoordinateSampleCapture_zh-Hans.md)保存原图。[回放清单](../../IMao-Core/tests/CtcReplay.h)支持 `samples` 或 `frames` 数组，每条记录需要 `id` 和相对仓库根目录的 `image`。只保存了局部画面时，还要提供它在客户区的位置 `sourceRect`（左、上、宽、高）和完整尺寸 `contentSize`（宽、高）。原图要包含所测模式需要的全部区域。

`accepted` 只统计返回了读数的帧。两条路径都漏掉同一个负号时，报告仍可能一致。评估准确率时要逐帧对照人工标签，另记所选模型、分辨率、耗时和没有返回读数的帧。参数见[原生回放入口](../../IMao-Core/tools/CoordinateRegression/main.cpp)。

## 判读裁剪和负号错误

按帧 ID 将原图、文字区域和读数对齐。先比较原图与局部裁图，确认首位、负号和最后一位都在边界内。再比较两条路径读出的字符串和人工核对的坐标。分辨率、界面缩放或裁剪区域发生变化时，分别记录结果。

一组样本至少包含正坐标、负坐标、淡负号、边缘数字和没有坐标的画面。若读数的绝对值正确，仍要核对符号。检查位置是否实际采用时，再查看[定位与读数的交接](../architecture/CoordinateHandoff.md)。

## 组织对照样本

1. 先按原始采集会话或录像划分训练、开发和独立验收材料，再派生裁剪和增强图。来自同一帧的多个变体留在同一组。
2. 原图人工核对坐标字符串，尤其是负号、首位和末位。小地图估计可以帮助发现矛盾，但精度不足以替代文字标签。
3. 已用于改标签、选模型或调参数的素材属于开发集。继续保留用于回归，另选未参与调参的会话验收。
4. 读数以带符号的整对 XY 为主指标，Z 单列。分别记录读对、返回错误结果、没有返回，以及无坐标画面的误报。模型拒识不能计入读对。
