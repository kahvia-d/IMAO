# HUD 坐标的字符定位与分轴解码

PC 和 Pocket 共用 Spread14 识别器。程序先在原始坐标行里找每个数字、逗号和负号的位置，再按间距读数。日期的数字不会被拿来补全坐标。调用方仍负责判断[当前位置能否采用](CoordinateHandoff.md)。

## 读数流程

1. 平台按已验证的 HUD 布局截取文字行，保留左侧边缘。字符定位使用从左端开始、宽度为行高 13 倍的条带。高度不足 12 像素或取图不完整时拒读。不同长度的字符串保留原间距，统一缩放到 416 × 32。缩小图像时轻度平滑，减弱单个像素对局部对比度的影响。
2. [字符定位](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/Spatial/FieldSession.h)提取亮度细节、色差细节和粗亮度。网络输出各列的字符与背景证据、中心偏移、字距和重影分数。局部笔画和整行判断均参与校验。
3. [几何解码](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/Spatial/CoordinateFields.h)只用截至第二个逗号的字符拟合原点和字距。负号、逗号与数字有不同的宽度。首位缺失、负号证据不足且起点偏右、轴内缺字或重影无法消解时拒读。接受 XY 还需要在第二个逗号后看到符合间距的首个高度数字。
4. 高度用自身的连续字符和后方间隔确定。遇到间隔时，后续字符要足以排除高度中间漏字的情况。无需配置年份。高度末端模糊或复核不一致时可以只返回 XY。调用方应区分高度为零与没有高度。
5. 需要复核时，原来的 CTC 模型读取较窄的条带。若边界可靠，就遮去后缀。云增强模式在复核时对相邻行取平均，重影较强时改用整像素采样。高置信但复核无结果的候选最多再尝试两种视图。明确冲突会阻止重试，复核结果不能替换原坐标或补写符号。连续帧的镜像保护保留。

输入约定为十进制整数，X、Y 的绝对值各不超过 20000，Z 的绝对值不超过 5000。零不能带负号，多位数字不允许前导零。坐标范围、字体、HUD 布局或显示比例改变时，应在两端复测取图和读数。

## 构建与复核

[Spatial 目录](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/Spatial/)内的 `coordinate_fields.onnx` 随源码保存。[构建脚本](../../IMao-Core/src/Coordinate/IdentifyWorldCoordinates/Spatial/FieldModel.cmake)校验 SHA-256 并将模型编入原生模块。标准与云增强共用该模型，分别加载原有的 `coord_ctc_v1.onnx`、`coord_ctc_v2.onnx` 用于复核。保留原有 CPU 运行库、配置和命令行入口。

[几何测试](../../IMao-Core/tests/CoordinateFieldGeometryTests.h)覆盖位数、符号、年份、缺字和间隔。[原生测试](../../IMao-Core/tests/CoordinateFieldTests.cpp)通过实际识别入口检查生成的像素。在已有的 Release 构建目录里运行两个 `IMaoCoordinateFieldTests_*` 用例和 `IMaoCoordinateRuntimeTests`，再用[同帧回放](../guides/CoordinateReplay.md)检查真实截图。跨端同步时核对整个 Spatial 目录、几何和像素样本测试头，分别检查平台裁剪与资源加载。
