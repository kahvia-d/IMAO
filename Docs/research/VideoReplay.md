# 用本地游戏录像回归 IMao 识别

`tools/diagnostics/video_replay.py` 通过管道把原分辨率 BGR 样本交给一个 `IMaoVisualRegression` 进程。每次运行只初始化一次资源，视频留在本机，不写全帧截图，不启动游戏或客户端。使用 Python 3.10 以上版本及本地 FFmpeg。可用 `--ffmpeg`、`IMAO_FFMPEG`、PATH 或已安装的 imageio-ffmpeg 指定解码器。

在仓库根目录的 x64 开发者 PowerShell 下执行。已有最新工具时可以省略构建。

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

## 如何选取样本

- `--start` 和 `--duration` 按秒，区间左闭右开。全片用 `--full`。已有索引时用 `--index segments.json --segment 1`，序号从 1 开始，独立启动各片段。索引示例如下。
- `--fps 2` 表示每秒录像固定取两张，`--match-every 4` 表示从第 0 张起每 4 张按当前界面选择一次定位。默认值适合快速排查。查短暂漏认时在短片段提高采样率，设 `--match-every 1`。采样时间是 FFmpeg fps 滤镜的输出网格时间，相邻时间点可能对应同一源帧。
- `--speed max` 默认全速，无等待。`--speed 1` 按原速调度，`--speed 4` 以四倍速为目标。解码或定位耗时过长时保留全部计划样本，记录相对预定时刻的滞后。倍速不改变采样数量。墙钟时间包含解码进程、识别进程启动、加载和退出。
- `ui` 只读指南针模板、缩放控件和面板，不加载地图。`map` 增加大地图定位。`mixed` 默认还用任务图标判定小地图，按计划尝试局部跟踪或全局检索及附近验证。每条片段都从无位置开始，丢失小地图证据后清除跟踪候选。大地图每次用全局检索。工具复用识别器和界面状态机，未模拟客户端全部判定条件、覆盖层和输入事件。
- 默认在开发目录加载地图。对比不同版本时建议用 `--snapshot` 固定同一个已验证的资源快照。除 ui 外的模式都能使用。可用 `--native` 指定另一份识别工具。

```json
{"unit":"seconds","ranges":[{"start":130,"endExclusive":178},{"start":68,"endExclusive":76}]}
```

## 分层进出和楼层切换

使用 `layers` 对照在地表经过洞穴、进入、上下楼和原路出洞。项目中的 `Tests/VideoReplay/mianlong-20261213.json` 是 156.42 秒眠龙庭录像的人工标注。用游戏里的区域名提示和小地图切换画面按 0.25 秒取样，依次记录 27.5、61.25、93.5、118.25 秒。其他视频可省略标注或另外提供。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$snapshot = (Get-Content out/map-test/.maptest-state/ResourceUpdates/activation.json -Raw | ConvertFrom-Json).activePath
python tools/diagnostics/video_replay.py $video --full --profile layers --fps 4 --match-every 1 --snapshot $snapshot --layer-labels Tests/VideoReplay/mianlong-20261213.json
```

- 标注是按录像绝对时间递增的 JSON 数组。每项包含秒数 `second` 和目标楼层 `floor`。例如 `{"second":27.5,"floor":"-1/3"}` 表示从此时开始显示上层，空字符串表示解除楼层过滤。标注只参与事后评分。片段从中途启动可能需要重新定位，完整录像适合比较进出延迟。
- 工具使用实际小地图 SURF 和内置 CTC 模型。图像定位失败时，已确认场景、合理位移和两次一致的新读数才能提供水平位置。高度不参与楼层分类。无位置的帧单独报告，不能算作正确或确认返回地表。
- 下层金库的 187.32 秒录像可改用 `Tests/VideoReplay/lowervault-20261213.json`。七次楼层提示覆盖楼梯、电梯和回程。建议分别以每秒 4 帧和 6 帧检查，注意首次进入一楼、切到四楼，以及第 154 秒附近开关大地图后的定位空档。
- 收起大地图后，`layers` 用开图前的位置和大地图上检测到的玩家箭头作为搜索提示。新小地图须在不同帧通过两次验证才能采纳提示，全局搜索仍可独立定位。`match.resume` 记录提示来源、当前帧是否支持以及是否完成确认。开图后的首次成功解算可确认场景，只有唯一的玩家箭头能提供位置依据。回放用同场景历史和两次新读数验证 OCR 恢复，成功时标记 `match.mapReadoutRecovery`。视口中心和事后标注均不提供玩家坐标。
- 每段的 `correct` 统计过滤状态符合目标的帧数，`wrongActive` 表示仍在错误楼层过滤，`inactive` 表示应分层但没有启用过滤，`uncertain` 表示暂时放开过滤，四者相加为 `positioned`。比较完整体验时还要把缺少位置的 `missing` 帧计入分母。首次确认后仍可能重新失去楼层，可查看 `regressions` 和逐帧记录。
- `report.json` 的 `layers` 给出位置覆盖、分类次数、状态切换和各段首次一致时间。逐帧看 `match.layer` 的位置来源、地表与楼层匹配票数、阶段和是否处于不确定状态。只在 `sampled=true` 的帧有新的分类票数。临时解除点位限制与确认地表分开计数。
- 回放按录像时间同步执行生产分类与楼层状态更新。实际客户端还包含异步等待、读数交接、渲染和游戏帧间隔。分类累计耗时只统计执行楼层判断的样本，不代表客户端 CPU。更换采样频率请检查定位覆盖和短暂切层。基线对比将位置来源或坐标变化列为 `layerInput`，显示的楼层变化列为 `floor`。

### 楼层停留与折返测试

在下层金库 187.32 秒录像上运行以下命令。使用上文的测试资源快照，并将 `$video` 指向金库录像。

```powershell
python tools/diagnostics/video_replay.py $video --full --profile layers --fps 4 --match-every 1 --snapshot $snapshot --layer-labels Tests/VideoReplay/lowervault-20261213.json --layer-trials Tests/VideoReplay/lowervault-trials-20261213.json
```

- 计划是 JSON 数组，每项含 `start`、`end`、`cycles` 和 `floor`。起止时间均为录像绝对秒数，须正好落在采样帧上。两者相等时重复该帧 `cycles` 次。否则从终点倒回起点再走到终点算一次折返。金库计划包含三次各 24 秒的停留和 5 次共 25 秒的折返。
- 正常回放结束后，每项独立重置楼层状态，从起点前最多 8 秒的已有样本开始，再重复指定片段。预期楼层仅用于评分。缓存限定为合计 256 张小地图，额外样本最多 2400 个。重复片段内缺少定位会报错。
- 查看 `report.json` 的 `layers.trials` 和 `trialsPassed`。开始重复前应已确认预期楼层，且每个追加样本都应保持正确。错误楼层、丢层或暂时放开过滤都会使测试失败，进程返回 4。普通录像评分独立计算。
- 追加测试复用已经定位的坐标、小地图和特征，只重跑楼层判断。静止重复无法模拟新的屏幕干扰、定位失效或真实客户端的异步延迟。测性能时去掉 `--layer-trials`，避免缓存与追加计算影响测量。

### 同帧匹配复用实验

仅限 `--profile layers`。在同一新包、采样计划和录像上分别运行默认路径与 `--reuse-layer-matches`。生产客户端保持独立楼层匹配。生成资源、校验来源和旧包对照见[分层特征来源](../architecture/LayeredFeatureSources.md)。

复用的单位是一帧内一条主库描述符到当前小地图全部特征的 L2 距离。局部跟踪按地图到小地图的方向搜索，楼层判定还需要反过来检查同一楼层中距离最近的两项。实验保留最后一次同步局部搜索的距离矩阵，按主库行号取回数据。存在缺行时补算。超过一半缺行或缓存不可用时，该组恢复完整匹配。全局搜索线程、下一帧和其他资源对象不能读取本帧缓存。

报告中 `layers.reuse.frames` 表示实际省下计算的帧数，`capturedRows` 包括尝试过但没有用上的行，`savedRows` 是实际复用数。`peakBytes` 只计距离矩阵峰值。楼层累计耗时不含上游记录距离的成本，评估是否启用时还要看整轮进程 CPU、私有提交峰值、工作集、位置覆盖、首次一致时间和确认后回跳。使用不同快照比较资源格式时，原有基线检查仍不出具同快照性能差值。

## 离线索引和特征对照

选择含地图地形的短片段。实验只使用已成功定位的画面，未获得样本或缺少对照数据时会报错。两个模式都不写入资源快照，不参与客户端识别。实验额外计算计入回放总用时。

```powershell
python $tool $video --profile partitions --start 228 --duration 16 --fps 1 --match-every 2
python $tool $video --profile features --start 134 --duration 27 --fps 1 --match-every 2
```

- `partitions` 对同一批候选和查询特征分别建一棵合并索引、逐瓦片建索引。后者缓存最多 48 MiB 的描述符和索引等数据，合并去重后再次核验几何。比较预建收益时可单看搜索与合并耗时，这相当于所有索引已在内存中，未计磁盘读入。偏差以原识别结果为参照，无独立真值。
- `features` 从每张成功定位的画面制作一张灰度参考图，再裁剪、缩放、调整亮度，生成倍率为 2/3、1、1.5、2 的四张查询图。使用 SURF、ORB、AKAZE 分别提取描述符，穷举匹配后共用几何校验。达标要求中心和宽度误差分别不超过参考图的 2 和 3 像素。相邻样本被原模型判作不同区域时，再做一次跨区域反例。结果只能衡量这些局部变换，不能推断全库检索误认率或整个客户端的内存降幅。

## 连续大地图回放

`session` 在每张采样帧上更新地图预测器，与客户端共用搜索条件、位置冲突判断和运动估计。进入地图时只能使用本段最近 1.5 秒从小地图识别到的位置作为搜索提示。`--match-every` 在这里控制小地图采样间隔。开图后按当前运动和追踪状态发起局部校准或全局搜索。拖动校准采用 500 毫秒档。地图切换、过期和结果衔接都在逐帧数据的 `viewport` 对象中记录。

- `openingAccepted` 和 `scaleAccepted` 为借助开图位置或缩放条优先找到的候选，通过衔接、冲突复核后才计为 `committed`。`openingRefreshes` 统计首次开图按缩放条验证未通过后，等新画面再搜索的次数。每次开图至多一次，从首次提交算起至少间隔 300 毫秒。普通搜索的最短间隔仍为 250 毫秒。
- `viaMiddle` 是直接衔接失败后通过中间帧双向验证的次数。`minorDeferred` 统计画面停稳至少 250 毫秒后，已核实的小幅移动推迟校准的采样帧数，同一次移动可计多帧。连续拖动期间仍按原节奏校准。
- 默认全速模式用录像时间推进。先完整执行搜索，再按本次计算耗时延后递交。过期可以丢弃结果，但取消无法收回已经执行的工作，缓存也可能已经更新。
- 指定 `--speed 1` 使用实际异步线程和实际时间，可观察在途取消。更高倍速会同时加快画面运动，适合压力测试。对照时保持同一采样率和速度，留意滞后与片段结束时的未完成请求。此模式不支持固定单帧搜索组数。
- 首次可显示时长从界面状态进入大地图算起。恢复时长从失去可显示位置算起，包含面板遮挡。分位数只覆盖实际等到结果的会话，请同时核对成功会话数。可显示表示追踪和界面证据允许绘制，不测真实的桌面呈现时间。回放没有鼠标事件、窗口焦点、OCR 或完整的客户端 HUD 检测，录像采样间隔会影响恢复时间。

### 大地图预查与换帧

单帧 `--profile map` 可加 `--viewport-slider` 读取实际缩放条，配合 `--reference-viewport-work` 对照旧版预查时构造全部计划、重复计算近邻及保留所有查询矩阵的流程。两个选项默认关闭。比较两轮时缩放条选项及各帧的 `sliderY` 必须一致。后者仅对照这些工作，不能还原旧版索引实现。按 `prefixTiles` 统计候选计划的前缀遍历量，`queryRows` 只记实际近邻查询，`reusedQueryRows` 记录复用量。严格比较仍报告实际查询数差异。须分别核对场景、坐标、内点、组边界和每帧查询总量。

连续 `session` 的 `viewport.freshness` 区分仍能衔接的 `retained`、运动衔接失败的 `bridge-lost` 和开图时地形逐渐显现的 `terrain-appeared`。该字段记录单次检查，实际换帧另看取消事件。

### 小地图恢复与解码干扰

`--decoder-threads 2` 分别限制 FFmpeg 输入、视频滤镜和原始帧输出的线程数。默认沿用 FFmpeg 自动设置。两轮限制不同时仍核对画面摘要及识别差异，但不计算性能差值。短片可用 `--predecode-mib` 隔离解码，长片建议先比较相同片段和相同输入摘要。

有小地图全局请求的帧会记录 `scoreMs`（词典查找与打分）、`groupMs`（按场景与网格合并排序）、`recoveryCycles`（工作线程周期，查询失败标记 unavailable）、`recoveryPairs` 和 `attemptedAngle`。前两项含对旋转图的重复检索，可能与 `coarseMs`、`verificationMs` 重叠。周期数不可直接换算等待时长。默认保留 350 毫秒截止时间，比较完整工作量需显式选择 `--complete-minimap-search`。

另有 `IMaoVisualRegression --tracking-memory <快照> <完整截图> <场景编号> <地图X> <地图Y>` 在同一进程初始化、并发跟踪、关闭三轮。以每轮局部与后台复核是否一致、缓存回到初值为判据。截图和参考区域由调用者指定，不验证坐标本身的真值，也不启动 WGC、OCR 引擎或界面。

## 看报告和对照

默认让 FFmpeg 与识别程序同时运行。排查特定画面的长时间等待时，可加 `--predecode-mib 128`，先将这段的所有采样帧读进回放脚本的内存，等 FFmpeg 退出再启动识别进程。参数只限制 BGR 像素缓冲，所需字节数为宽 × 高 × 3 × 采样张数。超过上限时，在启动回放前报错，不会自动减少样本或写入图片。2560 × 1440 录像每秒取两张，6 秒需要约 126.56 MiB。总用时仍含解码，报告中的进程 CPU 时间与工作集只统计识别程序。预解码和流式运行可以比对结果，计算性能差值要求两轮使用相同模式。

```powershell
python $tool $video --start 238 --duration 6 --profile map --predecode-mib 128
```

默认在 `out/perf-monitor/replay/` 下新建运行目录。用 `--output` 可指定一个尚不存在的目录。每轮生成中文摘要 `summary.md`、逐帧数据 `report.json`，保留设置、两个进程的日志和原始事件。不写入已有目录。以下示例使用同一组参数运行两次。

```powershell
$plan = @($video, '--start', '130', '--duration', '48', '--profile', 'mixed')
python $tool @plan --output out/perf-monitor/replay/before
python $tool @plan --baseline out/perf-monitor/replay/before/report.json
```

- 先检查采样计划、时间和每张 BGR 图的 CRC32。匹配后比较界面状态、检测结果、定位类型、是否命中、场景及中心坐标。默认坐标容差为零，`--tolerance` 按地图坐标单位设置距离。检测到变化会列出时间和字段并返回 3，供复查。相同结果返回 0。工具失败返回 1，命令用法错误返回 2。没有坐标真值，命中数不能证明定位准确。
- `comparison.delta` 为本轮减基线。识别结果发生变化或倍速、OpenCV 线程数、资源快照标识不同会跳过性能差值。对照时还需保持机器负载和实际资源一致，反复测几轮。查看 `effectiveSpeed` 了解实际节省时间，`lateSamples` 统计开始处理时已落后超过一个采样周期的样本。
- CPU 时间、工作集和提交峰值属于识别测试进程，包含管道读取和像素校验。峰值含初始化，CPU 增量从资源就绪起算。`matAllocatedMiB` 统计就绪后由项目分配跟踪器观察到的二维 OpenCV 矩阵累计申请量，主要统计至少 64 KiB 的分配，排除映射文件和 ROI 别名。`matMiBPerVideoSecond` 以源片秒数作分母。`matPeakMiB` 是这类分配同时存活的最高值，不能再与进程峰值相加。
- 每个定位请求处理完再读取下一张。原速采样可以比较相同节奏下的处理耗时和分配。真实 WGC 捕获、异步丢帧、WinUI、OCR、GPU 争用和游戏帧率仍需实机确认。
- 识别器仍使用真实时钟。同像素重复运行也可能遇到搜索时间预算或候选有效期差异。先检查摘要中的未完成时间点，再查逐帧 `match` 中的 `searchIncomplete`、`globalMs`、`verified`、`total` 和 `budgetExhausted`。小地图的 `searchIncomplete` 表示搜索被中断，未记录该字段的旧报告无法据此判断原因。
- 大地图表格累计各次请求的缩放、检测、描述、排序、准备候选、建索引、搜索和几何验证时间。每个数值统计实际经过的时间。多个线程同时工作时，进程 CPU 时间可能更长。逐帧的 `groups`、`builds`、`cacheHits`、`keypoints`、`queryRows` 分别表示搜索组数、建索引次数、索引命中次数、提取的特征点数和参加匹配的查询行数。两轮搜索组数不同会跳过性能差值。
- 排查大地图限时造成的波动时，在第二次命令加 `--match-viewport-work`，必须配合包含搜索组数的 `--baseline` 和 `map` 或 `mixed`。只对大地图用基线的暂停组数代替两秒预算，未暂停的帧正常搜索至成功、歧义或所有候选用完。工具只传入每帧的暂停组数，重新计算所有匹配和坐标，还会对比查询量、索引和内点数。这个模式仅编译进回放程序，不能用来判断实际超时。评估实际限时表现时再去掉该参数重跑。
- 小地图检索的 `coarseMs` 表示初筛时间，`verificationMs` 表示候选核验时间。首轮核验中断时也保留已用时间。全局工作线程还可能尝试旋转恢复或使用之前的候选，因此两项之和可能小于 `globalMs`。相邻样本的 `memory.cpuSeconds` 和 `memory.pageFaults` 差值分别是整个测试进程的 CPU 时间和缺页次数。缺页包含软缺页，无法据此断定发生了磁盘读取。

### 小地图等量对照

在 `--profile mixed --speed max` 下，两次都加 `--complete-minimap-search`。每个小地图请求完成当前页及适用的恢复分支，保留每页候选数、几何核验和跨帧确认。候选提示有效期按录像时间判断，跳过后台搜索的 350 毫秒墙钟截止。回放进程仍有等待超时，未完成的恢复不计作完整数据。客户端及默认回放的截止条件保持不变。

```powershell
$fixed = @($video, '--start', '332', '--duration', '18', '--fps', '6', '--match-every', '3',
           '--profile', 'mixed', '--speed', 'max', '--complete-minimap-search', '--snapshot', $snapshot)
try {
    $env:IMAO_REFERENCE_MINIMAP_MATCH = '1'
    python -B $tool @fixed --output out/perf-monitor/replay/mini-ref
} finally {
    $env:IMAO_REFERENCE_MINIMAP_MATCH = $null
}
python -B $tool @fixed --baseline out/perf-monitor/replay/mini-ref/report.json --output out/perf-monitor/replay/mini-new
```

`$snapshot` 指向同一份激活的资源快照。包含大地图探测时可在第二次另加 `--match-viewport-work`。逐帧比较前台跟踪和后台恢复的描述符对数、候选页位置、旋转角度、核验数及识别结果。工作量有变化就跳过性能差值。后台线程周期数 `recoveryCycles` 只用于同机观察，采样失败会标注缺失。不能直接折算毫秒。实际限时模式另跑，两组不可混比。
