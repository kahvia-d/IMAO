# Windows 开发环境与构建

IMao 的桌面界面使用 C# 和 WinUI 3，地图识别与叠加绘制使用 C++。完整的开发环境要同时支持 MSBuild、CMake 和 .NET。本文以 Windows x64 和 PowerShell 7 为例。

## 环境准备

| 依赖 | 用途与版本来源 |
|---|---|
| Visual Studio 2022 Build Tools | 安装桌面 C++ 工具和 CMake 工具，使用 MSVC x64 编译器 |
| Windows SDK | 工程基线为 10.0.26100.0 |
| .NET SDK | 按 [global.json](../../global.json) 选择 SDK，仓库支持本地工具目录 |
| OpenCV 与 opencv_contrib | 4.11.0。定位使用 SURF，需要启用 `OPENCV_ENABLE_NONFREE` |
| Paddle Inference | 3.0.0 Windows x64 CPU 版，部分构建与兼容工具仍依赖它 |
| SDL、模型和运行库 | 使用[依赖锁](../../.github/dependencies.lock.json)和仓库指定的构建输入，确认 Git LFS 大文件已经取回 |

依赖默认布局如下。已有本地依赖时可以复用，OpenCV 的构建输出目录应能找到 `OpenCVConfig.cmake`。

```text
third_party/
  paddle-inference-3.0.0/       # Paddle 解压根目录（含 paddle/ 与 third_party/）
  src/opencv-4.11.0/
  src/opencv_contrib-4.11.0/
  build/opencv-4.11.0/          # OpenCV 的 CMake 输出，含 OpenCVConfig.cmake
tools/dotnet-sdk-8.0.424/dotnet.exe  # 可选：仓库内的 .NET 8 SDK
```

## 第一次构建

所有命令从仓库根目录运行。每次开启新的 PowerShell 会话，先执行第一行。[开发环境脚本](../../scripts/Enter-DevEnvironment.ps1)只设置当前进程的变量，选择 SDK 并将 NuGet 缓存指向仓库。不同启动方式下的包缓存差异会影响桥接程序的发布。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Test-BuildPrerequisites.ps1
.\scripts\Build-IMao.ps1
```

检查依赖失败时，根据缺项补齐组件后再构建。若首次准备 OpenCV，先将两个 4.11.0 源码目录放在依赖布局所示位置，运行 `.\scripts\Build-OpenCV.ps1`，再重新检查依赖。切换 MSVC 或 SDK 后如需重新配置，可使用 `.\scripts\Build-IMao.ps1 -FreshConfigure`。

## 构建结果

| 目录 | 内容 |
|---|---|
| `out/build/windows-x64-release` | 原生工程的 CMake 构建目录，供增量编译和 CTest 使用 |
| `x64/Release` | 桌面程序、核心进程和暂存资源。资源自检针对这次构建产物 |
| `out/map-test` | 独立的实机测试客户端。刷新前确认来源分支和提交 |

界面修改需要实际编译 WinUI 项目。托管逻辑测试无法检查 XAML 编译或窗口资源。涉及 XAML 的交付包要用自包含发布生成配套 `resources.pri`。

## 测试树和玩家数据隔离

日常开发从 `develop` 开始，专项分支验证后再集成。常用测试客户端使用 `develop` 的构建。单独实验使用独立目录，避免覆盖常用客户端。

1. 刷新前完全退出测试客户端，包括托盘实例。确认测试树的来源、隔离标记和资源选择状态。
2. 按用途使用[测试树刷新脚本](../../scripts/Refresh-MapTestBinaries.ps1)或[独立测试树脚本](../../scripts/New-NoBaselineMapTestTree.ps1)。程序、运行库、资源索引和 `resources.pri` 需要来自一致的交付内容。
3. 核对整树比较结果 `differing=0`，再重新启动。检查实际装载的场景和快照，尤其是修改过地区开关的情况。

程序目录隔离不等同于用户状态隔离。测试树的地区选择、下载和资源激活应落在自己的 `.maptest-state/ResourceUpdates` 范围内。不要在玩家安装中进行试验。清理测试树时先辨认目录联接，不能对联接目标递归删除。

### 未开放地区的试验树

试用新地区时，用[建树脚本](../../scripts/New-MapTestTree.ps1)的 `-PackRegionId` 指定地区，另选独立的 `-RunRoot` 并加 `-IsolateTrialState`。如需 `-ApproveScene`，该开关必须与隔离选项一起使用，批准只落在试验树里。试用结果不能替代[正式场景验收](KuroSceneCalibrationSamples.md)。

| 试验树里的文件 | 为什么需要独立副本 |
|---|---|
| `Assets/Updates/bundled-snapshot.json` | 决定快照模式加载哪些包。普通构建可能还不包含正在试验的地区 |
| `Assets/KuroMap/scene-validation.json` | 记录场景批准。下次构建可能把试用标记改回去 |

`-IsolateTrialState` 会复制这两个文件所在的资源目录，防止构建通过目录联接覆盖它们。`.maptest-state` 另外负责用户选择和下载状态。若重新构建后一直显示“正在恢复定位”，先比对包目录、快照中的包清单和批准范围，再排查识别算法。

后续见[测试方法](Testing.md)和[正式发布](../CloudRelease.md)。
