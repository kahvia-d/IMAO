# 测试与回归

一项改动通常有三个可以分别验证的结果。算法是否按规则计算，程序之间是否正确交换数据，以及真正的游戏窗口中是否出现预期效果。下面按改动选择测试范围。

## 仓库测试

在仓库根目录的 PowerShell 中执行。第一次运行先完成[开发环境配置](Build_zh-Hans.md)。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Test-Runtime.ps1 -OutputDirectory .\out\runtime-tests
```

[Test-Runtime.ps1](../../scripts/Test-Runtime.ps1)是综合回归入口。已有原生构建时，可以单独运行一组测试。下例从本次构建的 `CMakeCache.txt` 查找 CTest，即使终端无法直接识别 `ctest` 也能运行。若没有缓存文件，先按[构建指南](Build_zh-Hans.md)准备原生构建。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$build = 'out/build/windows-x64-release'
$entry = Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_CTEST_COMMAND:INTERNAL=(.+)$'
$ctestPath = $entry.Matches[0].Groups[1].Value
$savedPath = $env:Path
try {
    $runtimeDir = (Resolve-Path -LiteralPath '.\x64\Release').Path
    $env:Path = "$runtimeDir;$savedPath"
    & $ctestPath --test-dir $build -C Release -N
    & $ctestPath --test-dir $build -C Release -R 'Marker|Layered|RoutePlanning|HandDrawnRoute|StateVisibility' --output-on-failure --no-tests=error
} finally {
    $env:Path = $savedPath
}
```

`-N` 只列出已注册的测试。第二条 CTest 命令才运行筛选出来的项目。核对列表里有没有本次要测的功能。改了源码时先重新构建，直接运行 CTest 会使用磁盘上已有的程序。

| 改动 | 可自动验证的部分 | 需要单独观察的部分 |
|---|---|---|
| 点位、筛选与楼层 | [原生点位测试](../../IMao-Core/tests/MarkerTests.cpp)、[分层测试](../../IMao-Core/tests/LayeredMapTests.cpp) | 开放层、封闭层、共用地面和上下楼后的首次显示 |
| 定位或读数 | [交接测试](../../IMao-Core/tests/CoordinateHandoffTests.cpp)、[视觉回放](../../Tests/VisualLocalization) | 首次进入、跨区传送、失去焦点后重获位置 |
| 路线或工具台 | [路线服务](../../IMao-Core/tests/RoutePlanningServiceTests.cpp)、[手绘](../../IMao-Core/tests/HandDrawnRouteTests.cpp)、[控件选择](../../Tests/ManagedRuntime/GamepadNavigationListTests.cs) | [路线页与工具窗口](../../Tests/RoutePageRuntime/README.md)的相互更新、按键释放和取消 |
| WinUI、XAML 或托管代码 | 真实 WinUI 构建、[托管测试](../../Tests/ManagedRuntime) | [主窗口](../../Tests/MainWindowRuntime/README.md)、[位置恢复](../../Tests/WindowPlacementRuntime/README.md)及不同缩放比例 |
| 记录本或同步 | [多记录本](../../Tests/ManagedRuntime/LocalAccountCatalogTests.cs)与[同步](../../Tests/ManagedRuntime/KuroSyncTests.cs) | 预览期间换本、断网重试、重新打开程序 |
| 程序或地图更新 | [启动器](../../scripts/Test-ProgramUpdates.ps1)、[地图更新](../../scripts/Test-ResourceUpdates.ps1)、[文件选择](../../scripts/Test-ResourcePackagePicker.ps1) | 全新安装、旧版升级、启用失败、实际回退和进度保留 |

### 两类容易误读的测试结果

- **测试程序启动就退出**。`IMaoStateVisibilityTests` 位于原生构建目录，依赖的 `opencv_world4110.dll` 随桌面程序放在 `x64/Release`。遇到 `0xc0000135` 时，先核对该构建的运行库能否找到。上例临时把 Release 目录加入当前会话的搜索路径，结束后恢复。
- **路线算法通过了，怎样确认自动轮换**。`IMaoRoutePlanningTests` 和 `IMaoHandDrawnRouteTests` 覆盖规划与手绘模型。另有[路线服务测试](../../IMao-Core/tests/RoutePlanningServiceTests.cpp)，`Test-Runtime.ps1` 只在其独立程序已存在时才运行。单测轮换用 `order-rotation`，单测编辑用 `hand-editing`。每次指定新的测试目录，程序启动时会清理该目录里的 `SavedRoutes`。

## 图像与窗口测试

离线录像适合在相同输入上比较改动前后。首帧时间、游戏前台、输入穿透、实际帧率和显卡驱动差异要在真实窗口中测。缺少样本文件时记录缺项，不能将跳过当成通过。

例如修复一处楼层误判，至少保留一张会误判的地表图和一张应该进入楼层的图。两张都判地表虽然消除了误隐藏，也破坏了进入楼层的能力。复现与对照的操作见[采集和回放](../MemoryDiagnostics.md)。

## 结果记录

普通修复在提交说明中写明复现条件、修改范围、实际执行的检查和仍未覆盖的场景。若问题只能在个别设备上重现，保留相应版本与输入。后续仍需要追踪的项目登记到[未完成事项](../OpenWork.md)。

## 手柄与文件选择回归

- 用真实手柄验证打开地图、移动焦点、预览、确认与取消。切到后台再返回，检查动作没有重复触发、草稿与焦点符合[地图工具规则](../research/MapTools_20260908.md)。单独记录键鼠切换结果。
- 离线导入分别测试文件窗口未能打开、取消、选中无效包和选中有效包。取消不能改变工作目录或启用中的资源。实际窗口与包校验分开验收，见[资源更新](../ResourceUpdates.md)。
