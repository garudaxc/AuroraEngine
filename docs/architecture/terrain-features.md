# 程序化地形的山脉、河道、道路与权重

在 Windows 运行 `CharacterSample.exe --demo terrain-valley` 可以从山谷总览切换到河道汇合处、山脊、俯视图和角色跟随。场景来自 [terrain-valley.json](../../dev/data/sample/character/demos/terrain-valley.json)。其中 `nodes` 下的 `components.Terrain` 是可直接复用的配方。[操作指南](../agent/skills/terrain-and-physics.md)包含单独生成、编辑和查询的示例。

## 山谷对照

Windows 的 CharacterSample 在 Alpine valley 选择 Watershed 或 Classic。切换会重载角色和场景，保留当前预设机位。命令行入口分别是 `--demo terrain-valley` 与 `--demo terrain-valley-classic`。两个入口共用同一份 JSON，只改变 Terrain 的 `landform_mode`。切回 Classic 时仍保留样例中的自然河床和多方向水力侵蚀。

`landform_mode` 默认为 `watershed`，未写此字段的配方重新生成时也使用新版。只有显式选择 `classic` 才会切换到对照算法。没有地貌特征且未启用独立侵蚀的地形跳过地貌处理，外部高度和权重图仍可直接使用。山谷使用以下三个阶段。

1. 将主脊同侧坡面的高差展开到更宽的范围。控制点约束主脊走向，`height` 控制抬升量级，`width` 控制山坡展开尺度，左右坡形分别受 `left_slope` 和 `right_slope` 控制。`branches` 调节初始山嘴间距，最终分叉由汇水和坡面演化决定。相邻山脉取较高的抬升包络，避免交界处高度翻倍。
2. 将已知河流路径作为内部排水边界，和地图边缘一起参与 Priority-Flood。按有效坡降为各点分配下游，逆序累积汇水面积。达到汇水阈值的溪沟按 Strahler 规则分级，同级支沟汇合时升一级。支流分区从下游向上游传播，主干继承原分区，汇水面积足够大的侧支获得独立分区。相邻分区的交界形成分水岭。
3. 以山谷 1024² 高度图为例，先在 129²、257²、513² 的端点对齐网格上逐级细化。每一轮重建排水关系，按从出口到源头的顺序，隐式求解面积指数 1/2、坡降指数 1 的 Stream Power 下切。山脊附近用原抬升面限制回退，邻格扩散和过陡坡面松弛使沟壁侧向退缩。跨级只传递高度变化，保留原始地形细节。每级使用水力迭代次数，最多 16 轮，水力关闭或强度为零时只提取沟网。最后按原分辨率运行配方指定的水力和热侵蚀。

流域阶段是地貌塑形，切掉的土方按输出流域处理。原分辨率的水沙搬运仍单独运行，`erosion` 和 `deposition` 只记录这个阶段。两张额外的 CPU 遮罩各占每格一字节。用 `channel` 查看流域阶段的沟谷强度，用 `divide` 查看分水岭。它们是地形诊断数据，具有空间平滑和坡面筛选，不能直接读作河流等级、实际水位或材质权重。自动生成的小沟不会全部被涂成河床，显式道路、河床与手绘材质的优先级不变。

## 构建顺序

1. 先加载原地形高度源，展开预设或执行原有 `height_ops`。新增的 `features` 独立于该数组，不会替换预设或移动旧噪声算子的种子索引。坐标沿用世界 XY，距离和高差以米计，Z 随节点高度偏移。
2. 在浮点米制高度场上塑造山脉。主脊使用分段 Hermite 曲线，左右侧使用独立的横断面指数。`classic` 由主脊采样派生支脊，按最大抬升量合并，同一山系的交汇处不重复累加。低频起伏控制山口，高频山脊噪声改变山坡。`watershed` 则采用上文的宽坡抬升。线段按扩展包围盒进入 16×16 格点的空间分桶。
3. 对 `profile: "natural"` 的河流先确定路径并刻出宽谷、河漫滩和浅槽，让地形引导汇水。在 `watershed` 下执行流域演化，再执行水力侵蚀和热侵蚀。旧预设里的 `thermal_erosion` 仍在原顺序执行，只有独立的侵蚀阶段参与冲刷和沉积遮罩统计。
4. 在侵蚀后的地形上完成自然河槽，再按原流程处理普通河道，最后建立道路。同一剖面模式下先处理自动河网，再按声明顺序处理手工河流。手工支流需要放在干流之后，采用相同剖面模式，末点对准干流控制点。道路与河道交叉时，改线或拆段。单值高度场无法同时表达桥面和下方河床。
5. 高度统一量化为 R16 并解码，供 CDLOD、Jolt 和查询复用。材质从该高度场的坡度、凹凸度和高程计算，也可从外部 RGBA8 权重起步。依次合成山体、冲刷、沉积、河岸、河床、路肩、路面。最后的 `splat_ops` 允许手工覆盖。

## 水文与河流

排水图的边界格子作为出口。临时 16 位排序键按 Priority-Flood 从低向高遍历，严格下降的格子选 D8 最大坡降方向，洼地和平坦区域保留较早出队的前驱。逆序累积上游格数。填洼只影响路由，原高度场保留洼地。

水力阶段将汇水面积的平方根、沿程坡度和强度相乘，估算可搬运泥沙厚度。按上游到下游顺序切削或沉积，侵蚀量受局部落差和网格尺度限制，流到边界的剩余泥沙可离开地形。每四轮重建排水图。热侵蚀按各方向的实际边长和休止角同步松弛坡面。最终汇水在人工开槽和修路之前计算。这里的 `flow` 是对数归一的汇水强度，不能当作实时流速。

`erosion.hydraulic.routing` 默认 `"d8"`，每格只向一个下游格搬运泥沙。山谷使用 `"mfd"`，在同一排水次序上按坡降平方将水量和泥沙分配给更低的邻格。平坦处向更早排出的格子分流，不用填洼产生的虚拟坡度冲刷。每轮限制局部堆积高度，再按米制格距对本轮高差做守恒扩散，避免单格土堤。自动选线和对外的 `flow` 仍使用 D8，便于沿确定的路线选出干支流。

自动河流从源点追踪到边界，或从汇水量大的出口反向找主干，按汇水面积选择支流。拟合前保留汇合格点。纵断面经过平滑及单调约束。主河与支流对齐水面参考高程，河底可以因深度不同而异。相邻 XY 点之差给出下游方向。此阶段生成河床、河岸和水面参考数据，不创建水面网格或实时水流。

- `profile: "uniform"` 为兼容默认值。手工河流使用指定宽深，自动河流的 `section_scales` 同时缩放宽度和深度。
- `profile: "natural"` 用沿程距离或汇水量、坡度和种子控制的空间变化分别调整宽深。弯道深槽向外岸移动，内岸形成缓滩。汇流时支流逐步接近干流参考面，每一阶段都在共同的输入高度场上计算各支下切量，平滑合并，避免重复开挖。`section_scales` 和 `depth_scales` 逐点乘以 `width` 和 `depth` 得到局部参考宽深。实际高度和覆盖率通过 `terrain.sample` 查询。

自然河流的 `riverbed` 和 `riverbank` 表示地貌范围。地表用相对参考面的高度、坡度、弯曲方向、冲刷沉积和多尺度噪声混合原地表、床沙、岸砾和岩石。新增的覆盖量和砾石比例各占高度格一个字节，仅在自然河道上分配，继续输出同一张 RGBA8 权重图。山谷示例还调宽了四层的 `height_contrast` 混合区间。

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
python -B tools/agent/compare_terrain_valley.py --character-sample $exe --renderer vulkan --out-dir tools/out/valley_compare_vk
python -B tools/agent/benchmark_terrain.py --exe $exe --renderer vulkan --out-dir tools/out/terrain_bench_vk
```

DX11 使用 `-Backend DX11`、`intermediate/windows/Release`、`Binaries/Character-dx11-release` 和 `--renderer dx11`。实景专项输出固定机位、道路首尾、侵蚀前后、四个材质通道和十二张独立遮罩的缩略图。

对照脚本在同一进程切换 Watershed 和 Classic，检查配方、太阳参数、视口和四个视图投影矩阵。每版输出四张 1280×720 无界面实帧和一份北向上的高度数据。默认在 512² 个格心采样，按场景太阳方向对高度梯度得到的法线着色，生成无材质明暗图，不计算投射阴影。报告中的 `mountains` 固定使用 Classic 的山地样本，筛选条件为 `mountain > 0.2` 且 `road + riverbed + riverbank < 0.01`。`own_mountains` 则按各版自己的遮罩统计。

基准每档启动独立进程，在 baseline 装载同一份地形和机位，记录同步请求耗时、各 CPU 生成阶段、进程峰值工作集与稳态帧耗。峰值包含应用和渲染器的开销。

专项的 `splat-rgba8.png` 是 256² 预览，第一行对应最小 Y，Alpha 存储第四层岩石权重。单通道灰度预览则采用北向上。要从当前地形导出原尺寸权重，沿每轴从最小坐标到最大坐标等距取 `splatmap_resolution` 个点，包含两端。用 `terrain.sample` 每批查询至多 4096 点，按行将四个 `splat_weights` 乘以 255 并四舍五入。导入时关闭 sRGB 和 Alpha 预乘。

基准默认预热 12 帧，采样 300 帧，每个请求步进 4 帧，给异步时间戳留出返回时间。设置 `--frames 300 --batch-size 300` 可测连续步进。`frame_ms` 包含主机步进和可能的等待，`gpu_ms` 只统计成功返回的 GPU 帧时间戳。读中位数和 P95 时也要检查各自的 `count`，特别是 DX11 无窗口模式。同步耗时每档只测一次，可用 `--resolutions 1024` 单独复测。
