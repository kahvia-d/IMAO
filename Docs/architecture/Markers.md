# 点位、筛选与完成记录

点位描述地图上的一个对象。它在地图上的位置、玩家能否看到它、当前记录本是否已经完成它，分别由地图数据、显示规则和个人进度决定。

## 官方点位的身份

[梦枢天罗运行时数据](../../Assets/KuroMap/runtime/itemsData_MengshuTianluo.json)中，基准奇藏箱的类别编号是 `qzx_02`。以下是[架构示例](Overview.md)中那只宝箱的部分字段。

```json
{
  "stateId": 912,
  "countryId": 1,
  "typeId": "qzx_02",
  "id": "1554300970761416704",
  "floorId": "",
  "level": "0"
}
```

| 字段 | 含义 |
|---|---|
| `stateId` | 地图平面，决定在哪里解释这条记录 |
| `id` | 这一个点的编号。跨进程传给 `pointId` 时保留完整数字字符串 |
| `typeId` | 物品类别，关联图标和类别筛选。同一类别可以有很多个点 |
| `countryId` | 上游国家标签。大世界内的[地区归属](../../map-regions/README.md)按位置计算 |
| `floorId`、`level` | 原始楼层信息。不要用屏幕高度或地形猜测替代 |

ID 可能超过 JavaScript 能精确表示的整数范围。按字符串或者无损整数读写。一个记录本里的官方点由 `stateId + pointId` 区分。例中即 `912:1554300970761416704`。换一套图标、改显示名称或移动地图，完成记录仍指向原来的点。

同一份文件还包含 `typeId=42601580` 的叶中匠，点位编号为 `1579301214954704896`。两者的 `stateId` 相同，切换类别筛选时可以只显示其中一类。

原生表示见 [ItemDatas 与 MapLayerIdentity](../../IMao-Core/src/Domain/MapData.h)。[身份索引](../../IMao-Core/src/Runtime/MarkerIdentityIndex.h)在收到点位命令时关联场景、类别和点位。

## 哪些点能显示

以一个尚未完成的宝箱为例。

1. 所在场景须已开放并成功加载。桌面筛选发送类别选择，见[筛选服务](../../IMao-WinUI/Services/FilterSelectionService.cs)。
2. [DrawItemBase](../../IMao-Core/src/ImguiDraw/Items/DrawItemBase.cpp)读取当前记录本的进度。查漏补缺模式还要匹配[不可探测名录](../guides/MarkerDetectabilityMaintenance.md)。
3. [分层规则](LayeredMapOpenness_20260927.md)确定地表、当前层和其他层各自的显示方式。图标可见不代表可以站在另一层把它标记完成。
4. 大地图和小地图分别选择落在当前视野的图标。发生重叠时，[布局代码](../../IMao-Core/src/Runtime/MarkerLayout.h)计算显示位置。展开组内成员不会改动地图坐标。

## 进度的归属

| 对象 | 保存方式 | 生命周期 |
|---|---|---|
| 普通官方点位 | [主记录本](../../IMao-Core/src/Runtime/MarkerCompletionStore.h) | 可以跨会话保留。库街区同步按账号绑定和区域处理 |
| 采集物、敌人 | [每日记录](../../IMao-Core/src/Runtime/FarmCompletionStore.h) | 本机 04:00 划分游戏日，独立于主记录本的上传队列 |
| 手绘路线的自由点 | [自由点记录](../../IMao-Core/src/Runtime/FreePointCompletionStore.h) | 归属创建它的路线，按类型长期保留或每日刷新 |
| 跳过的目标 | 当前路线的跳过状态 | 改变导航顺序，不改变点位完成记录 |

跨窗口操作要核对记录本、地图和点位。如果两条路线经过同一官方宝箱，在第一条路线上完成它，第二条也能读到进度。只跳过它时，第二条路线仍可以指向它。

相关设计见[记录本同步](../research/LocalAccounts_20260926.md)、[路线与合集](Routes.md)和[刷怪采集](../research/FarmMode_20260927.md)。
