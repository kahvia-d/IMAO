# 坐标识别样本采集工具

这个独立工具从同一帧游戏画面中截取坐标文字与小地图，供离线识别实验使用。采集时不会运行坐标识别，也不会改变游戏中的定位结果。

## 采集一次

建议第一次录制 3–5 分钟正常游玩。包括移动、传送、明亮的草地或雪地、战斗特效、打开地图和菜单。没有坐标的画面也要保留，它们用于检验误报。

1. 打开工具包内的 `Start-Capture.cmd`。启动后处于暂停状态。
2. 切回《鸣潮》，按 **Ctrl+Alt+F8** 开始自动采集。
3. 同一快捷键可暂停/继续；切到其他程序时也会停止采样，回到游戏后继续。
4. 按 **Ctrl+Alt+F7** 结束并保存索引；也可打开 `Stop-Capture.cmd` 正常结束。

默认每秒保存两对图片。从首次开始采集起，达到 10 分钟、1,200 对或 256 MiB 的 PNG 总量中的任一限制就会结束。暂停时间也计入时长。若剩余空间不足一对，两张图都不会写入。

## 会话文件

每次启动创建单独的 `coordinate-samples/session-<ID>/` 目录。启动窗口显示完整位置。

| 文件 | 内容 |
|---|---|
| `frame-000001.png` | 左下角坐标所在区域的原始图像 |
| `frame-000001.minimap.png` | 同一捕获帧的小地图区域 |
| `index.jsonl` | 两张图的对应关系、样本号、客户端尺寸和源帧时间 |
| `launcher-*.stderr.log` 与 `launcher-*.stdout.log` | 启动及采集诊断信息 |

地图和菜单打开时仍然按相同位置采集。不得用“能识别出坐标”作为样本入选条件，否则评测会漏掉识别失败的画面。

## 检查与回放

在仓库根目录选用可导入 `cv2` 和 `numpy` 的 Python 解释器，替换下面的会话目录和新的检查目录。检查器按索引核对成对图像和输入几何。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
python tools/coordinate-ocr/sessions.py <会话目录> --output <新的检查目录>
```

先抽看正常、特效和无坐标画面，再为实验冻结来源。标为 `fixture` 的模拟窗口会话不并入实机样本。样本分组和计分见随包的[离线评测说明](CoordinateOfflineEvaluation_zh-Hans.md)。当前识别器的回放步骤在源码仓库 `Docs/guides/CoordinateReplay.md`。

## 开发者构建独立工具包

在仓库根目录构建。下面用当前目录作为依赖根目录，输出到新的独立文件夹。构建使用 Visual Studio 的 C++ 工具链、CMake、Ninja 和本地 OpenCV 4.11.0。打包脚本单独构建采集程序，无需旧 Paddle 评测库或已发布的客户端，也无需刷新测试客户端。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$dataRoot = (Get-Location).Path
$tool = Join-Path $dataRoot ("out/coordinate-sample-" + (Get-Date -Format yyyyMMdd-HHmmss))
.\scripts\Package-CoordinateSampleCapture.ps1 -DependencyRoot $dataRoot -OutputDirectory $tool
```

检查 `package-manifest.json` 中的文件与 SHA-256。工具使用 OpenCV 和 VC 运行库，采集端无需 Python 或 .NET。窗口捕获入口要求 Windows 10 1903 或更高版本。[Microsoft CreateForWindow 文档](https://learn.microsoft.com/en-us/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow)。

在同一 PowerShell 会话启动和结束采集。两条命令分开使用，正常结束时会等待索引写入完成。

```powershell
.\scripts\Start-CoordinateSampleCapture.ps1 -ToolRoot $tool
# 采集完成后执行
.\scripts\Start-CoordinateSampleCapture.ps1 -ToolRoot $tool -Stop
```
