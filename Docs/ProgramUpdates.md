# IMao 程序安装与更新

## 安装与升级

将完整 ZIP 解压到一个新的可写目录，从 `IMao.exe` 启动。移动安装时连同旁边的 `App` 文件夹一起移动。更新时，在设置中检查更新，下载完成后选择退出并更新，或下次启动时启用。完整操作见[玩家安装指南](https://kahvia-d.github.io/IMAO-Docs/start/install/)。

从 `v2026.12.16.1` 及更早版本迁移时，旧版 Mirror 酱更新器无法识别新目录。可从托盘退出，下载完整包解压到新目录，确认记录正常后重建快捷方式。希望保留原目录的安装可切到 GitHub 官方源升级，旧布局和快捷方式会保留。

程序回退和地图资源回退各自生效，每次启动仍会检查兼容性。点位、路线、筛选及设置存放在 `%LOCALAPPDATA%\IMao-WinUI`，独立于程序版本目录。

## 启动器负责选择运行版本

新版首装包的 `IMao.exe` 是启动入口，配套程序位于 `App/`。下图的安装目录指这个 `App/`，在旧布局中则指旧安装根目录。

```text
安装目录/
  IMao-Launcher.exe               固定启动入口与内置公钥
  IMao-WinUI.exe                  首次手动安装的原始程序，亦转交启动器
  ...                            原始完整程序和基础资源，保留作最终恢复版本
  ProgramUpdates/
    state.json                   原子替换的当前、上一成功、待启用和试运行记录
    launcher.lock                每个安装目录只启动一个受管理实例
    running.lock                 子进程存活租约
    versions/<版本>-<包摘要>/
      update.json                原始签名封装
      app/                       此版本的完整程序，不混用旧 DLL
    staging/<事务标识>/           下载、解压和原生预检临时目录
      shards/<片名>.zip          本次要下载的程序分片，用完即删
```

[固定入口](../tools/ProgramLauncher/Program.cs)根据 `state.json` 判断运行哪个版本。[程序更新存储](../IMao-WinUI.Core/Updates/ProgramUpdateStore.cs)在独立目录组装候选。正在使用的文件保持原样，下载完成只代表下次启动有可尝试的候选。

### 从下载到启用

1. 按清单比较正在运行的版本和目标版本。只下载发生变化的分片。相同文件优先用硬链接复用，跨卷或不支持时复制。候选组装后仍按清单逐个校验文件。
2. 退出时等待工具窗口、核心与后台任务结束。启动器检查版本、签名、文件及构建来源，在状态中登记试运行，随后启动候选。
3. WinUI 激活窗口，完成资源初始化并连接 CoreHost。双方的快照 ID 一致后，界面才通过本地管道报告成功。
4. [启动器](../IMao-WinUI.Core/Updates/ProgramLauncher.cs)核对进程、会话和版本，再提交成功记录。此时才将旧的成功版本留作回退。

首屏出现和启动成功是两个时间点。准备窗口显示时，地图资源可能仍在检查。此阶段关闭窗口会取消后续启动。

### 差量包不完整时

切换程序下载源后，先重新检查更新。不能把上一个来源的检查结果交给新来源下载。

选择 Mirror 酱时，[更新服务](../IMao-WinUI.Core/Updates/UpdateService.cs)先尝试组合本机可复用文件和差量包。两者仍缺文件时，向同一镜像查询完整程序包，提示下载量并等待确认。取消或完整包不可用时停止，不自动转到 GitHub 补片。地图地区包另走[资源更新](ResourceUpdates.md)。

### 启动失败时

| 现象 | 行为与证据 |
|---|---|
| 候选崩溃或超时 | 启动器仍在时立即尝试旧版。遇到进程被中断，下次启动恢复上个成功版本 |
| 窗口没出现 | 先查 `ProgramUpdates/launcher.log` 的候选、验证耗时、退出码及标准错误末尾。`exit=killed` 表示启动器终止了候选 |
| 窗口一直停在准备阶段 | 用 `startup.log` 对齐窗口首帧、资源初始化和首页就绪时间，再比对核心的快照 ID |
| 状态文件损坏 | 自动选择停止。保留状态和日志，不能按目录名选出一个版本直接运行 |

同一安装目录通过锁限制实例，Windows 进程组管理 WinUI 和核心的退出。早期启动器缺少跨界面生命周期的支持。[迁移助手](../IMao-WinUI.Core/Updates/LauncherMigration.cs)在新版成功确认并明确请求重启后接手，验证旧入口与候选，取得锁后替换固定入口。启动失败或主动退出不会触发这次迁移重启。

### 启动、升级和磁盘复用的验收

- 全新安装从根入口启动。旧版升级要保留用户记录，并验证重新打开、回退、候选损坏和启动中断。
- 记录更新前后的实际磁盘占用、下载的分片和保留的版本。硬链接共享文件内容，累加各版本的逻辑文件大小会高估占用。安装目录内的共享文件不能写入运行配置。
- 一次成功提交后，清理仅处理不再被状态引用的版本。原始程序、当前和上次成功版本、待启用与试运行候选要保留。遇到占用或目录联接时，应保留现场。
- 真实启动耗时在完整安装中测量。原生自检或直接运行开发目录下的 WinUI 会绕过部分启动步骤。

## 打包边界

[程序包脚本](../scripts/New-ProgramReleasePackage.ps1)组装自包含的 Windows x64 程序。检查 `IMao-WinUI.runtimeconfig.json` 中的 `includedFrameworks` 以及配套的 `resources.pri`。跨应用常驻的 Windows App Runtime 服务还取决于系统环境，需单独验证不可用时的行为。

改动 `ProgramPackageValidation.LauncherProtocol` 时同步核对 [Version.props](../Version.props) 的 `IMaoLauncherVersion`。普通应用版本与启动器版本分别维护，避免仅因日期变化就让启动器分片失去复用机会。

### 新增程序文件后检查什么

发布时，清单的 `files` 列出整套程序需要的文件。分片中的每条路径都要出现在这里，所有分片合起来必须恰好覆盖每个文件一次。

1. 在 [ShardMap.cs](../tools/UpdatePublisher/ShardMap.cs) 中核对新增文件所属的分片。未识别的路径会让发布失败。用已构建的发布工具执行 `shard-map --app-root <实际暂存目录> --report <新报告.json>`，检查未归类路径、必需文件、各片文件数和大小。每个分片都要有内容。
2. 完整 ZIP 先核对大小和 SHA-256。分片发布时逐片检查大小、摘要及文件列表。两者都拒绝越界路径、重名和大小写冲突、链接、特殊文件、用户数据及清单之外的文件。
3. 组装后按完整清单逐文件核对，不因复用了本地文件就跳过。用候选版本自己的 CoreHost 做资源预检。地图资源包另有校验规则，不能夹带 EXE、DLL 或脚本。

### 中英文资源

同一会话中的桌面窗口和后台使用相同语言。改变语言在下次完整启动时生效。记录本、点位 ID 和进度键独立于译文。界面文本由 [UiText](../IMao-WinUI.Core/Helpers/UiText.cs) 管理，内置名称和攻略译文位于 [en-US](../IMao-WinUI/Languages/en-US)。

攻略原文去除两端 ASCII 空白并统一为 LF 换行后，以 UTF-8 内容摘要查找译文。原文更新后可保留旧译文供资源回退。导出文件仅用于校对，发布前审核分发授权。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
python scripts/Sync-GuideEnglish.py --export out/guide-pending.jsonl
# 在本地补齐并复核英文
python scripts/Sync-GuideEnglish.py --merge out/guide-pending.jsonl
python scripts/Sync-GuideEnglish.py
```

仓库内的相关入口包括[程序回归](guides/Testing.md)、[地图资源](ResourceUpdates.md)及[正式发布](CloudRelease.md)。
