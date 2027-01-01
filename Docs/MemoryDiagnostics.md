# 诊断采集与录像回放

排查时先选对应的材料。实际游戏的卡顿需要游戏帧时间和程序日志，点位错位需要保留原始画面，内存问题需要把进程和探索阶段对应起来。不同来源的记录通过版本、会话和时间对齐。

## 内存采集

开发诊断只记录本次启动的桌面程序及其核心进程。它不会读取游戏进程内存，也不会强制清理工作集。先确认[隔离测试树](guides/Build_zh-Hans.md)与本次构建相符，退出旧实例后在仓库根目录的管理员 PowerShell 执行。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
.\scripts\Start-MemoryDiagnostics.ps1
```

主界面就绪后静置 15 秒。开始探索，跑图 30 秒，打开大地图拖动、缩放、切区，关图后再跑 45 秒。重复两轮，停止探索并等 15 秒后完全退出。报告在 `%LOCALAPPDATA%\IMao-WinUI\Diagnostics\Memory` 下按会话保存。

| 报告内容 | 解释 |
|---|---|
| 工作集 | 当前在物理内存中的页面。两个进程可能重复计入共享页 |
| 私有驻留与私有提交 | 前者关注实际驻留，后者关注进程需要系统承诺的私有内存 |
| 映像、映射和私有区域 | 对相同页面按来源分类，不能再加到工作集上 |
| 每段探索的峰值 | 只比较启停成对的时间段。两个进程要先按同一时刻合计，再取最高值 |

## 轻量后台

普通最小化保留页面和未保存输入。交接到轻量后台后，WinUI 进程可能退出，核心仍继续探索。检查 `background-enter`、`background-resume`、核心 PID 和当时的服务进程。记录不同模式的占用时分别列出桌面、核心与 GameServices。见[系统架构](architecture/Overview.md)。

## 捕获、无损采集和录像中断

| 现象 | 应保留的证据 |
|---|---|
| 等待定位，始终没有首帧 | 来源截图数、发布数、最后成功帧的序号、窗口身份和捕获后端 |
| 能预览，进入探索后失败 | 预览与探索各自的后端、裁剪范围、模型载入状态和资源快照 |
| 录制提前结束 | 终态清单、原始错误、最后接收时间、排队图数、编码与写盘耗时及排空时间 |
| 仅测试树复现 | 实际资源来源、模型文件与依赖摘要，特别是联接指向的目录 |

采集文件缺少图片说明材料不完整，无法单独确定是捕获、编码还是写盘阶段失败。先保留原报告，再用相同设置复现。独立验证 Windows 图形捕获的命令如下。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
cmake --build out/build/windows-x64-release --config Release --target IMaoWgcLifecycleProbe
if ($LASTEXITCODE) { throw 'WGC probe build failed' }
$probe = Resolve-Path out/build/windows-x64-release/IMaoWgcLifecycleProbe.exe
$env:Path = "$PWD\x64\Release;$env:Path"
& $probe --extended
if ($LASTEXITCODE) { throw 'WGC probe failed' }
```

## 云鸣潮

浏览器捕获要同时确认进程、窗口和目标网页。普通窗口、网页全屏、浏览器全屏、切换标签和最小化后的恢复分别验证。比较游戏区域内的坐标、标记位置和工具命中范围。连接步骤见[玩家指南](https://kahvia-d.github.io/IMAO-Docs/windows/cloud/)。

## 用本地录像复测定位

[回放工具](../tools/diagnostics/video_replay.py)将原分辨率样本交给同一个 `IMaoVisualRegression` 进程。以下示例在已配置的 x64 开发环境执行。视频路径、起点和时长按本次素材调整。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
cmake --build out/build/windows-x64-release --config Release --target IMaoVisualRegression --parallel 4
python Tests/VideoReplay/test_video_replay.py

$video = 'D:\recordings\game.mp4'
$tool = 'tools/diagnostics/video_replay.py'
python $tool $video --start 130 --duration 48 --profile mixed --speed max
python $tool $video --start 68 --duration 8 --profile map --match-every 1 --speed 1
python $tool $video --full --profile ui --speed 4
python $tool $video --start 130 --duration 32 --profile session --fps 6 --match-every 3
python $tool $video --start 226 --duration 35 --profile session --fps 10 --match-every 5 --speed 1
```

| 模式 | 适合比较的内容 |
|---|---|
| `mixed` | 不同界面之间的识别切换 |
| `map` | 大地图可见区域、缩放与拖动 |
| `ui` | 是否正确识别游戏界面 |
| `session` | 连续移动、失锁、传送与恢复 |

比较两个版本时保持样本、采样频率、解码条件和匹配间隔一致。分别报告正确场景、错误接受、拒识、恢复时间与首次显示延迟。详细口径见[性能测量](guides/PerformanceValidation.md)。
