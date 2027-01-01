<!-- markdownlint-disable MD033 MD041 -->

<div align="center">

<img width="100%" src="Docs/images/readme/hero.webp" alt="IMao · 鸣潮地图工具" />

**IMao** 把库街区点位叠在《鸣潮》的大地图和小地图上，跑路线、查攻略、记进度都不用切屏。

<p>
  <a href="https://github.com/kahvia-d/IMAO/releases/latest"><img src="Docs/images/readme/download.svg" height="46" alt="下载 Windows x64 版" /></a>&ensp;
  <a href="https://github.com/kahvia-d/IMAO/issues"><img src="Docs/images/readme/issues.svg" height="46" alt="问题反馈" /></a>&ensp;
  <a href="README.en.md"><img src="Docs/images/readme/english.svg" height="46" alt="English" /></a>
</p>

<sub>Windows 10 1809+ (x64) · 自带 .NET · <a href="LICENSE">GPL-3.0</a> 开源免费</sub>

</div>

## 开始

[玩家指南](https://kahvia-d.github.io/IMAO-Docs/) · [常用操作](https://kahvia-d.github.io/IMAO-Docs/windows/controls/) · [路线导航](https://kahvia-d.github.io/IMAO-Docs/windows/routes/) · [常见问题](https://kahvia-d.github.io/IMAO-Docs/more/faq/)

1. 从 [Releases](https://github.com/kahvia-d/IMAO/releases/latest) 下载 `IMao-v<版本号>-windows-x64.zip`，解压到空文件夹。保留 `App` 目录，双击 **`IMao.exe`**。
2. 进入《鸣潮》大世界，在 IMao 的「点位筛选」里勾选想找的宝箱或采集物。
3. 点击首页的「开始探索」。回到游戏后，小地图通常会自动定位并显示附近点位。如果身处特征极少的地形暂时没定位上，按 <kbd>M</kbd> 打开大地图，等大地图上出现点位就算区域确认成功。

> [!TIP]
> 使用[云鸣潮网页版](https://kahvia-d.github.io/IMAO-Docs/windows/cloud/)时，先在首页点击「选择游戏窗口」，选中 Chrome 或 Edge 窗口后再开始探索。

<details>
<summary><strong>其它下载渠道</strong></summary>

- QQ 群 `1134594997` 的群文件提供免费完整包。
- [Mirror 酱](https://mirrorchyan.com/zh/projects?rid=IMAO)提供可选的付费加速下载与更新服务。

</details>

## 效果示意图

<div align="center">

<img width="100%" src="Docs/images/readme/route.webp" alt="地图上显示收集路线、已完成的点位和当前目标，右侧是小 i 的攻略提示。" />

<sub>乘霄山收集路线示意，右侧是小 i 的攻略提示。</sub>

<p>
  <kbd>F9</kbd> 开始或停止探索 &nbsp;·&nbsp;
  <kbd>F8</kbd> 查看当前目标攻略 &nbsp;·&nbsp;
  <kbd>Z</kbd> 标记完成 / 重叠选点
</p>

</div>

- **路径自动规划**：点大地图底部的圆钮，选择「路径自动规划」。框选点位后点击「生成预览」→「开始指引」，就会沿路线引导。
- **查漏补缺**：在地图工具台开启「查漏补缺」，筛选结果只保留已确认探测仪扫不到的点位。
- **图文攻略**：点击大地图上的点位或跑图时按 <kbd>F8</kbd> 查看图文攻略，公开攻略无需登录。图标重叠时，按 <kbd>Z</kbd> 从附近点位列表里选点。
- **快捷键、手柄与语言**：支持改键、Xbox / PlayStation 手柄以及中英文切换，点位可按中文名、英文名或 ID 搜索。
- **本地记录本与库街区同步**：进度默认存在本地，不同账号可用独立记录本。国服玩家还可绑定库街区账号双向同步。

<details>
<summary><strong>手柄、语言切换与库街区同步说明</strong></summary>

- **改键与手柄**：在「设置 → 快捷键与手柄」里修改按键或启用手柄，完整按键表见「帮助文档」第 4 节。
- **切换语言**：点击主窗口左下角的地球图标，重启后切换简体中文和英文。
- **库街区同步**：安装 [Chrome 或 Edge 扩展](https://kahvia-d.github.io/IMAO-Docs/sync/kuro/)并绑定国服库街区账号。首次同步会合并两边的完成记录，后续也会同步取消完成的操作，建议先点「预览同步」核对差异。详见[隐私说明](Docs/KuroMapSyncPrivacy.md)。

</details>

## 关于项目

IMao 由维护者独立开发和发布。欢迎通过 [Issues](https://github.com/kahvia-d/IMAO/issues) 反馈问题、提供复现步骤或提出建议。目前暂不接收外部代码贡献。

> [!NOTE]
> IMao 是免费开源的非官方社区工具，与库洛游戏及库街区无隶属或授权关系。工具通过识别游戏画面定位，**不读写游戏内存、不注入代码、不自动操作游戏**。项目无法保证第三方平台及反作弊系统的判定，请自行评估风险。

本项目基于 [IMao-Wuthering-Waves](https://github.com/Yepin2022/IMao-Wuthering-Waves) 继续开发，代码按 [GPL-3.0](LICENSE) 开源。点位和攻略来自[库街区《鸣潮》大地图](https://www.kurobbs.com/mc/map/)，第三方素材归各自权利人或作者所有。

[开发文档](Docs/README.md)介绍系统架构、地图规则、数据维护和版本发布。首次编译见 [Windows 构建指南](Docs/guides/Build_zh-Hans.md)。

<details>
<summary><strong>数据来源与致谢</strong></summary>

封面和示意图使用了 IMao 宣传片「手绘奇旅」与「小 i 带路」教程的画稿，图中路线按乘霄山的实际点位绘制。

IMao 从公开地图影像中提取视觉特征，生成地区定位索引。仓库和发行包均不含库街区原始地图瓦片。查漏补缺名录参考了 B 站 UP 主「又肝又氪ya」的视频。内容来源或署名如有疑问，欢迎通过 [Issues](https://github.com/kahvia-d/IMAO/issues) 联系维护者。

感谢参与开发、测试和反馈的玩家，以及以下开源项目：

- **图像识别与推理**：[OpenCV](https://github.com/opencv/opencv)、[Ultralytics YOLO](https://github.com/ultralytics/ultralytics)、[ONNX Runtime](https://github.com/microsoft/onnxruntime)、[PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR)、[Paddle Inference](https://github.com/PaddlePaddle/Paddle)
- **画面捕获与界面**：[Win32CaptureSample](https://github.com/robmikh/Win32CaptureSample)、[Dear ImGui](https://github.com/ocornut/imgui)、[Windows Community Toolkit](https://github.com/CommunityToolkit/Windows)、[WinUI](https://github.com/microsoft/microsoft-ui-xaml)、[WinUIEx](https://github.com/dongle-the-gadget/WinUIEx)
- **数据处理**：[nlohmann/json](https://github.com/nlohmann/json)

</details>

<img width="100%" src="Docs/images/readme/divider.svg" alt="" />

<div align="center">

<sub><a href="Docs/guides/Build_zh-Hans.md">从源码构建</a> &nbsp;·&nbsp; <a href="Docs/README.md">文档索引</a> &nbsp;·&nbsp; 玩家 QQ 群 <code>1134594997</code></sub>

</div>
