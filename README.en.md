<!-- markdownlint-disable MD033 MD041 -->

<div align="center">

<img width="100%" src="Docs/images/readme/hero-en.webp" alt="IMao · Wuthering Waves Map Companion" />

**IMao** adds KuroBBS markers, routes, and guides to Wuthering Waves, right where you play.

<p>
  <a href="https://github.com/kahvia-d/IMAO/releases/latest"><img src="Docs/images/readme/download-en.svg" height="46" alt="Download IMao for Windows x64" /></a>&ensp;
  <a href="https://github.com/kahvia-d/IMAO/issues"><img src="Docs/images/readme/issues-en.svg" height="46" alt="Feedback" /></a>&ensp;
  <a href="README.md"><img src="Docs/images/readme/chinese.svg" height="46" alt="简体中文" /></a>
</p>

<sub>Windows 10 1809+ (x64) · Includes .NET · Free, <a href="LICENSE">GPL-3.0</a></sub>

</div>

## Get started

[Player guide](https://kahvia-d.github.io/IMAO-Docs/) · [Controls](https://kahvia-d.github.io/IMAO-Docs/windows/controls/) · [Routes](https://kahvia-d.github.io/IMAO-Docs/windows/routes/) · [FAQ](https://kahvia-d.github.io/IMAO-Docs/more/faq/)

1. Download `IMao-v<version>-windows-x64.zip` from [GitHub Releases](https://github.com/kahvia-d/IMAO/releases/latest). Extract it into an empty folder and run **`IMao.exe`**, keeping the `App` folder next to it.
2. Enter the open world. In IMao, open **Filters** and select chests, gathering materials, or other targets.
3. On **Home**, click **Start exploring**. Back in the game, the minimap usually locates you and shows nearby markers on its own. In terrain with very few visual landmarks, press <kbd>M</kbd> to open the world map and wait until markers appear to confirm the region.

> [!TIP]
> For [cloud gaming](https://kahvia-d.github.io/IMAO-Docs/windows/cloud/), click **Choose game window** on **Home** to select Chrome or Edge before starting.

<details>
<summary><strong>Other download options</strong></summary>

- The full ZIP is available for free in QQ group `1134594997`.
- [MirrorChyan](https://mirrorchyan.com/zh/projects?rid=IMAO) offers an optional paid service for faster downloads and updates.

</details>

## Map preview

<div align="center">

<img width="100%" src="Docs/images/readme/route-en.webp" alt="An illustrated route with completed markers, the current target, and a guide tip from Xiao i." />

<sub>A route on Mt. Firmament, with a guide tip from Xiao i on the right.</sub>

<p>
  <kbd>F9</kbd> Start or stop exploring &nbsp;·&nbsp;
  <kbd>F8</kbd> Current target guide &nbsp;·&nbsp;
  <kbd>Z</kbd> Mark complete / pick nearby
</p>

</div>

- **Auto route**: Click the round button at the bottom of the world map and choose **Auto route**. Drag a box around your targets, then click **Preview** → **Start**.
- **Missables**: After using the Lootmapper, turn on **Missables** in **Map tools** to keep only selected markers it is known to miss.
- **In-game guides**: Click any world-map marker or press <kbd>F8</kbd> on a route to read an illustrated guide, with no sign-in needed. When icons overlap, press <kbd>Z</kbd> to pick from the nearby list.
- **Controls & language**: Remap keys, enable Xbox or PlayStation controllers, switch between English and Simplified Chinese, and search by English name, Chinese name, or ID.
- **Local profiles & KuroBBS sync**: Progress is saved locally with separate profiles per account. Mainland China KuroBBS accounts can also sync two-way.

<details>
<summary><strong>Controls, language, and KuroBBS sync details</strong></summary>

- **Shortcuts & controllers**: Open **Settings → Shortcuts & controller** to remap keys or enable controllers. See **Help → Controls** for the full list.
- **Language & translated guides**: Click the globe in the lower left and restart IMao to switch languages. For translated guides, select **Show Chinese original** to check the source.
- **KuroBBS sync**: Optional two-way sync requires a supported mainland China KuroBBS account. Install the [Chrome or Edge extension](https://kahvia-d.github.io/IMAO-Docs/sync/kuro/) and link your profile. The first sync merges completed markers from both sides, and later syncs can also undo completions. Select **Preview sync** to review changes first. [Privacy details](Docs/KuroMapSyncPrivacy.md)

</details>

## About IMao

IMao is developed and released by a single maintainer. Bug reports, steps to reproduce an issue, and suggestions are welcome in [Issues](https://github.com/kahvia-d/IMAO/issues). The project is currently closed to external code contributions.

> [!NOTE]
> IMao is a free, open-source community project independent of Kuro Games and KuroBBS. It locates you using the visible game screen and **does not read or modify game memory, inject code, or automate gameplay**. Consider the risks before use, as the project cannot guarantee how third-party platforms or anti-cheat systems will treat the overlay.

IMao builds on [IMao-Wuthering-Waves](https://github.com/Yepin2022/IMao-Wuthering-Waves). The project code is licensed under [GPL-3.0](LICENSE). Markers and guides come from the [KuroBBS map](https://www.kurobbs.com/mc/map/). Third-party content belongs to its respective owners.

The [developer documentation](Docs/README.md) covers the architecture, map rules, data maintenance and releases. Start with the [Windows build guide](Docs/guides/Build_zh-Hans.md). Both guides are in Chinese.

<details>
<summary><strong>Data sources and credits</strong></summary>

The banner and map illustration use artwork from the IMao film 手绘奇旅 and the 小 i 带路 tutorials. The illustrated route follows real marker locations on Mt. Firmament.

IMao extracts visual features from publicly available map imagery to build regional indexes. Neither the repository nor the release packages include original KuroBBS map tiles. The Missables list draws on videos by Bilibili creator 又肝又氪ya. Please contact the maintainers through [Issues](https://github.com/kahvia-d/IMAO/issues) with any attribution concerns.

Thanks to everyone who contributes code, tests releases, or reports issues, and to the following open-source projects:

- **Image recognition and inference**: [OpenCV](https://github.com/opencv/opencv), [Ultralytics YOLO](https://github.com/ultralytics/ultralytics), [ONNX Runtime](https://github.com/microsoft/onnxruntime), [PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR), [Paddle Inference](https://github.com/PaddlePaddle/Paddle)
- **Capture and UI**: [Win32CaptureSample](https://github.com/robmikh/Win32CaptureSample), [Dear ImGui](https://github.com/ocornut/imgui), [Windows Community Toolkit](https://github.com/CommunityToolkit/Windows), [WinUI](https://github.com/microsoft/microsoft-ui-xaml), [WinUIEx](https://github.com/dongle-the-gadget/WinUIEx)
- **Data processing**: [nlohmann/json](https://github.com/nlohmann/json)

</details>

<img width="100%" src="Docs/images/readme/divider.svg" alt="" />

<div align="center">

<sub><a href="Docs/guides/Build_zh-Hans.md">Build from source</a> &nbsp;·&nbsp; <a href="Docs/README.md">Docs</a> &nbsp;·&nbsp; QQ group <code>1134594997</code></sub>

</div>
