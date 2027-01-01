# 地图坐标与屏幕投影

一个地点可以同时有库街区原始坐标、游戏画面里的整数读数、定位用的地图像素和窗口中的显示位置。它们属于不同的坐标系。记录一组数值时要同时注明场景和单位。

## 先确定地图

库街区用顶层 `stateId` 区分坐标平面。IMao 在运行时用 `sceneId` 查找场景，再由场景定义取得原点和比例。两种编号不能互相代用。例如梦枢天罗对应 `stateId=912`、`sceneId=9`。地区归属还需要 `mapState`，见[地图地区](../../map-regions/README.md)。

[场景定义](../../IMao-Core/src/Coordinate/CoordinateStruct.h)内置每个场景的初值。[校准文件](../../Assets/KuroMap/scene-calibrations.json)中通过校验的结果可以更新原点和比例。[场景开放记录](../../Assets/KuroMap/scene-validation.json)另行决定独立场景能否启用。

## 游戏读数与定位地图

游戏画面中读出的 X、Y 是平面坐标。定位器使用地图图像上的位置。对同一场景，正向换算使用 [IdentifyCoorToImgMapCoord](../../IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp)，逆向使用 [ImgMapToWorldCoordinate](../../IMao-Core/src/App/App.cpp)。

```text
地图 X = 游戏 X × scale + originX
地图 Y = 游戏 Y × scale + originY

游戏 X = (地图 X − originX) / scale
游戏 Y = (地图 Y − originY) / scale
```

以大世界编译时的 `origin = (2474, 1957)` 和 `scale = 1.205` 为例，游戏坐标 `(100, −200)` 对应地图坐标 `(2594.5, 1716)`。反算应回到 `(100, −200)`。这是换算示例，实际定位还要验证场景和画面。

## 库街区数据与瓦片

[地区生成脚本](../../scripts/New-MapRegionRegistry.ps1)的 `Convert-RawToGame` 使用上游原始位置推导瓦片覆盖范围。这里减去的是上游原始坐标的偏移量，与上节 `originX`、`originY` 表示的图像原点单位不同。游戏画面上的整数读数已经完成单位换算，不能再除一次 100。

```text
gameX = (rawX − rawOriginX) / 100
gameY = (rawY − rawOriginY) / 100
tileX = floor(gameX / 850 + 1)
tileY = ceil(−gameY / 850)
```

取整方向决定了边界上的点属于哪块瓦片。地图图像的 `scale` 不参与瓦片编号。以上是制包脚本的计算口径，运行时对点位字段的单位转换另见 [KuroMapCoordinates.h](../../IMao-Core/src/Coordinate/KuroMapCoordinates.h)。

## 从地图位置到窗口位置

| 画面 | 投影基准 | 哪些操作会使旧结果失效 |
|---|---|---|
| 大地图 | 当前视口中心、窗口几何和缩放比例 | 拖动、放大、切换地图或窗口尺寸 |
| 小地图 | 当前可用的位置、小地图中心和场景对应的比例 | 传送、切换场景、小地图被遮挡或重新取景 |
| 景物上的路线目标 | 目标位置与高度、相机方向和视野 | 镜头运动、目标切换或深度不可用 |

[屏幕坐标实现](../../IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp)和[小地图投影](../../IMao-Core/src/Coordinate/locationCalculator/MinimapProjectionGeometry.h)处理各自的几何关系。屏幕位置只对当时的画面有效，不能用来生成点位身份。

## 校准与验证

场景内四处相隔较远的位置用于估算原点和比例。再用独立参考图验证从实际画面得到的地图位置。原点错误通常表现为同方向平移，比例错误往往随距离放大。仅在拖动或缩放中发生的偏差还要检查画面与定位结果是否来自同一时刻。

采样步骤见[场景校准](../guides/KuroSceneCalibrationSamples.md)。楼层、图标高度以及三维路线投影各有独立含义，见[分层地图](LayeredMapOpenness_20260927.md)和[空间锚点](SpatialAnchors.md)。

场景切换时分别检查地图原点、投影比例与小地图缩放。固定同一地点即可区分定位漂移和点位投影误差。新场景先用[独立参考图](../guides/KuroSceneCalibrationSamples.md)检查，再测实际移动。
