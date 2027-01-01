# IMao 系统架构

IMao 从《鸣潮》的游戏窗口获取图像，将库街区点位画在游戏大地图和小地图上。定位计算在本机完成。地图数据可以在构建时随程序交付，也可以在安装后更新。玩家的完成记录与路线独立保存。

理解系统可以从三个时间点入手。构建时准备地图，启动时选择本次使用的资源，探索时根据当前画面决定画哪些点。

## 运行关系

```mermaid
flowchart LR
    Client["桌面端 WinUI"] -->|设置与操作| Host["原生核心 CoreHost"]
    Host -->|状态与结果| Client
    Game["游戏窗口"] -->|画面| Host
    Map["已启用的地图资源"] --> Host
    Host -->|图标与路线| Overlay["覆盖层"]
    Host <-->|读写进度| Local["本地记录本"]
    Background["后台服务 GameServices"] <-->|手柄与同步请求| Host
```

## 进程与职责

| 进程 | 生命周期与职责 | 源码入口 |
|---|---|---|
| `IMao.exe` / `IMao-Launcher.exe` | 正式安装的启动入口。校验程序版本、启动候选、等待成功确认，必要时回退 | [启动器入口](../../tools/ProgramLauncher/Program.cs) · [版本选择](../../IMao-WinUI.Core/Updates/ProgramLauncher.cs) |
| `IMao-WinUI.exe` | 桌面窗口。管理设置、筛选、路线列表、下载和手动同步，发出探索命令 | [应用初始化](../../IMao-WinUI/App.xaml.cs) · [核心会话](../../IMao-WinUI/Services/CoreHostService.cs) |
| `IMao-CoreHost.exe` | 原生核心。加载地图，采集窗口图像，定位、绘制并处理点位和路线操作 | [命令分发](../../IMao-Core/src/CoreHost/CoreHostMain.cpp) · [探索循环](../../IMao-Core/src/App/App.cpp) |
| `IMao-GameServices.exe` | 按需承接手柄、同步及地图工具等后台工作，也有独立的性能记录入口 | [进程入口](../../IMao-GameServices/Program.cs) · [后台服务](../../IMao-WinUI/Background/BackgroundServices.cs) |

桌面窗口与核心分开运行，关闭到轻量后台后仍可维持探索。重新打开桌面窗口时，如果成功接回原核心，会话里的筛选、记录本和导航继续有效。此时重新发送一套启动配置会覆盖正在进行的操作。

### 从启动到停止

1. 桌面端选择可用的资源组合。这个组合称为**资源快照**，记录实际使用的包和文件来源。见[资源装载](../ResourceUpdates.md)。
2. [CoreHostService](../../IMao-WinUI/Services/CoreHostService.cs)启动核心，用 `--pipe` 指定本地命名管道，使用快照时传入 `--resource-snapshot`。两端通过管道交换命令、响应和状态事件。
3. 核心处理 `hello`、`configure` 和 `setItems` 等消息。`start` 开始探索，`stop` 停止探索，`shutdown` 结束核心进程。停止探索后仍可以留在桌面界面。
4. 轻量后台交接由[后台会话](../../IMao-Core/src/CoreHost/BackgroundSession.h)和托管服务配合完成。判断是否恢复同一轮探索时，核对核心进程号及交接记录。

## 一只宝箱怎样出现在地图上

以梦枢天罗的基准奇藏箱为例。在[这一份点位数据](../../Assets/KuroMap/runtime/itemsData_MengshuTianluo.json)中，类别 `qzx_02` 包含多只宝箱。下面跟踪其中编号为 `1554300970761416704` 的一只。假设玩家已勾选这类宝箱，进入梦枢天罗后打开大地图。

| 阶段 | 输入与输出 | 实现 |
|---|---|---|
| 准备数据 | 同步工具把库街区分类、点位 ID、原始坐标和楼层写入资源。构建时整理为程序可加载的文件 | [同步点位](../../scripts/Sync-KuroMapData.ps1) · [资源暂存](../../scripts/Stage-UpdateResources.ps1) |
| 加载场景 | 核心按当前快照加载场景点位和已启用的定位包。此时已经知道宝箱在哪张地图上，但还不知道它在窗口中应画在哪里 | [资源上下文](../../IMao-Core/src/Runtime/ResourceSnapshotContext.cpp) · [地图特征](../../IMao-Core/src/Feature/RuntimeFeatureRepository.h) |
| 识别画面 | 窗口截图给出大地图的可视范围。程序要认出地图中心和缩放比例，玩家拖动地图时中心会改变 | [地图界面判断](../../IMao-Core/src/App/MapUiStateController.cpp) · [大地图定位](../../IMao-Core/src/App/MapViewportLocalizer.cpp) |
| 选出点位 | 用场景、类别、完成记录和楼层规则决定哪些候选可见，再换算到当前画面 | [点位读取](../../IMao-Core/src/ImguiDraw/Items/DrawItemBase.cpp) · [大地图绘制](../../IMao-Core/src/ImguiDraw/Items/DrawItemOnGameMap.cpp) |
| 更新进度 | 玩家标记完成时，核心核对记录本和点位身份，更新本地记录。后续筛选和导航读取新的状态 | [点位交互](../../IMao-Core/src/ImguiDraw/Items/DrawMarkerInteraction.cpp) · [完成记录](../../IMao-Core/src/Runtime/MarkerCompletionStore.h) |

关掉大地图后，宝箱的身份与进度不变。小地图改用玩家附近的画面定位和投影。于是同一个宝箱可以在两种视图中处于完全不同的屏幕位置。详见[坐标系统](Coordinates.md)与[点位模型](Markers.md)。

## 数据归属

| 数据 | 维护位置 | 更换程序或资源时 |
|---|---|---|
| 场景定义、地区归属、瓦片与楼层索引 | [地区注册表](../../map-regions/regions.json)、[地图资源](../../Assets/KuroMap)、[特征资源](../../Assets/FeaturesDatas) | 随兼容的资源组合装载 |
| 程序版本、基础资源版本 | [Version.props](../../Version.props) | 参与启动与资源兼容判断 |
| 点位进度、路线与偏好 | 玩家数据目录，按[记录本](../research/LocalAccounts_20260926.md)区分进度和自动路线 | 保留用户数据，不能打入候选包 |
| 当前定位、画面、选中的窗口 | 探索会话 | 新会话重新取得可信位置，旧坐标不能作为新场景的定位依据 |

## 源码目录

- [IMao-WinUI](../../IMao-WinUI) 包含桌面页面、视图模型和服务。局内工具窗口相关源码也在这里，入口见[局内交互](../research/MapTools_20260908.md)。
- [IMao-WinUI.Core](../../IMao-WinUI.Core) 提供托管侧共享的更新、库街区接口和协议实现。它与原生程序 [IMao-Core](../../IMao-Core) 是两个独立工程。
- [IMao-Core/src/App](../../IMao-Core/src/App) 组织采集、识别和结果提交。[Feature](../../IMao-Core/src/Feature) 管理图像特征与搜索，[Runtime](../../IMao-Core/src/Runtime) 保存业务状态，[ImguiDraw](../../IMao-Core/src/ImguiDraw) 负责画面上的标记和交互。
- [scripts](../../scripts) 负责构建与数据处理，[tools](../../tools) 包含启动器、浏览器桥接、发布器等独立程序。[原生测试](../../IMao-Core/tests) 和 [Tests](../../Tests) 分别覆盖算法、托管逻辑和真实窗口等场景。

下一步可按[构建指南](../guides/Build_zh-Hans.md)运行程序，或对照[测试范围](../guides/Testing.md)选取改动所需的验证。
