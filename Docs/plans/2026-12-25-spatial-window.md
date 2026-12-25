# 空间锚点 · 跨区域相机回放与本地预览

2026-12-25。本地分支 `codex/koutianguan-point-cloud`。接续 [12 月 24 日交接](2026-12-24-spatial-anchor-handoff.md)。本轮只刷新了 `out/map-test`，没有发布。版本号仍为 `2026.12.22.1`。现场有未跟踪的实验及原生源文件，应保留整个工作区。

## 为什么换相机估计

夜间机甲横幅和仪表曾占据大部分高对比度特征。把界面上的静止点当作地物时，优化即使残差很小，也可能完全看错俯仰方向。悬停和直线滑行时，单靠短窗口又缺少可观测的转角。只从角色航迹求坡度也无法描述横移、转身和垂直下落。

`IMao-Core/tools/MouseCamera/WindowTracker.cpp` 在后台按画面时间更新。WGC 只在开启预览时增加取样区，16∶9 画面归一到 890 × 384 灰度图。先排除角色、横幅和仪表，用双向 LK 和稳健旋转拟合追踪相邻画面。转镜时结合横向移动、画面绕光轴的旋转和小地图方向，静止转镜还会用较长间隔的地物对照。机甲大角度俯视另查左右仪表的一致位移。前飞依据仪表、速度和航向一致性选择视场角。

有足够视差时，取近两秒内最多十帧，联合求解相机姿态、坐标微调和临时特征逆深度。每次求解后丢弃三维变量。没有预建地图、逐区域训练、按目标查姿态或玩家巡场。画面连续时可短时沿用参考角，失焦、换场景、几何版本改变、跳变和长时间丢帧会重置。完全静止的陌生视角有时需要等正常移动或转镜才有精确投影，期间保留箭头和可靠高差。

`AnchorAlignment` 只修正与原始读数时间戳一致的绘制副本。与原小地图位移补偿互斥，沿用移动坐标 200 ms 上限，不向定位、路线推进或存档回写。整数坐标按符号向格子内偏移约 0.45 m，普通镜头有效枢轴比前飞低约 0.4 m。这是跨录像的经验估计，仍需验证其他坐标象限、角色和视距。航迹与姿态不一致时尤其要检查转弯、刹停和落地。

## 可复核结果

本机 `out/field-20261225/index.html` 可逐帧查看。标注在 `tools/SpatialPoseLab/field/references.csv`。N 为 02:26:36 新区雨夜，Q、C、B 为 00:05:07、23:35:52 和 22:50:25。21:09:45 的 A 也跑通了，但未计入箱体标注。N 的 4:35 和 4:45 是邻近箱体，保留原标注中心并单列 far。用另一实测箱体检验，两帧最小横向偏差分别从约 511 和 1034 px 降到 15 和 14 px。只有评分器使用目标坐标。

| 样本 | 录制版检出 | 新版投影 | 录制版 P50 / P90 | 新版 P50 / P90 |
|---|---:|---:|---:|---:|
| 新区两只箱体 | 49 / 126 | 111 / 126 | 131 / 538 | 34 / 129 |
| 旧区飞行 | 25 / 37 | 35 / 37 | 95 / 473 | 39 / 128 |
| 旧区地面 | 60 / 70 | 70 / 70 | 70 / 152 | 26 / 69 |
| 合计 | 134 / 233 | 216 / 233 | 79 / 515 | 31 / 99 |

误差为原画 2560 × 1440 上到人工箱体中心的欧氏像素距离。未检出或未投影不计距离，单独计入覆盖率分母。132 个双方有点的相同时刻中，新版 121 个更近，P50 从 78.1 降到 26.5，P90 从 515.8 降到 66.9。仍有 17 个时刻无点，最差约 252 px 在 C 的 1:49。每 11 秒清空全部状态的压力回放为 182 / 233，P50 / P90 为 33 / 97。优化输入降到 5 Hz、坐标延迟增到约 67 ms、绘制仍独立读取朝向时为 201 / 233，39 / 109。若连绘制朝向也滞后 100 ms，急转误差可超过 600 px。

这些是参与迭代的录像，不能当独立盲测。录制版取原覆盖层图像检测，新版为离线原生相机、坐标守卫及几何投影。没有重放用户鼠标、路线状态、后台调度、每次小地图配准或最终渲染延迟。实际帧率、跟手感和目标进出视野的回退次数留待新录像确认。优先看雨天强特效、直上直下、滑翔变向、贴近急停以及其他分辨率。

## 复算与测试树

先在仓库根执行 `. .\scripts\Enter-DevEnvironment.ps1`。预览缓存为 `out/build/direction-release`，需开启 `IMAO_SPATIAL_PREVIEW`。构建目标含 `IMao-CoreHost`、`IMaoWindowTrackerTests` 和仅离线使用的 `IMaoWindowReplay`。32 项原生 CTest 与 12 项相机 Python 测试通过。日志和最终 CSV 都在 `out/field-20261225`。

仅复算和查看已存结果可运行下面两条命令。

```powershell
python -B tools/SpatialPoseLab/field/score.py candidate restart lag
python -B tools/SpatialPoseLab/field/review.py candidate
```

完整重放需要本机原录像及已提取的传感器 CSV。帧缓存可重新生成，约 7.6 GB。`stream.py` 会拒绝覆盖同名缓存。每个时刻只输入画面、当前及更早的坐标和朝向。下例使用独立的输出前缀，不覆盖交付时的结果。

```powershell
$env:PATH="$PWD\x64\Release;$env:PATH"
$d='out/field-20261225'
python -B tools/SpatialPoseLab/field/stream.py N Q C B
foreach ($key in 'N','Q','C','B') {
  & out/build/direction-release/IMaoWindowReplay.exe "$d/$key.frames" "$d/recheck-$key.csv" 6 2 2
  if ($LASTEXITCODE) {throw 'replay failed'}
}
python -B tools/SpatialPoseLab/field/score.py recheck
```

主机 SHA-256 为 `730E2DDECA63462320BED7C782AAD80DE39EE71D4FE6FAEF0C773FAA86C0A203`。刷新材料和旧基线在 `out/field-20261225/deploy`，454 个程序文件核对差异为零。自包含与 resources.pri 检查通过。刷新后 WinUI 与 CoreHost 已重启并响应。下次刷新仍须遵守仓库的退出和整树核验要求。

方法参考包括 [Ceres 的 Schur 消元说明](https://ceres-solver.readthedocs.io/latest/nnls_solving.html) 与 [ICCV 2023 动态场景旋转估计](https://openaccess.thecvf.com/content/ICCV2023/papers/Delattre_Robust_Frame-to-Frame_Camera_Rotation_Estimation_in_Crowded_Scenes_ICCV_2023_paper.pdf)。本轮用已有 OpenCV 和本地原生实现，没有引入在线服务或新模型。
