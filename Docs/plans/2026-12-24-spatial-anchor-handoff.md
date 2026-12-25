# IMao 空间锚点与高度导航交接

**现场快照 · 2026-12-24 · 本地预览 · 最后一次用户实测为 21:09:45 录像。** 本文给下一轮开发与验证使用。文中的状态、路径和数据对应这台 Windows 开发机。开始前先读仓库根 `AGENTS.md`，再核对当前用户消息、分支、工作区和测试树。本文记录技术判断，后续改动及验收以用户当次要求为准。

## 0. 接手先读这几段

- **用户要解决的问题**是跑图时能看着场景走，靠近目标就知道该往上爬、进山洞还是下到山脚。继续用原有直线导航和路线顺序即可。用户认为 20:13 版找到了有希望的方向，21:09 版更稳了一些，仍有拖滞、抖动和飞行时频繁切回箭头的问题。
- **保留的方向**是目标的实测世界 XYZ、玩家屏幕坐标 OCR、小地图相机朝向和多帧场景几何共同投影。利用水平转镜头校准俯仰，短时用光流跟踪。目标能可靠投影时画世界锚点，证据不足时保留简洁箭头和有把握的高差。不要把已经有效的镜头估计一起推倒重做。
- **最值得先验证的一步**是把空间锚点用的坐标读取从 SURF 定位循环中解耦。用户问到旧版限频，核查确认了调度耦合。现在实测 OCR 每秒约 3.62 次，移动坐标直接显示期限 200 ms，单次推理中位数仅约 1.2 ms。先对照 10 Hz，再看 15 Hz 的增益和代价。**截至交接只做过离线采样模拟，没有改高频 OCR 代码、没有把这个方案刷到客户端。** 这轮用户只要求交接。等用户布置下一步后再动代码。
- **别丢现场。** 工作区 `C:\Dcode\WWMAP-TOOLS`，分支 `codex/koutianguan-point-cloud`。HEAD `a145610` 保存初版箭头和高度导航。之前的 `ddc0959` 是叩天关点云实验。后续空间锚点、视觉俯仰、测量工具、XYZ 表、运动补偿、防抖及相关测试均有本地未提交改动，含未跟踪文件。不要用重置、清理或仅检出 HEAD 的方式续接。仅有 Git 提交无法恢复当前预览和录像实验。
- **版本与现场身份。** [Version.props](../../Version.props) 为 `2026.12.22.1`。预览是编译开关，版本号区分不了几轮实验。交接核查时 `out/map-test`、`out/jitter-client/program`、`x64/Release` 三处的 `IMao-CoreHost.exe` SHA-256 均为 `DD840E3726CEA39063FA541BA74FB45DEB9D9865D460381B3E402D3543CF521C`。这只证明三个主机文件一致。上轮整树核验 454 个程序文件，`differing=0`，已重启供用户录制。进程状态随时会变，接手重查。没有发布线上版本。

**快速阅读顺序**　先看第 4 节的录像和数据，再看第 5、6 节的调度和下一轮实验。读代码看第 3 节，找文件、构建和交付看第 7、8 节。原理资料在第 9 节。

## 1. 用户目标和已搁置的分支

同一个 XY 可能同时对应山顶、洞内和山底。游戏有分层图的区域，IMao 已能按楼层显示。真正棘手的是没有分层图、地形却有立体结构的地方。玩家自己会找路，能辨明方向、距离和上下关系就有很大价值。无需把地形网格、可行走表面或自动寻路设为前置。

用户最初用能指示上下左右的球形罗盘描述想法，试过后更偏好简洁、能融入视野的提示。初版采用固定画面位置的相机相对箭头。第二次尝试加了椭圆位移和动态侧倾，用户觉得不如初版，已撤回，旧试验仅留 `out/direction-rollback/motion.patch`。随后转向方案 C，在画面里让一个小菱形和距离跟着目标走。**体验目标是参照场景时稳定跟手，停下后对准，玩家转身、奔跑、飞行时仍能读懂。** 不能只追求屏幕上的标记自身平滑，也不能靠延长旧读数寿命维持假稳定。

另有一条用户十分在意、后来明确暂缓的需求，即老玩家一次性找出历史漏收的宝箱和潮汐之遗。此前检查了本机约 13 个月文件、领取前后快照、退出后记录、进入大世界、传送与实时日志。明文配置能佐证服务器有领奖记录，仍未找到可可靠恢复逐点历史进度的本机清单。3.4 前后本机主日志格式变化，不能用 4.0 辅助日志的缺失推断未领取。藏宝地、特殊玩法等游戏已可追踪，用户认为继续追 `AreaExplorePlayState` 收益低。详见 `out/height-coverage/progress-check/{game-files-progress.md,client-log-readability.md,chest-live-comparison.md}`。地图有静态实体与某个账号已领取是两回事。当前导航只依赖屏幕、输入观测和已生成的点位表，不需要读取游戏进程内存。录屏与日志留在本机。

## 2. 坐标来源、覆盖率和实测目标

### 2.1 从二维点位到精确位置

1. [叩天关实验](../../tools/KoutianPointCloud/local_scene.py) 离线读取本机场景中可校验的明文实体放置记录。基础数据与补丁合并，单位从厘米换成米。实体点云可做空间分布和距离对照，不能据此推断连续地面、碰撞或可通行性。早期预览在 `out/koutianguan/index.html`。
2. 以现有 IMao 点位 ID 为单位，在同场景按同类、品质及水平距离匹配，优先取 2 米内双向唯一，放宽至 10 米的新增匹配单列待核。原始审计在 `out/height-coverage/all-points-z.csv`，汇总在 `all-z.md`、`coverage.md`、`all-types-z.csv`。ID 超过 JS 安全整数范围，跨脚本用字符串或 64 位整数，不能走浮点数。
3. [生成器](../../tools/MarkerElevation/generate.py) 产出 [MarkerElevation.inc](../../IMao-Core/src/Runtime/MarkerElevation.inc) 和预览用 [AnchorPositions.inc](../../IMao-Core/src/Runtime/AnchorPositions.inc)。前者记录厘米高程和质量，后者只给严格匹配保留场景实体的浮点 XYZ（米）。重新生成需核对本机游戏补丁版本、审计表和原始记录是否一致。日常构建直接用已有表。
4. [MarkerElevation.cpp](../../IMao-Core/src/Runtime/MarkerElevation.cpp) 检查 ID、地图、国家、类型、楼层及原目录 XY 对应的放置校验值，防止地图更新后错配。精确查询还核验高度和质量。运行时不要求玩家安装本地提取工具，也不会因存在场景实体而自动新增目录点位。

| 2026-12-24 审计范围 | 独立点位 | 2 米内双向唯一 | 放宽至 10 米新增 | 高度候选合计 | 进入当前精确 XYZ 表 |
|---|---:|---:|---:|---:|---:|
| 全部 9 张地图 | 27,126 | 12,486 | 3,483 | 15,969（58.9%） | 7,639 |
| 奇藏箱 | 2,788 | 2,081 | 471 | 2,552（91.5%） | 2,038 |
| 潮汐之遗 | 711 | 565 | 111 | 676（95.1%） | 564 |
| 上述两类合计 | 3,499 | 2,646 | 582 | 3,228（92.3%） | 2,602（74.4%） |
| 其中没有楼层标记 | 3,183 | 2,384 | 549 | 2,933（92.1%） | 未单列 |

精确表数量按 `AnchorPositions.inc` 中的 ID 与审计 CSV 逐条连接，奇藏箱四档合计 756 + 342 + 867 + 73，潮汐之遗三色合计 164 + 192 + 208。审计距离合格还会受类型推断、移动、冲突及特殊重力等因素筛选。当前高程表有 Near 7,639、Approximate 8,194、Conflicting 122、SpecialGravity 14。[Usable()](../../IMao-Core/src/Domain/MapData.h) 允许前两类做高差提示，精确锚点只接受 Near。运行时仍需目录校验、玩家坐标和相机通过检查。表内覆盖率不能代表屏幕显示率。

### 2.2 不要混淆几组现场样本

| 样本 | 用途 |
|---|---|
| 新联邦湖边朴素奇藏箱，目录约 (11452, −4959)，候选 Z 355.24 | 玩家在旁边截图约 (11452, −4957, 356)，后来已领取。与下一个点主要验证高度及收集日志。 |
| 水中紫色潮汐之遗，目录约 (11457, −4894)，候选 Z 121.60 | 玩家截图约 (11456, −4895, 123)，后来已领取。前两点见 `out/height-coverage/buffalo-uncollected.csv`，该文件是当时快照。 |
| 隧道紫色潮汐之遗，玩家约 (13604, −5171, 169)，以及怪客悬赏令 | 早期用来调查库街区目录遗漏和实体来源。悬赏令候选在 `out/height-coverage/bounty/wanted-posters.csv`。玩家说明 0/10 是小区域计数。 |
| **当前锚点基准箱**，IMao ID `1584545105550589952`，场景实体 `270755459` | 地图 8，朴素奇藏箱。目录 (11687, −5083)，实体 **(11687.81375, −5083.0915625, 340.6255078125)**。水平差约 0.819 米。在近处足以产生可见像素差。回放应使用实体 XYZ。 |

截图左下角是角色坐标。角色在目标旁一两米的交互截图只能佐证量级。角色坐标、箱体中心、实体原点和浮动交互徽标是不同的测量对象。

## 3. 当前预览的工作原理

### 3.1 整条数据流

```text
WGC 带时间戳的捕获帧 ─┬─ 小地图视觉定位 / SURF 与 OCR 接管逻辑 ── 地图位置、场景、路线
                      ├─ 坐标文字裁片 → CTC → NavigationHeight → 玩家 XYZ 与采样时间
                      ├─ 小地图扇形 → CameraHeading / RefineHeading → 相机水平朝向
                      └─ 上方场景灰度区 → LK 短时跟踪 + 水平转动校准 + ORB 恢复 → 俯仰
前台鼠标 Raw Input ───── 中键回正、滚轮行程、相邻视觉观测之间的俯仰增量
地图路线首个有效目标 ──── 目录 ID、质量校验、实体 XYZ
                                  ↓
已配准小地图相对位移 + 玩家坐标连续性 → 透视投影 → 水平短预测、阻尼 → 菱形和距离
                                  └─ 证据不足时调用基础方向箭头，必要时隐藏
```

入口在 [ImGuiOverWindows.cpp](../../IMao-Core/src/ImguiDraw/ImGuiOverWindows.cpp) 的 `anchorGameplay`、`anchorVision.Update`、`direction.Draw` 和 `anchorPacing.Fast`。相机估计和后续绘制会分别取最新捕获帧，需要记录帧号和时间才能判断是否同步。只有正在导航且成功附着的路径才调用绘制。[App.cpp](../../IMao-Core/src/App/App.cpp) 的 `PublishOverlayFrame` 为当前首个强调显示的导航点填写 `direction.itemId/target/player`。手绘、预览和路线后续点不等同于当前目标。

### 3.2 为什么水平转镜头是一次突破

仅靠鼠标积分，回正基准、游戏自身镜头调整、碰撞推近、灵敏度、切换场景和丢输入都会产生漂移。单帧视觉在天空、山体、雾、缺少建筑直线的画面里也可能找不到可信的重力方向。当前更有效的办法是观察转动前后同一批场景特征如何移动。

1. [VisualPitch.h](../../IMao-Core/src/Runtime/VisualPitch.h) 的 `PanRegion` 在 2560×1440 取 x=420…2200、y=120…500 的上方场景，缩成 890×190 灰度图。当前要求接近 16∶9 且高度至少 540。WGC 在预览活跃时按 `Vision::requested` 提供额外区域，见 [SimpleCapture.cpp](../../IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/SimpleCapture.cpp)。不要默认任意场景像素都已被复制。
2. [PanTracker.cpp](../../IMao-Core/tools/MouseCamera/PanTracker.cpp) 中 `MotionTracks::Advance` 使用金字塔 LK 前后向跟踪。将一批匹配点变成单位视线，随机取样剔除异常，用加权 SVD 拟合相机旋转。近似假设镜头无横滚，远景以旋转为主。此时 `R = B(pitch2)ᵀ · yaw(−turn) · B(pitch1)`，第一列可以消掉前一帧俯仰。水平扫动能提供绝对俯仰参考，纯竖向运动或静止缺少这个约束。
3. 小地图扇形给出独立的转向校验。约每 190 ms 才尝试一次关键帧校准。观测转角绝对值须在 2.5° 和 39° 之间，拟合转角至少 5°，与小地图差不超过 3°。还要通过内点数、横向跨度、误差等过滤。正常跟踪时用多次偏差的中位数缓慢纠偏，单次限制约 0.65°。最新有效回正有保护期。
4. [VisualPitch.cpp](../../IMao-Core/tools/MouseCamera/VisualPitch.cpp) 负责帧间俯仰跟踪。遮挡或快速转动后，`PanTracker` 可用 ORB 描述子查找先前已知视图，多份一致再恢复。同位置恢复历史会在角色位置变化或缺失时清空，因此飞行时能力有限。[AnchorVision.h](../../IMao-Core/src/ImguiDraw/Routes/AnchorVision.h) 用后台 latest-task worker，只保留最新待处理任务。过期、换场景、代次或画面几何变更时丢弃相关状态。用于绘制的视角需有内点、年龄 ≤150 ms、俯仰绝对值 <70°。
5. [AnchorMouse.h](../../IMao-Core/src/ImguiDraw/Routes/AnchorMouse.h) 在前台监听鼠标，灵敏度 50 的试验系数为每个计数 0.0466°，视觉更新之间再乘 0.86。滚轮按最远到最近约 45 格、每格 120 单位估算，启动默认最远，失焦等会遗忘。中键回正约等 1.6 秒，可给视觉估计初值。初次也可通过水平扫动起算。手柄 RS 是用户提出的对应操作，尚未验证右摇杆积分或手柄回正接入。独立测量工具曾经用户逐次授权自动滚轮，产品预览只有输入观测。过往 UAC 授权不延续到下一轮。

### 3.3 投影、稳定与回退

- 世界轴为东 X、南 Y、上 Z，角度基准见 [CameraHeading.cpp](../../IMao-Core/src/Coordinate/CameraHeading.cpp)。小地图扇形用来估计朝向，扇形开角等于实际水平视场角只是早期猜想。当前视觉路径采用 **水平 FOV 74°、回正俯仰 −7.5°** 的经验值。[SpatialAnchor.h](../../IMao-Core/src/Runtime/SpatialAnchor.h) 还有旧默认 68° / −10°，离线部分对照使用 −8°。三者用途不同，不要把旧常量当作当前视觉通路的最终值。
- `ProjectWorldAnchor → ProjectOffset` 用目标减玩家 XYZ，转到相机方向。水平焦距像素值为 `画宽 / (2 tan(FOV/2))`。枢轴比玩家坐标高 0.6 米，镜头后移量约 `6.3 − 5.6 × travel` 米，另有随缩放变化的小幅抬升。角色和摄像机原点不同，近处对误差更敏感。镜头碰撞、飞行、战斗变焦、角色体型、极端缩放和其他宽高比仍需单独验证。
- [NavigationHeight.h](../../IMao-Core/src/Runtime/NavigationHeight.h) 保留显示专用读数，要求置信度 ≥0.80、同场景同代次、时间和帧号递增、两次合理连续，最长新鲜期 600 ms。与视觉 XY 偏差超过 16 米会失效。数据不回写定位锁、路线完成或收集记录。
- `AnchorPositionGuard` 再检查连续性，移动时直接可用 200 ms，完全相同 XYZ 静止时放到 400 ms。水平位移检查为 `2 + 22 × Δt` 米，竖向为 `2 + 24 × Δt` 米，Δt 以秒计。**22 不是绝对速度上限**，固定容差和采样间隔共同影响判定。
- [AnchorMotion.h](../../IMao-Core/src/Runtime/AnchorMotion.h) 以已配准小地图位移补偿两次有效 OCR 间的 XY，保持 Z 和原始采样时间，最多延续 400 ms。要求捕获新鲜、附近有时间差 ≤65 ms 的配准样本，且满足 `1.5 + 22 × Δt` 等约束。无效 OCR 不可续命。这里已有相对位移补偿，和未来可能尝试的目标附近场景光流是两件事。
- [DrawDirection.cpp](../../IMao-Core/src/ImguiDraw/Routes/DrawDirection.cpp) 要求绘制帧新鲜、相机有效、朝向年龄 ≤100 ms。投影检查视线前方、三维距离 3…100000 米和画面安全边缘。没有几十米的常规上限。画出时 `AnchorLead` 只做水平短预测（54…90 ms，含采集年龄），`AnchorStabilizer` 用连续同向运动调节临界阻尼，纵向另有平滑。出现锚点时呈现目标约 60 Hz，超预算退回较低频率。呈现提速不会凭空增加坐标或相机样本。
- 箭头回退见 [DirectionCue.h](../../IMao-Core/src/Runtime/DirectionCue.h)。可靠和近似高度分别设置 5 米、12 米高差门槛，再按距离或仰角判断。近处可信时才显示米数。水平距离 <2.5 米可只提示垂直方向。镜头背向、出界及坐标不足应区分处理，有些情况下允许完全不画。不要让无效目标留在屏幕上。

## 4. 实验时间线与当前缺陷

### 4.1 录像索引

全部为 2026-12-24 用户本机录像。相对于 `%USERPROFILE%\Videos\NVIDIA\` 给出原文件名。下表时间对应文件名，不要用文件系统最后写入时间替代。各轮对照尽量保留原文件、轨迹和测试树，避免复用输出路径覆盖证据。

| 文件 | 当时要回答的问题、结果及证据目录 |
|---|---|
| `Wuthering Waves\Wuthering Waves 2026.12.24 - 17.12.36.01.mp4` | 原地转镜头，检查距离、朝向、FOV、投影。后续评测里记作 W。见 `out/anchor-distance`。 |
| `Desktop\Desktop 2026.12.24 - 18.24.48.02.mp4` | 用户对原方案失望，促成重新评估。后续记作 D。与 W 共用同一只箱子做 GeoCalib 和转镜头对照。见 `out/anchor-final`、`out/anchor-pan`、`out/pan-native`。 |
| `Desktop\Desktop 2026.12.24 - 20.13.25.03.mp4` | 接入水平转动校准及遮挡恢复后，用户第一次觉得方向对了。锚点与箭头反复交替，跟随不顺，另有一次卡顿。41…51 秒约 37 段箭头，与约 37 次 OCR 的周期相符。此前的那次卡顿没有唯一归因。见 `out/pan-field`。 |
| `Desktop\Desktop 2026.12.24 - 20.56.15.04.mp4` | 加入已配准小地图位移、水平预测和自适应呈现后，用户反馈稍好但抖得厉害。2,926 帧，1,531 组有效相邻帧。把新阻尼器用于旧录像已绘制轨迹，水平相对跳动 P90 从 39 降至约 15.2 px。这个数字属于离线滤波。见 `out/pan-jitter`。 |
| **`Desktop\Desktop 2026.12.24 - 21.09.45.05.mp4`** | 加入自适应阻尼后用户觉得有改善，仍不够丝滑，后半段飞行远处接近效果差。**当前实机基线**。2560×1440，60 fps，9,223 帧，约 153.72 秒。先打开 `out/pan-root/review.png`。 |

早期的最远、最近、中间缩放、水平和垂直鼠标实验在 `out/camera-mouse`、`out/mouse-camera`。用固定后移距离解释所有偏差行不通。目标越远，朝向和俯仰的角度误差仍可造成明显像素偏移。

### 4.2 哪条镜头方案值得保留

- 静止确认曾经失败，因为两次慢 OCR 的间隔已超过旧门槛。允许相同 XYZ 静止证据 400 ms，并保留移动 200 ms。离线 7.1…8.3 秒先确认再降频的模拟，旧方案约 8…9 次切换，新方案 0 次。没有因此放宽全局位置锁。
- GeoCalib 官方针孔模型及推理源码已经在 `out/anchor-final`，不要重新下载。W/D 取样 111 帧、三种配置，人工标注且 OCR 过关的 21 个时刻，1440p 的纵向绝对误差中位数，全图固定 74° 约 201 px、自估约 216 px、中心裁剪固定焦距约 148 px。见 `review.html`、`target-errors.csv`、`results.txt`。这是本场景端到端投影表现，不能单独推断模型俯仰角的真值误差。
- 对同一组标注，水平转动几何方案的原生 v3 在 21 个时刻有 19 个输出，其中 15 个误差 ≤30 px，有输出样本纵向绝对误差中位约 20.1 px。已核对 `out/pan-native/scores-v3.csv`。**这支方案值得继续**，但样本集中在同一地点和目标，缺失的两帧也要算进覆盖率。需要其他箱子、复杂地形和飞行的独立验证。

### 4.3 最新录像测到了什么

日志为 `%LOCALAPPDATA%\IMao-WinUI\Logs\events-20261224.jsonl`，对照区间本地时间约 21:09:46…21:12:19。`review.py` 用 21:09:45 为 0 秒，按秒对齐有约一秒误差。不要把单条整秒日志精确归到某帧。

| 观察 | 结果 | 能说明什么 |
|---|---|---|
| 地面 7…87 秒 | 渲染中位 58.6 fps，采集中位 27.8 fps，发布源帧中位约 4.49 fps，局部视觉跟踪约 5 次/秒 | 采集、定位、发布和呈现有各自的时钟。60 次绘制可能多次使用同一组旧输入。 |
| 数据年龄及成本 | 采集年龄中位约 37.5 ms，源帧年龄约 173.5 ms。画面构建约 0.68 ms，Present 约 0.13 ms。镜头跟踪每 5 秒峰值的中位约 15 ms，个别峰值 44…50 ms | 优先查时间差、估计误差和滤波延迟。没有足够证据说整机算力耗尽。窗口统计不能排除单次慢帧。 |
| 锚点相对游戏宝箱浮标的 X 偏差 | 49…87 秒，按第 7 节双置信度规则重算，1,916 帧，绝对误差中位 40.5 px，P90 93 px，连续帧相对跳动 P90 16 px | 之前更窄样本曾得约 39 px。后续统一掩码再对照。滞后拟合有数帧延迟且分段变化，不能用固定全局提前量解决。 |
| 静止偏差 | 69…71 秒浮标 X≈1078、锚点≈1031。151…153 秒接近目标 3…4 米，浮标≈1147、锚点≈1026 | 停下仍偏左约 47 px 和 121 px。稳定并不意味着准确。 |
| 理想输入对照 | `control.cpp` 用浮标 X 当理想观测喂同一预测及阻尼器。49…87 秒，28 Hz 加约 33 ms 延迟时中位偏差约 6 px，60 Hz 同延迟约 5 px，60 Hz 无延迟约 4…5 px | 渲染滤波只能解释一部分误差。该实验绕过真实相机与定位，不能拿来承诺实机像素精度。 |

**水平参考的限制。** 游戏自带宝箱图标会浮动，靠屏幕边缘可受 UI 约束，纵坐标不是箱体中心。X 也只作有条件的代理。评纵向时要标实体或约定的世界点，另算 UI 的人为上移量。不能把游戏浮标当生产跟踪目标，远处很可能根本没有这个浮标。

**很值得再查的静态误差。** 曾在相同帧固定最远镜头、俯仰 −8°、FOV 74°，试探把该象限的角色整数 OCR 改作 `X + 0.5, Y − 0.5`。旧筛选下 49…87 秒的水平中位偏差约 32.5 → 12.4 px，69…71 秒约 42.8 → 7.8 px，145…149 秒约 123.9 → 47.3 px，末段仍可差约 66 px。它是同帧重投影的假设实验，和表中的已渲染误差分开看。尚未证实游戏向零截断，也可能混有模型原点、相机横偏和朝向误差。不要直接写死半米偏移。

### 4.4 飞行为什么会退回箭头

| 录像秒数 | 观察及判断 |
|---|---|
| 87.8…103.7 | 常见目标在背后、出视野或镜头估计失效。有一个 5 秒窗口 matched=0、missed=138。缺少投影时箭头是必要的。 |
| 约 105…113 | 水平速度约 11.9 m/s，锚点几乎全程显示。 |
| 120…126 | 约 25.2 m/s，按画面识别锚点约 16.4%。 |
| 135.6 | 画面有标明 **119 m** 的锚点，见 `out/pan-root/badge8136.png`。常规距离上限解释不了大部分消失。 |
| 136…141 | 约 26.2 m/s，锚点约 23.7%。即使只看目标大致在前方的样本仍很低，期间有可用俯仰。 |
| 144…153 | 接近、减速和停下后约 92% 帧有锚点，末端仍有明显静偏，见 `badge9060.png`。 |

121…143 秒记录到 20 次 `fallback reason=position-guard`，当时坐标年龄中位约 207.5 ms，紧贴 200 ms 门限。此事件只在从锚点退出时打点，不能当成所有不可见帧的完整原因分布。`gates.cpp` 用平滑后的近似真值替代实机小地图配准，单独把速度系数从 22 放到 60 的乐观实验中，通过补偿的比例约 78% → 87%。这些数字和画面显示率不可直接横比。实际还有 OCR 异常、配准断裂、相机丢失、不同时间源、飞行镜头变化等因素。暂不建议单纯放开速度阈值。

## 5. OCR 为什么只有约 3.62 Hz

录像开始后约 4 秒，日志在 21:09:49 出现 `from=readout to=surf`，此后没有再交接到 OCR 主定位。7…87 秒内有 290 条 `coordinate-recognition`，其中 284 条有候选、6 条无候选，同段常规 `ocr-search-prior-submit` 为 0。CTC CPU 推理中位约 1.21 ms，P95 约 1.78 ms。3.625 Hz 是**完成推理的计数速率**，约 276 ms 是按该速率折算的平均间隔，不能等同于每个结果都成功发布，更不能当作单次推理耗时。

| 位置 | 当前机制和容易误解之处 |
|---|---|
| [CoordinateHandoff.h](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateHandoff.h) 的 `Cadence` | 保留了健康时 1000 ms、需要恢复 250 ms 的常规策略。健康时可能根本不请求常规 OCR。当前锚点额外读取有专用分支，不受这条 1000 ms 直接限制。 |
| [MinimapPass.cpp](../../IMao-Core/src/App/MinimapPass.cpp) 的 `Run` | 优先消费已有结果。OCR 接管或恢复时走常规提交。SURF 稳定时需有坐标文字、显示锁、新定位帧、前台小地图、同场景与可用目标，才走 `SubmitReadout(false, true)`。 |
| [MinimapReadout.cpp](../../IMao-Core/src/App/MinimapReadout.cpp) 的 `SubmitReadout`、`ConsumeReadout` | `heightOnly` 有 150 ms 最短提交间隔，受当前循环、在途请求及样本年龄限制。虽然仍叫 heightOnly，给预览的实际是 XYZ。结果核对请求、会话、代次、帧顺序、400 ms、无修正和 16 米视觉一致性等，再送给 NavigationHeight，不进入主定位 XY 接受流程。 |
| [App.cpp](../../IMao-Core/src/App/App.cpp) 的 `timerReady`、`cycleTime`、`waitOnCaptures` | 新图唤醒和定时 OCR 服务主要为 ReadoutActive 路径设计。稳定视觉主线按小地图节奏运行，结果完成也能唤醒，不能仅凭配置推算周期。均衡档有效视觉周期参数是 250 ms，日志的 `updateMinimapMs` 可能是原始设置值。 |
| [OverlayPacing.h](../../IMao-Core/src/Runtime/OverlayPacing.h)、[ReadoutWorkSchedule.h](../../IMao-Core/src/Runtime/ReadoutWorkSchedule.h) | OCR 主定位时实际用档位节拍，均衡 150 ms，流畅 100 ms，自定义另算。20 ms 是服务检查间隔。仅改设置里的 OCR 周期不会自动解决锚点分支。 |
| [IdentifyWorldCoordinates.cpp](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.cpp) 的 `Submit` | 共享工作线程对普通提交另有 100 ms 限制，对 `deadlineScheduled` 提交有 50 ms 限制。当前高度旁路没有独立的高频截止时间。调整一个常数仍会遇到其他限制。 |
| [LocalizationSignal.h](../../IMao-Core/src/Runtime/LocalizationSignal.h)、[App.cpp](../../IMao-Core/src/App/App.cpp) 的 `PublishOverlayFrame` | 完成信号会唤醒主循环，最新 XYZ 又随 OverlayFrame 发布。若直接加速共享请求，可能连带增加 SURF 工作，或推理变快但绘制仍取旧结果。要测完从捕获到绘制的全过程。 |

### 5.1 离线只改变取样率的结果

对最新录像的 30 Hz 重读序列，使用现有 `NavigationHeight` 和与当前源码核对一致的 `AnchorPositionGuard`。模拟不同采样相位和 1、2、3 个输入帧的送达延迟（约 33、67、100 ms），统计每个回放时刻直接有可用坐标的比例。

| 模拟采样 | 地面 7…87 秒 | 高速 121…143 秒 |
|---|---:|---:|
| 3.64 Hz | 64.2% | 51.5% |
| 6.67 Hz | 96.1% | 88.3% |
| 10 Hz | 99.4% | 95.0% |
| 15 Hz | 99.9% | 99.7% |
| 30 Hz | 100.0% | 100.0% |

**解释边界。** `ocr_cadence.cpp` 用抽样读数自己的 XY 作为 `Read` 的参照，省略真实视觉交叉核验、调度争用、配准补偿、镜头、投影和呈现。统计的是 guard 有值，可能含仍在有效期的旧值，未验证该值是否准确。规则取样也比真实调度理想。30 Hz 仅为离线参照，实机有效采集约 28 Hz。录像高速段每秒能观察到约 20…23 次经过基础筛选的相邻坐标变化，说明有更多信息可读。**不能把 99.7% 写成玩家能看到锚点的比例。**

## 6. 下一轮建议，尚未实施

### 6.1 优先做可撤回的坐标提频对照

**假设**　让锚点更早拿到真实的新 XYZ，可以减少跑动和飞行时的过期回退，缩小因位移造成的拖尾。静止偏差、纯转镜头延迟和相机失锁可能仍然存在。一次只改一个主要变量，先保持既有相机、运动模型、显示门槛、阻尼和目标表不变。

1. **先加能回答问题的诊断。** 按固定时间窗口汇总捕获、可用新帧、请求尝试、成功提交、推理完成、有候选、接受为 XYZ、发布、绘制实际用了新读数的次数。记录 `capturedAt → submit → done → consume → publish → draw` 的 P50/P95、帧号、重复使用数和丢弃原因。记录同帧朝向、俯仰来源和年龄、缩放、原始投影、相对位移补偿、预测后和最终绘制位置。区分主动越界、无目标、无高度、相机、朝向、源帧、OCR 拒绝、位置过期和配准补偿失败。避免每帧同步写大日志，诊断不可用要明确报告。
2. **把调度与定位权分开。** 仅在本机预览有效且确有精确目标时提高频率，跟随当前 `anchorGameplay`、场景、代次和目标有效性。允许视觉主线保持原节奏。无目标、暂停、切图或失焦时撤掉额外工作。正常 OCR 恢复和接管优先，若已有新鲜的合法读数则复用，避免为同一捕获帧重复推理。可从现有单工作线程的请求分类、定时唤醒和结果分发入手，是否需要另建工作线程留给实测。不要直接并发调用共享识别器。
3. **关键是结果能被立即消费。** 避免结果一到就让整个定位循环多跑一次 SURF，也避免只提频提交、仍等下一次低频 `PublishOverlayFrame`。可评估轻量服务分支或按会话、代次、场景、画面几何隔离的只读最新 XYZ 快照，明确唯一写入者。渲染线程不得直接并发访问主循环的可变 `NavigationHeight`。保留帧时钟、置信度、连续性、视觉一致性和过期拒绝，不复用上一局位置，不影响路线进度、不写收集状态。
4. **注意编译开关的范围。** [CMakeLists.txt](../../CMakeLists.txt) 中 `IMAO_SPATIAL_PREVIEW` 默认 OFF，按源文件列举定义。交接时列表含 App.cpp 等，但 **MinimapPass.cpp、MinimapReadout.cpp、IdentifyWorldCoordinates.cpp 没有自动获得这个宏**。不要在这些文件里加条件后只看编译通过。若调整编译范围，检查各翻译单元类布局一致，并验证 OFF 版保持原行为。
5. **逐级对照。** 现状 → 独立 10 Hz → 15 Hz。当前普通请求最短 100 ms，10 Hz 也会因帧相位和调度抖动达不到标称值。若要 15 Hz，需明确新请求类别的限流策略，不能把所有 OCR 请求一并提速。只有前两档仍有可测瓶颈时再评估更高频率。保持最新帧优先、至多有界待处理、不积压旧截图、不用重复样本刷新信任。
6. **防止提频放大误识别。** 同一段时间内相邻读数变多，固定每步容差、连续两次确认的时间跨度与速度判据都会随之改变。测真实误接纳、旧值持有、失锁与恢复时间。排查同一错误数字连读两次、整数边界往返、空白、弹窗、快速移动时视觉参照自身过期、停留后重新起步等情形。不能只看通过率。

### 6.2 实测与停止条件

| 场景 | 看什么 | 结果怎样影响下一步 |
|---|---|---|
| 同一箱子，镜头最远，灵敏度 50，角色静止，中键后等约 2 秒，左右扫动再急停、反向 | 比较锚点与箱子相对位移、转向延迟、急停过冲、横向和纵向静偏 | 静止转镜头时坐标不变。若仍滞后，优先对齐角度时间戳和相机估计。 |
| 约 40 米走到 12 米，再到 3…5 米，横向绕行和停步 | 每段水平绝对偏差 P50/P90、连续有效帧相对跳动 P90、最长丢失、每分钟错误回退次数 | 近处偏差随距离放大时查整数化、目标模型原点、相机枢轴和后移量。 |
| 低速与高速飞近，目标在前方、转身背向、重新进入画面 | 分别统计全部帧和应可投影帧的覆盖率，分解 guard、配准、相机、越界的原因和持续时间 | 若 XYZ 明显变新仍回退，再看飞行速度约束、俯仰与变焦。背向时出现箭头符合预期。 |
| 第二只宝箱或潮汐之遗、无可信高度目标、切图、失焦、遮挡、开关导航 | 跨目标串读、失效数据复用、自动恢复、常规箭头是否可用 | 不要只为一个箱子拟合。必要时选新的未收集样本，先确认当前目录和目标身份。 |
| 锚点开启与关闭、普通 SURF、OCR 接管、恢复切回 | SURF 实际次数、OCR 端到端年龄、CPU/GPU、渲染与捕获间隔 P95/P99、游戏帧时间、长帧和内存 | 若提频只增加工作量或误接纳，先解决耦合。优先保留最低有效档。 |

比较时保持同一分辨率、相同缩放基准和相似的动作，最好有一段不参与调参的新录像。原录像有旧覆盖层，离线滤波、重读 OCR 和实际新版客户端要分别报告。用户原始要求是体感跟手及方向可靠，没有指定数字验收线。不要把建议目标当成已商定的发布条件。

### 6.3 后续分支按证据选择

- **移动时丢失改善、静偏依旧**　验证游戏坐标取整方式，跨正负象限、双方向走过整数边界。把整数当可能的区间，结合高频小地图位移估计亚米变化，分别检查 XY 和 Z。对世界目标原点与期望标记点的关系单独标注。
- **纯转镜头仍拖滞**　对齐同一捕获时刻的朝向、俯仰和位置，保留原始与补偿后轨迹。若仍有必要，再做目标邻域场景光流实验。用附近稳定地物的高频相对位移跟踪屏幕落点，可靠的世界投影用于校正漂移。现有 LK 主要追踪上方远景的相机运动，这个候选方案则作用于目标邻域，采集区域也可能需要扩展。
- **防止离线实验偷看答案**　原生宝箱徽标、数字、IMao 菱形和箭头只能用于标注或评测。两端特征窗口都要避开这些 UI，排除角色、动态植被和粒子，不能靠画黑块制造固定边缘。强视差、遮挡、天空、无纹理、快速转身时降低信任或放弃，跟踪丢失不能无限积分。
- **高速飞行单独失效**　先分解相机、位置和配准失败，再评估速度自适应、缩放、碰撞推镜和飞行镜头。避免统一放宽所有场景的时间与位移限制。

## 7. 本机证据、复算与回归

下列 `out/` 内容大多不进 Git。**同机接续请先保留**，尤其是用户录像、校准样本、权重、当前测试树、分层资源入口、基线和用于对照的表。换机后不能指望仅凭仓库生成全部结果。若缺文件，先标明缺哪一层，能用现有 CSV 复算时不用重读全部录像。

| 目录 | 关键文件和依赖 |
|---|---|
| `out/anchor-final`、`out/anchor-pan` | `review.html`、`target-errors.csv`、`samples.py`、`evalpan.py`、`pan.py` 等。GeoCalib 已在本地。旧脚本可能包含本机绝对路径，先检查输入输出。 |
| `out/pan-native` | `prepare.py`、`summary.py`、`D-v3.csv`、`W-v3.csv`、`scores-v3.csv`、`python.log`、`jitter-ctest.log`、`stage.ps1`。历史重放路径用 `IMaoVisualPitchTests.exe --pan`，入口见 [VisualPitchTests.cpp](../../IMao-Core/tests/VisualPitchTests.cpp)。 |
| `out/pan-field`、`out/pan-jitter` | `pin.csv`、`glyph.csv`、`motion_compare.py`、`replay.cpp`，以及 `jitter.py`、`jitter.csv`、`evaluate.py`、`smooth.cpp`。各代 CSV 列定义不同，不能直接套最新列号。 |
| `out/pan-root` | 最新 `review.png`、`review.py`、`track.py/track.csv`、`feed.py/flight.cpp/sensor.csv`、`control.cpp/control.csv`、`gates.cpp/gates.inc/gates.csv`、`ocr_cadence.cpp/ocr_cadence.csv`。这里保存诊断实验，产品构建不会运行它们。 |
| `out/anchor-live/layers`、`out/jitter-client` | 本机刷新测试树曾用的分层资源来源与最近一次程序基线、候选、日志。`jitter-client/baseline` 是更换前的程序，`program` 是用于 21:09 实测的程序。 |

**最新脚本的约定**

- `track.py` 从 20:13:25 录像第 960 帧取模板，逐帧检测 21:09:45 的菱形、原生宝箱浮标和箭头。两份录像都要在。以 frame / 60 作为秒数，检测不到的帧不可把模板最佳匹配的坐标当真值。
- `feed.py` 复用 `out/anchor-final/samples.py` 的解码函数和本机 CTC 模型 `out/map-test/Assets/models/coordinate-ctc/coord_ctc_v1.onnx`。在原 1440p 上每隔一帧读左下角 `[1405:1438,32:362]`，另送小地图和上方场景给本机 `flight.exe`。输出 4,612 行数据，帧号为原录像偶数帧。俯仰回放没有同一时刻的真实鼠标事件，`pitch=-999` 表示缺失，不能视为客户端日志。
- `control.cpp` 是理想水平观测对照。`gates.cpp` 是速度门槛及理想配准对照。`ocr_cadence.cpp` 只看直接坐标检查。后二者引用 `gates.inc` 内复制的守卫，交接时 Real 部分逐字匹配当时 `SpatialAnchor.h`。以后改源码不会自动改这份快照，重编对照时保留旧基准。三个程序都按当前目录找 CSV，旧脚本可能覆盖同名结果。
- 日志可搜 `coordinate-handoff`、`coordinate-recognition`、`ocr-search-prior-submit`、`capture-cadence`、`overlay-motion`、`minimap-overlay-cycle`、`visual-local-tracking-time` 和 `anchor-preview` 下的 `tracking/fallback/cadence/slow-frame`。普通 OCR 提交日志没有覆盖全部 heightOnly 请求。

**最短只读复算**　从仓库根运行，依赖本机 Python 和 NumPy。第一项是实机画面横向误差，第二项是离线坐标检查。两者不要混成一项。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
@'
from pathlib import Path
import numpy as np
root = Path("out/pan-root")
t = np.loadtxt(root/"track.csv", delimiter=",", skiprows=1)
assert len(t) == 9223 and np.all(np.diff(t[:, 0]) == 1)
sec = t[:, 0] / 60
seen = t[:, 2] > .51
ok = (sec >= 49) & (sec < 87) & seen & (t[:, 5] > .72)
err = t[:, 3] - t[:, 6]
print("n, abs X p50/p90, relative jitter p90", ok.sum(),
      np.percentile(abs(err[ok]), [50, 90]),
      np.percentile(abs(np.diff(err))[ok[1:] & ok[:-1]], 90))
for lo, hi in [(120,126), (136,141), (144,153)]:
    print("observed anchor %", lo, hi, round(100*seen[(sec>=lo)&(sec<hi)].mean(), 1))
a = np.loadtxt(root/"ocr_cadence.csv", delimiter=",", dtype=int)
for lo, hi in [(7,87), (121,143)]:
    rows = a[(a[:,0]>=lo*60) & (a[:,0]<hi*60)]
    for period in [33,18,12,8,4]:
        sample = rows[rows[:,3] == period]
        print("guard %", lo, hi, round(120/period,2), round(100*sample[:,-1].mean(),1))
'@ | python -
if ($LASTEXITCODE) { throw 'Replay summary failed' }
```

## 8. 本机续接、构建与交付

### 8.1 只读检查和构建

从仓库根运行。先读当前 [构建指南](../guides/Build_zh-Hans.md) 和根目录指令。首次使用 Memorix 前，以实际项目根 `C:\Dcode\WWMAP-TOOLS` 调用 `memorix_session_start`，再搜索项目记忆。可按关键词和编号交叉检索，#36593 箭头回退、#37056 GeoCalib、#37204 转镜头、#37313 运动补偿、#37346 防抖、#45 跨会话操作手册。历史记录可能过期，当前工作区和实测优先用于确认现状，需求冲突请用户裁定。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
git status --short --branch
git log -3 --oneline
git diff --stat
git ls-files --others --exclude-standard -- IMao-Core tools
Select-String -Path out\build\direction-release\CMakeCache.txt -Pattern 'IMAO_SPATIAL_PREVIEW|CMAKE_BUILD_TYPE:'
Get-FileHash out\map-test\IMao-CoreHost.exe
Get-Process -Name IMao* -ErrorAction SilentlyContinue | Select-Object Name,Id,StartTime,Responding
```

交接时预览缓存是 `out/build/direction-release`，`Release` 且 `IMAO_SPATIAL_PREVIEW:BOOL=ON`。新目录须按本机构建流程配置并显式加 `-DIMAO_SPATIAL_PREVIEW=ON`。注意 [CMakeLists.txt](../../CMakeLists.txt) 内 `IMaoAnchorLK` 直接编译本地 OpenCV 4.11 的 LK 源码，`IMaoAnchorVision` 再链接到主机。不要切换到其他缓存后误以为预览已启用。

以下是之后**确有代码任务时**可用的增量构建和最小回归。交接这轮只读复算了第 7 节，没有重新构建或刷新客户端。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
cmd.exe /d /c 'call C:\VSBuildTools-Current\VC\Auxiliary\Build\vcvars64.bat >nul && cmake --build out\build\direction-release --config Release --target IMaoDirectionTests IMaoVisualPitchTests IMaoCoordinateRuntimeTests IMao-CoreHost --parallel 5'
if ($LASTEXITCODE) { throw 'Preview build failed' }
$env:PATH = "$PWD\x64\Release;$env:PATH"
& 'C:\VSBuildTools-Current\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' --test-dir out\build\direction-release -C Release -R '^IMao(Direction|VisualPitch|CoordinateRuntime)Tests$' --no-tests=error --output-on-failure
if ($LASTEXITCODE) { throw 'Preview tests failed' }
python -m unittest discover -s IMao-Core/tools/MouseCamera -p 'test_*.py'
if ($LASTEXITCODE) { throw 'Camera tests failed' }
```

上轮记录为 16 项原生 CTest 通过，另有相机实验 12 项 Python 测试通过。三项最小回归不能顶替完整门禁。扩大回归可从 `out/pan-native/jitter-ctest.log` 提取历史名称，先用 `ctest -N` 确认，再重建所有涉及的测试目标。不要只依靠会随配置变化的历史编号。找不到 OpenCV DLL 时可能出现 `0xc0000135`，先检查本进程 PATH。重点是 [DirectionTests.cpp](../../IMao-Core/tests/DirectionTests.cpp)、[VisualPitchTests.cpp](../../IMao-Core/tests/VisualPitchTests.cpp)、[CoordinateRuntimeTests.cpp](../../IMao-Core/tests/CoordinateRuntimeTests.cpp) 及交接、显示、捕获生命周期的现有断言。修复尽量做正反对照，别改原有断言迁就实现。

### 8.2 只有在用户要求测试客户端时才执行

1. **任何文件都不得动玩家安装 `C:\Dapps\IMao`。** 只更新 `out/map-test`。先让用户从托盘完全退出测试版，再检查相关进程。上一轮“已退出”只对应那次刷新。不能强制结束不明进程。测量工具的旧 UAC 和自动滚轮许可不复用。
2. 先确认本轮是否仍是纯原生改动。交接时 `x64/Release` 的托管文件比测试树旧，不能拿整个目录直接覆盖。此前核对了托管版本、来源和自包含状态，复用测试树的完整程序载荷与资源，仅替换暂存候选中的新主机，再由仓库脚本整树刷新。若托管或 XAML 有变化，按当前项目流程跑真 WinUI 构建与自包含发布，XAML 必须 `dotnet publish`。自包含要求 `--self-contained true`，检查 `IMao-WinUI.runtimeconfig.json` 的 `includedFrameworks` 和 `resources.pri`。不要用托管单测代替 WinUI 构建。
3. 纯原生路径在本机有已使用过的包装脚本 `out/pan-native/stage.ps1`。先阅读并核对当前版本、源提交、依赖、目录和 `out/anchor-live/layers`。每轮用新目录，保留上轮基线。以下是分步示例，**先停在 DryRun 核对差异**。复制的只有包装脚本，程序树由它组织并调用 [Refresh-MapTestBinaries.ps1](../../scripts/Refresh-MapTestBinaries.ps1)。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
$trial = Join-Path $PWD ('out\anchor-trial-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $trial -ErrorAction Stop | Out-Null
$stageScript = Join-Path $trial 'stage.ps1'
Copy-Item -LiteralPath out\pan-native\stage.ps1 -Destination $stageScript -ErrorAction Stop
pwsh.exe -NoProfile -File $stageScript -Mode stage
if ($LASTEXITCODE) { throw 'Staging or dry run failed' }
```

4. 核对基线逐文件一致、预期程序差异只有 `IMao-CoreHost.exe`、资源完整、客户端仍已退出，才在同一 PowerShell 会话执行下段。跨工具调用通常不会保留变量，需从刚建立的确切目录重设 `$trial`、`$stageScript`。任何检查失败先排查，不要手抄程序文件或对联接使用递归删除。

```powershell
. .\scripts\Enter-DevEnvironment.ps1
pwsh.exe -NoProfile -File $stageScript -Mode apply
if ($LASTEXITCODE) { throw 'Refresh failed' }
pwsh.exe -NoProfile -File $stageScript -Mode verify
if ($LASTEXITCODE) { throw 'Verification failed' }
```

5. 确认程序和相关资源逐文件核验 `differing=0`，再次 DryRun 无意外变更，主机哈希与本次暂存一致。之后从测试目录以正常方式打开 `IMao-WinUI.exe`，工作目录也设为该目录，按需等待用户确认系统 UAC。检查 WinUI、CoreHost 的进程和启动日志，确认未提前退出再通知用户实测。切勿把刷新测试版当成发版、推送或发布网站的授权。

## 9. 原理及参考资料

以下按解决的问题整理。外部资料提供原理与对照，本机的参数和实测结论以第 3 至 7 节为准。

| 要理解或排查的问题 | 阅读入口与本项目的联系 |
|---|---|
| 世界坐标怎样落到屏幕 | [OpenCV 相机标定与三维重建](https://docs.opencv.org/4.x/d9/d0c/group__calib3d.html) 的针孔投影、内外参。对照 `ProjectOffset`，先统一东、南、上和屏幕 Y 朝下的约定。 |
| 为什么远景水平转动能约束俯仰 | [OpenCV 单应性教程，尤其 Demo 5](https://docs.opencv.org/4.x/d9/dab/tutorial_homography.html) 介绍旋转相机的图像关系。实际第三人称相机会绕角色移动，近景视差会破坏纯旋转假设。本项目用视线旋转拟合和朝向校验。 |
| 怎样从多组视线估计旋转 | [Kabsch，1976，A solution for the best rotation to relate two sets of vectors](https://doi.org/10.1107/S0567739476001873) 讨论带权最佳旋转。可对照 `SolvePan` 的权重、SVD 和反射修正。随机采样、角度约束及阈值由本项目实现。 |
| 帧间如何跟踪、失锁如何复位 | [OpenCV 稀疏金字塔 LK](https://docs.opencv.org/4.x/dc/d6b/group__video__track.html) 与 [ORB 特征](https://docs.opencv.org/4.x/db/d95/classcv_1_1ORB.html)。先读 `MotionTracks::Advance`、`Absolute`、`Recover`，再查遮挡、误匹配、历史失效。在线 4.x 文档的版本可能高于本机构建的 4.11。 |
| 为什么不继续优先堆单帧模型 | [GeoCalib 官方论文实现，ECCV 2024](https://github.com/cvg/GeoCalib) 用于单图标定。结合 `out/anchor-final/review.html` 阅读模型设定、裁剪和误差。现有权重够复查，任何超过约 100 MB 的新下载先问用户。 |
| 已有定位、捕获、显示边界 | [视觉定位](../architecture/VisualLocalization_zh-Hans.md)、[坐标交接](CoordinateHandoffStability_20261016_zh-Hans.md)、[小地图叠加](MiniMapOverlayDesign_zh-Hans.md)、[位置外推历史](NoExtrapolationPlan_20261101.md)、[游戏帧耗分析](../GameFrameCostAnalysis_20260918.md)。这些是历史依据。预览里的位移和预测仅服务绘制，不能改变权威定位。 |

## 10. 给新对话的开场提示

> 请先读 `Docs/plans/2026-12-24-spatial-anchor-handoff.md` 和根目录 `AGENTS.md`，核对当前分支、未提交及未跟踪的空间锚点实现，再看 `out/pan-root/review.png`。我们认可水平转镜头校准俯仰的方向，最新基线是 21:09:45 录像的防抖版。下一候选是把绘制专用 XYZ 读取从 SURF 节拍中解耦，先验证 10 Hz，再判断 15 Hz。高频方案目前只做过离线坐标守卫模拟。请按我这次的具体要求继续，保留原有工作区和测试基线。
