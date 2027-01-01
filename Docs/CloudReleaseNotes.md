# 2027.1.2.1

## 小地图与定位

- 修复了跨年后部分玩家的小地图标记反复消失、定位状态频繁变为「正在恢复定位」的问题。
- 减少了角色移动或转向时小地图标记的闪烁，改善了开启 HDR 时的游戏画面识别。

## 地图点位与导航提示

- 布法罗山脉新增 **178 个点位**。新增 4 个筛选项，分别为怪客悬赏令、“海底谭”、蒺藜海胆和旧战之殇Ⅲ。
- 实验性路线导航的场景锚点新增对 **501 个点位**的支持，包括 471 个奇藏箱和 25 个怪客悬赏令。移动或转动镜头时，锚点跟随目标更及时。
- 修正了部分点位的名称和图标，补充了 25 条点位攻略的英文翻译。

## 局内 UI 重构

- 手柄模式是本次重构的重点，菜单布局、选中反馈和按键提示均采用全新设计。

## 分层地图与路线

- 跨楼层导航时，大地图和小地图会保留其他楼层尚未完成的路线点位。框选、套索和批量添加只选取当前楼层的点位。
- 修复了刷怪采集模式下，角色从目标正上方或正下方经过时，另一楼层的点位可能被误标为已完成的问题。
- 修复了探索时路线列表刷新可能清空批量选择的问题。

## English

### Minimap and position tracking

- Fixed an issue triggered by the change of year that caused position tracking to restart repeatedly and minimap markers to disappear for some players.
- Reduced minimap marker flicker while moving or turning and improved recognition of the game view with HDR enabled.

### Map markers and navigation cues

- Added **178 markers** in Sierra Buffalo and four new filters for Bounties and Oddities, “Abyssal Horror”, Caltrop Urchin and Scars of the Old War III.
- Experimental navigation cues now support on-screen anchors for **501 more markers**, including 471 Supply Chests and 25 Bounties and Oddities locations. Anchors follow their targets more closely as the character moves or the camera turns.
- Corrected names and icons for some markers and added English translations for 25 marker guides.

### In-game UI overhaul

- The redesign focuses on controller play, with new menu layouts, selection highlights and button prompts.

### Multi-floor maps and routes

- During navigation, the world map and minimap keep unfinished route markers on other floors visible. Box selection, lasso selection and bulk add only affect the current floor.
- Fixed an issue in farming mode where passing directly above or below a target could mark it as complete on another floor.
- Fixed an issue where refreshing the route list during exploration could clear selections made for a batch action.
