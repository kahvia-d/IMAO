# 2026.12.26.1

## 路线导航提示（实验性）

沿路线探索时，游戏画面中的箭头会指向下一个目标。部分点位还会提示目标在上方还是下方，靠近时可显示相差多少米。场景锚点则会直接标出目标在画面中的大致位置。

- 导航提示默认关闭，可在「设置 → 实验性功能 → 导航提示」中开启。关闭时，地图上的路线仍会正常显示。
- 可选择「仅箭头」「仅锚点」「同时显示」或「混合显示」。「同时显示」会保留箭头，并在可用时显示锚点。「混合显示」优先显示锚点，锚点不可见时切换为箭头。
- 锚点目前仅支持部分点位。遮挡、快速转动镜头或定位不准时，锚点可能偏移或短暂消失。
- 本地 PC 客户端和浏览器版云鸣潮均可试用锚点。游戏画面的宽高比需在 16∶10 至 32∶9 之间，高度至少为 540 像素。云鸣潮画面延迟较高时，锚点可能跟不上镜头，可切换至「仅箭头」。

## 小地图与定位

- 减少了角色静止时小地图图标的轻微抖动，改善了移动时图标更新的流畅度。
- 修复了画面中的日期数字可能被误读为坐标的问题，减少了漏读负号或数字导致的定位偏差。

## English

### Route navigation cues (experimental)

While following a route, an arrow points toward the next target. For some markers, it also shows whether the target is above or below the player and, at close range, the height difference in meters. An anchor marks the target’s approximate position in the scene.

- Navigation cues are off by default. They can be enabled under **Settings → Experiments → Navigation cues**. Map routes remain visible when cues are off.
- The four modes are **Arrow only**, **Anchor only**, **Show both** and **Hybrid**. **Show both** keeps the arrow visible and adds an anchor when available. **Hybrid** shows the anchor first and switches to the arrow when the anchor is out of view or unavailable.
- Anchors are available for some markers. They may drift or briefly disappear when the view is obstructed, the camera turns quickly or position tracking is inaccurate.
- Experimental anchors are available on the PC client and during cloud play in a browser. The game view must be at least 540 pixels tall with an aspect ratio between 16:10 and 32:9. If streaming latency causes anchors to lag behind camera movements, **Arrow only** remains available.

### Minimap and position tracking

- Reduced slight icon jitter on the minimap while standing still and improved the smoothness of icon movement while traveling.
- Fixed an issue where digits from an on-screen date could be mistaken for coordinates. Missed minus signs or digits are now less likely to cause positioning errors.
