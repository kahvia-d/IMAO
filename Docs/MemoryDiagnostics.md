# IMao 启动内存诊断

开发测试专用，默认关闭。只采集本次启动的界面进程及它启动的识别核心。可以和诊断页的性能采集同时使用。不会强制 GC、清理工作集或启动 ETW。不会读取游戏进程内存，报告不保存截图、坐标、窗口标题、文件路径、内存地址或对象内容。

## 轻量后台与性能采集

普通最小化保留页面和未保存的编辑。首页进度轮询、性能页刷新、诊断状态和路线页推送绘制会暂停，恢复后按最新状态补刷。性能采集、核心定位、同步和游戏内输入独立运行。

选择关闭到托盘后等待约 3 秒。核心就绪且交接完成后，托盘提示变成“IMao · 轻量后台”，原 WinUI 进程结束。重新打开主界面回到首页。正在操作辅助窗口、忙于输入或同步、更新未结束、启动器不支持交接时会保留普通托盘，可悬停查看原因。

- 手柄适配和库街区自动同步都关闭时，常规探索只保留核心。任一项开启时，核心启动独立的 `IMao-GameServices.exe`。两项共用一个无 XAML 的进程。启动失败时保留桌面界面，运行中断时核心尝试唤醒界面接管。
- 后台可以启停探索、完成点位和自动同步。切换手柄时更新按键标签，手动指定的布局优先。同步交接保留记录本、区域、下次执行时间和重试状态。
- CoreHost 处理攻略、图片、多点列表、多点收集和 RB 地图助手。附近手柄攻略打开后游戏仍持有焦点。LS 切换焦点，B 从详情退回游戏，LB+X 收起攻略。RB 详情用 B 回到助手列表。可用 `native-open`、`native-close`、`native-choices-open`、`native-map-cursor` 核对。
- LB 工具台和路线借用的筛选由游戏服务按需接管。工具台独占服务空闲约 8 秒后可退出。手柄或同步仍需要服务时，空闲后释放工具台控制器和筛选订阅。只在实际使用筛选后缓存本进程资源快照的只读目录。检查 `background-game-tools-retired` 时区分目录缓存、托管堆回收和工作集。活动路线、未完成的筛选恢复或写入不得当作空闲。
- 显式打开主窗口、交接异常或原生窗口无法处理的请求仍可唤起完整 WinUI。检查 `background-resume`，并分别统计后台服务、完整桌面与核心。前台及普通托盘沿用 WinUI 窗口。
- 判断是否保持同一会话时，核对 CoreHost PID、核心事件日志中的 `background-enter`、`background-resume`、`background-exit` 与采集时间线。只有选择完全退出或异常断开才应终止相应核心。启停探索会释放或重新创建探索资源，单纯切换托盘不应出现一次探索启停。
- 内置主动性能采集由核心按需启动同一自包含程序的 `--session-recorder` 入口。此时任务管理器可能还有一个 IMao-WinUI.exe，它没有创建 XAML 窗口。采集可跨界面进程，恢复后可以标记传送、结束采集，直接完全退出时也会收尾。常规未采集时没有这个进程。
- `timeline.jsonl` 区分 `Ui`、`Core`、`Services` 与 `Recorder`。后台服务单项均值只使用该服务存在时的有效样本。界面脱离期间 `Ui` 记零，启动和关闭交接瞬间的进程可能短暂重叠，用稳定段比较。工作集和私有提交分别求和，合计已含后台服务和采集器，工作集中的共享页可能重复。采集器的额外开销不应算作定位开销。
- 启动内存诊断的 `ui.jsonl` 仍按界面进程分段。分析跨交接的完整时段请用内置主动采集，结合核心日志。单个界面文件结束不代表探索停止。

## 采集一次

1. 确保 `out\map-test` 已按项目流程刷新，完全退出旧测试客户端，包括托盘图标。
2. 在仓库根目录的管理员 PowerShell 执行 `.\scripts\Start-MemoryDiagnostics.ps1`。它只给本次启动设置 `IMAO_MEMORY_DIAGNOSTICS=1`。正常启动会恢复默认行为。
3. 主界面就绪后等 15 秒，再开始探索。正常跑图 30 秒，打开大地图拖动、缩放、切换区域，再关图继续跑 45 秒。重复两轮，最后停止探索，等 15 秒后从托盘完全退出。需要排查长时间增长时可延长跑图时间。
4. 打开 `%LOCALAPPDATA%\IMao-WinUI\Diagnostics\Memory`，查看本次会话目录。启动日志中的 `memory-started session=` 可定位对应目录。先看 `report.txt`，再按时间核对 `ui.jsonl` 与各个 `core-<进程号>.jsonl`。异常退出可能只留下已写入的时间线，缺少退出记录时不能据此判断资源没有释放。

## 追踪核心分配来源（可选）

在仓库的 `out` 下使用独立 CMake 构建目录，配置 `-DIMAO_MEMORY_PROFILE=ON` 后构建 Release 的 `IMao-CoreHost`。把 `<构建目录>\profile\Release` 下的核心程序与自包含 WinUI 发布产物一起按项目流程刷新到测试树。匹配的 PDB 仅留在本机构建目录。完全退出旧客户端后，在管理员 PowerShell 运行 `.\scripts\Start-MemoryDiagnostics.ps1 -ProfileSymbols '<构建目录>\profile\Release'`。脚本核对核心程序散列，并仅为此次启动增加 `IMAO_MEMORY_PROFILE=1` 和 `IMAO_PROFILE_SYMBOLS`。从托盘正常退出后，核心会写入 `sources-<进程号>.json`，再由界面汇总报告。

- `profile.private` 按同一批工作集中的私有区域页划分，所有分项合计为 `profile.privateResident`。它和根据页面共享标志得出的私有驻留估算口径不同。矩阵、C++ 大块、默认堆剩余部分、其他堆可识别区域和未分类等只计一次。关注 `missed`、`overlaps`、`queryErrors`、`heapWalkError` 及未解析的分配来源。
- `sites` 记录核心普通 C++ 分配中至少 1 KiB 的存活大块主要来源，未列出的驻留量计入 `otherSites`。更小的分配按 1/128 抽样，`smallSample` 只辅助定位来源，不能推算后加回合计。第三方库内部和独立堆仍可能无法定位到具体函数。
- GPU 本地和非本地用量、托管堆及各代 GC 读数单列，不能叠加到工作集。追踪表本身占用内存，采集调用栈和遍历堆也会耗时，评估常规帧率时应使用普通构建。
- `profile.largeRegions` 在同一组页中单列已提交的至少 8 MiB 的私有内存区域，便于区分新申请和已申请但刚刚开始驻留的内存。每条含已提交量、驻留量、图像、C++、默认堆和未定位量。区域编号只代表相邻快照中范围相同，不能排除两次采样间地址复用。只记录编号和统计，不输出地址。最多 128 段，多余段数记入 `omittedLargeRegions`。这些数字已在主表内，不能叠加。堆扫描超时时，未定位量会包含无法划分的默认堆块。
- 大区明细还会记录同一预留区的总长度 `allocationBytes`、其中提交的总量 `allocationCommit`、连续子区数量 `allocationParts`、本段相对预留起点的偏移量 `allocationOffset` 和预留区是否包含已知的其他堆句柄 `otherHeapRoot`。预留区大小含未提交部分，多个子区共用相同的预留区统计，不可逐行相加。相同大小和偏移量无法证明两段属于同一分配，也无法据此确认分配者。只输出数量和相对偏移，不写出地址。用 `--require-regions --require-reservations` 要求这组字段齐备。探针另含在 32 MiB 预留区中分别提交 8 和 12 MiB 再释放的验证。
- 对独立的核心探针会话，运行 `python Tests/MemoryProfile/verify.py <会话目录> --probe` 可核验已知大小的分配、释放、源码定位和驻留分项。检查完整实机会话时去掉 `--probe`。增加 `--require-regions` 可严格要求大区明细。新探针会额外验证 64 MiB 内存从提交到首次写入、驻留和释放的变化。

## 读报告

先看报告末尾的全程峰值和每段探索的峰值。每段从启动识别开始，到停止识别为止，含大地图。缺少成对标记时会提示该段不可用。界面记录的双进程峰值只匹配同一核心进程、距离不超过 2.5 秒的最近快照。探索段的匹配还必须落在该段内。报告会标明时间偏差，避免把相邻时刻的数字当作完全同步的明细。旧日志没有记录的字段显示为 `?` 或“未提供”。

- 界面按相邻时刻采样两个进程，分别给出工作集、私有驻留估算和私有提交。各项合计先在同一轮相加，再分别取最高值。工作集合计可能重复包含共享页。私有驻留按工作集中不可共享的页估算，任务管理器刷新时刻和列定义可能不同。
- 映像、映射、私有区域和未分类是同一批页的另一种划分。描述符驻留只包含能识别为地图描述符临时文件的映射页。未命名或无法查到文件名的映射单列。映射描述符的逻辑字节数由核心统计，两者可能差很多。
- `imageGroups`、`mappedGroups` 按文件名和系统目录归类驻留页，分别加回映像和映射小计。WinUI、.NET、图形组件、OpenCV 和 ONNX Runtime 只包含能按名称识别的文件页。由它们申请的堆内存可能落在私有区域，不能据此算出某个组件的全部开销。
- 两个进程分别用 `HeapSummary` 查询自己的 Windows 默认堆。`defaultHeap.allocated` 是已分配量，`committed` 是已提交量，`reserved` 是预留地址空间。差额包含堆管理、对齐和可复用空闲空间，不能直接当作泄漏或可释放的物理内存。其他堆和独立虚拟内存分配可能未覆盖。
- `gcEstimate` 是托管堆估算，`gcLastCommitted` 和 `gcLastFragmented` 取自最近一次 GC，`gcAllocated` 是累计申请量。诊断缓冲区也在进程内，`probeBytes` 标明采样数组的大小。
- 核心记录资源加载、识别启停、正常跑图、地图状态转换、识别到场景切换、匹配缓存创建与空闲回收等阶段。阶段由后台线程收到通知后采样，时间可能略晚于事件。`map-left` 仅表示离开稳定大地图状态，可能是短暂识别丢失。
- `owners` 按创建模块统计 OpenCV 自有二维矩阵，覆盖至少 64 KiB 的分配和受跟踪的小帧。浅拷贝共享一份存储，最后一个引用释放时才扣减。每项 `allocated - freed = live`。`peak` 是单模块历史峰值，`atMatPeak` 是所有矩阵同时达峰时的分项，只有后者可相加。匹配缓存可能包含这些矩阵。GPU、原生库内部堆、其他小对象等无法按这些模块完整归因。
- `matLive` 是存活矩阵容量，`matResident` 是其中可确认驻留的字节。核心用 `QueryWorkingSetEx` 查询本进程页状态，只算缓冲区覆盖的部分。查询期间释放或地址被复用的容量记入 `matChanged`，这部分驻留量未知。查询失败时记录 `residencyError`。不要把矩阵驻留与进程工作集相加。
- `mapKeypoints` 和 `runtimeIndex` 统计地图关键点及运行时索引的容器容量。`featureRows` 统计小地图缓存持有的候选数据，淘汰后读者仍可能保留引用。`ownedIndex` 统计大地图候选搜索树，紧凑索引按节点和编码参数容器容量计，浮点回退路径使用 FLANN 的估算。`ownedDescriptors` 统计其引用的描述符。这两项可能已包含在大地图匹配缓存和矩阵中。详细日志的 `admissionBytes` 是用于保持淘汰顺序的浮点等效权重，实际容量看 `entryBytes` 和 `heldBytes`。
- `mappedDescriptors` 统计主映射逻辑字节数。启用实验性短期读取时，`descriptorReadViews` 是同一批文件数据上的额外只读视图数量，不能再乘地图大小计入存储。详细日志 `descriptor-storage-live` 中的 `residentScope=primary` 表示 `residentBytes` 只查询传入的主视图，`readViews` 单列。线程之间的计数并非同一时刻的原子快照。
- 开启生命周期或详细追踪后，停止探索时同步记录 `capture-storage-stopped`。按 `backings`、`bytes`、`matRefs` 检查 WGC 缓冲和图像交付存储，包含小于 1 MiB 的紧凑 HUD。一个小裁剪可能保留整个底层缓冲。`trackedReaders` 仅含接入追踪的读者。检查 `trackingFailures` 和 `frame-storage-error`，缺失记录不能按零处理。即使这几项清零，仍需单独检查图形设备、系统捕获资源及进程内存。
- `ocr` 在加载、首次推理及后续推理间隔至少 5 秒时读取 CPU 内存池统计，`ageMs` 给出读数已过去多久。`inUse`、`maxInUse` 和 `totalAllocated` 分别是运行库报告的当前使用量、历史最高使用量和分配总量，不能代表整个 OCR 的驻留内存。`input` 和 `workspace` 分列输入张量和预处理图像。模型未加载、运行库不支持和查询失败分别用 `idle`、`unsupported` 和 `error` 表示。
- `frames` 和 `readers` 用会话内的图像分配编号关联，最多各列 16 项，仅覆盖已接入追踪的读者。`omittedDetails`、`trackingFailures`、`dropped` 和错误字段标明信息缺口。系统工作集历史峰值、定时采样峰值和图像峰值可能出现在不同时间。

两个进程各自在启动后的前 10 秒每秒采一次明细，之后每秒读取总量，每 5 秒记录一次明细。界面看到双进程工作集合计创新高，或核心看到自身工作集创新高时，会各自加采明细。性能面板和内存诊断的计时器相互独立，可能捕捉到不同的瞬时峰值。单个时间线最多 1800 条，保留退出记录。达到上限后的中间采样会跳过并计数。详情使用字节和 UTC 毫秒时间戳，文本报告使用 MiB 和本地时间。各次会话在本地独立保存，按需清理。

核心时间线的 `handles` 是当前进程句柄总数，查询失败记录 `handlesError`。在同一 PID 下比较每次 `recognition-start`、`session-stopped` 和随后空闲采样。开图前后还要结合 `capture-storage-stopped` 和设备数据。句柄数不能换算成内存字节数。

## 独立验证 Windows 图形捕获

[WGC 探针](../IMao-Core/tests/WgcLifecycleProbe.cpp)只捕获自己创建的色块窗口，不接受外部窗口、游戏路径或录像。需要可用的交互式 Windows 桌面。窗口放在虚拟桌面外，只留一个透明角点使合成器持续更新。默认构建和 CTest 均不运行它。已有 Release 构建目录时，在已加载 MSVC 工具链的 PowerShell 中执行以下命令。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
cmake --build out/build/windows-x64-release --config Release --target IMaoWgcLifecycleProbe
if ($LASTEXITCODE) { throw 'WGC probe build failed' }
$probe = Resolve-Path out/build/windows-x64-release/IMaoWgcLifecycleProbe.exe
$env:Path = "$PWD\x64\Release;$env:Path"
& $probe --extended
if ($LASTEXITCODE) { throw 'WGC probe failed' }
```

- 无参数运行十轮。校验 2560 × 1440 整帧、紧凑 HUD、缩至 1600 × 900 再恢复、旧裁剪在关闭时仍可读、销毁后图像存储清零。用 `IMAO_WGC_COMPOSITION=1` 在新进程中复测原有合成路径，完成后清除该变量。
- `--extended` 连续四十轮，然后在第 5、60 秒继续采样。`--persistent` 用同一个工作线程重复十轮，对应宿主复用运行线程的情形。
- `--controls` 逐组增加操作，每组五轮。顺序为采样、初始化工作线程的 WinRT、公用图形设备接口、捕获项、帧池、未启动的会话、启动但不读帧、固定尺寸读帧、改变尺寸、另外保留一台空闲设备再改变尺寸。最后一组专门观察驱动保持加载的影响，结束后释放辅助设备。
- `ws`、`commit` 分别为工作集和私有提交字节数。`gpuLocal`、`gpuNonLocal` 为各适配器节点 0 的 DXGI 当前用量。`frameBytes` 是被追踪的捕获存储。HUD 阶段故意握有上一整帧的一像素裁剪。`private64Ranges` 和 `private64Resident` 只统计单个 `VirtualQuery` 连续私有提交区恰好 64 MiB 的数量及有效页字节数。各项有交集，采样存在时间差。没有采到某种区域，只能说明采样时没见到。
