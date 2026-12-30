# 程序化地形的山脉、河道、道路与权重

在 Windows 运行 `CharacterSample.exe --demo terrain-valley` 可以从山谷总览切换到河道汇合处、山脊、俯视图和角色跟随。场景来自 [terrain-valley.json](../../dev/data/sample/character/demos/terrain-valley.json)。其中 `nodes` 下的 `components.Terrain` 是可直接复用的配方。[操作指南](../agent/skills/terrain-and-physics.md)包含单独生成、编辑和查询的示例。

## 构建顺序

1. 先加载原地形高度源，展开预设或执行原有 `height_ops`。新增的 `features` 独立于该数组，不会替换预设或移动旧噪声算子的种子索引。坐标沿用世界 XY，距离和高差以米计，Z 随节点高度偏移。
2. 在浮点米制高度场上塑造山脉。主脊使用分段 Hermite 曲线，左右侧使用独立的横断面指数。由主脊采样派生支脊，按最大抬升量合并，同一山系的交汇处不重复累加。低频起伏控制山口，高频山脊噪声改变山坡。线段按扩展包围盒进入 16×16 格点的空间分桶。
3. 先做配置的水力侵蚀再做热侵蚀。旧预设里已有的 `thermal_erosion` 仍在原顺序执行，两者可以叠加。只有新增侵蚀阶段参与冲刷和沉积遮罩统计。
4. 生成自动河网，然后按声明顺序雕刻指定的河流，最后建立道路。手工支流需要放在干流之后，末点对准干流控制点。道路与河道交叉时，改线或拆段。单值高度场无法同时表达桥面和下方河床。
5. 高度统一量化为 R16 并解码，供 CDLOD、Jolt 和查询复用。材质从该高度场的坡度、凹凸度和高程计算，也可从外部 RGBA8 权重起步。依次合成山体、冲刷、沉积、河岸、河床、路肩、路面。最后的 `splat_ops` 允许手工覆盖。

## 水文与河流

排水图的边界格子作为出口。临时 16 位排序键按 Priority-Flood 从低向高遍历，严格下降的格子选 D8 最大坡降方向，洼地和平坦区域保留较早出队的前驱。逆序累积上游格数。填洼只影响路由，原高度场保留洼地。

水力阶段将汇水面积的平方根、沿程坡度和强度相乘，估算可搬运泥沙厚度。按上游到下游顺序切削或沉积，侵蚀量受局部落差和网格尺度限制，流到边界的剩余泥沙可离开地形。每四轮重建排水图。热侵蚀按各方向的实际边长和休止角同步松弛坡面。最终汇水在人工开槽和修路之前计算。这里的 `flow` 是对数归一的汇水强度，不能当作实时流速。

自动河流从源点追踪到边界，或从汇水量大的出口反向找主干，按汇水面积选择支流。拟合前保留汇合格点。纵断面经过平滑及单调约束。主河与支流对齐的是水面参考高程，河底可以因深度不同而异。交汇重叠区保留较低的槽底。自动河流的 `section_scales` 与中心线逐点对应，乘以参考宽度和深度可还原各截面尺寸。相邻 XY 点之差给出下游方向。手工河流使用指定宽深。此阶段生成河床、河岸和水面参考数据，不创建水面网格或实时水流。

## 道路与精度

自动选线先排除已占用的河床及路肩净宽。无端点时，从种子选定的开放格寻找同一可达区域内的远端。指定端点时，用位置和入射方向作为 A* 状态，综合距离、坡度和转向代价。平滑后的路径重新检查河床冲突。人工和自动道路均沿线平滑原地面标高，约束中心线最大纵坡，再执行横断面切填、路肩及边坡过渡。纵坡约束作用于中心线，不保证路外边坡可通行。

建议窄路横跨至少 6～8 个高度格。格距等于世界边长除以分辨率减一。山谷示例在 512 米上使用 1024²，4 米路面约占 8 格。增大权重图分辨率可以改善插值，无法增加地形几何精度。高度和权重在 GPU 上各自按本纹理的尺寸对齐纹素中心。

## 资源和兼容性

- 四个地表权重仍用线性 RGBA8，压缩前按通道和 255 量化。Shader 会再次归一化并进行材质高度混合，CPU 的 `splat_weights` 表示基础材质权重。启用地貌覆盖时，外部权重需能在 CPU 解码，建议 RGBA8 PNG。旧配方的 KTX2 直传保留。
- 独立遮罩在高度网格上按需分配 R8，每张 1024² 占 1 MiB，2048² 占 4 MiB。每个格点另用 1 字节保存四种地貌对应的材质层号。遮罩之间允许重叠，`erosion` 与 `deposition` 分别累计，0.5 米饱和。材质覆盖复用原四层 Shader，不需要逐帧模拟。
- 生成时用地形修订号和世界位置共享一次 CPU 构建，渲染器、物理及 Agent 持有不可变结果。最后一个持有者释放后缓存不会保留大图。同步修改仅在候选成功后发布，异步修改在 `terrain.flush` 检查结果。需要立即获得物理结果的调用仍可能等待 CPU 构建。

## 复测

```powershell
.\build.bat -Modules "Engine,CharacterSample,FBXViewer,Tests" -Config Release -Backend Vulkan
ctest --test-dir intermediate/windows/Vulkan/Release -L cpu --output-on-failure
$exe = (Resolve-Path Binaries/Character-vk-release/CharacterSample.exe).Path
python -B tools/agent/aurora_cli.py verify --suite demo --scenario terrain-valley --renderer vulkan --character-sample $exe --out-dir tools/out/valley_vulkan
python -B tools/agent/benchmark_terrain.py --exe $exe --renderer vulkan --out-dir tools/out/terrain_bench_vk
```

DX11 使用 `-Backend DX11`、`intermediate/windows/Release`、`Binaries/Character-dx11-release` 和 `--renderer dx11`。实景专项输出固定机位、道路首尾、侵蚀前后、四个材质通道和十张独立遮罩的缩略图。基准每档启动独立进程，在 baseline 装载同一份地形和机位，记录同步请求耗时、各 CPU 生成阶段、进程峰值工作集与稳态帧耗。峰值包含应用和渲染器的开销。

专项的 `splat-rgba8.png` 是 256² 预览，第一行对应最小 Y，Alpha 存储第四层岩石权重。单通道灰度预览则采用北向上。要从当前地形导出原尺寸权重，沿每轴从最小坐标到最大坐标等距取 `splatmap_resolution` 个点，包含两端。用 `terrain.sample` 每批查询至多 4096 点，按行将四个 `splat_weights` 乘以 255 并四舍五入。导入时关闭 sRGB 和 Alpha 预乘。

基准默认预热 12 帧，采样 300 帧，每个请求步进 4 帧，给异步时间戳留出返回时间。设置 `--frames 300 --batch-size 300` 可测连续步进。`frame_ms` 包含主机步进和可能的等待，`gpu_ms` 只统计成功返回的 GPU 帧时间戳。读中位数和 P95 时也要检查各自的 `count`，特别是 DX11 无窗口模式。同步耗时每档只测一次，可用 `--resolutions 1024` 单独复测。
