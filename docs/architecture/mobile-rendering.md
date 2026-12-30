# CharacterSample 移动渲染参数

[Android 配置](../../dev/data/sample/character/mobile.cfg) · [性能档真机验收](android-character-performance.md) · [移植首轮数据](android-character-validation.md) · [场景渲染器](../../source/engine/Render/Pipeline/SceneRenderer.cpp) · [场景诊断](../agent/skills/scene-diagnostics.md)

Android 在首次创建设备前读取 `mobile.cfg` 的 `[ConsoleVariables]`。打包后检查启动日志中的已应用项数和跳过行。开发会话可用 `cvar.describe` 检查值和来源，用 `cvar.set` 临时调整，再执行 `render refresh` 和 `render stats --detail full`。以下参数在下一次相关绘制生效，单图的 `MapSize` 在创建阴影通道时读取。换场景后仍由场景组件决定请求哪些效果。

下表列出引擎默认值与 Android 的 1080p 性能档。内存按纹素和缓冲大小估算，不含驱动对齐、缓存、上传暂存和其他帧资源。帧耗时需在固定设备、分辨率和机位下测量。

## 分辨率和材质

CharacterSample 按 SurfaceView 实际宽高比请求短边 1080 的渲染缓冲，SM-G9730 为 2280×1080。触摸坐标按实际 Surface 尺寸换算。应用不修改系统分辨率。Android CharacterSample 和 Windows Vulkan 的 [Mobile Preview](mobile-preview.md) 共用 `GA_MOBILE_RENDER` 着色器和移动渲染策略。默认桌面档与其他应用继续使用各自的着色器。

保留 GGX、方向光和局部光、金属度、粗糙度、发光、主要法线、阴影、雾、天空、云和后处理。移动端环境漫反射取 4 项 SH，物理天空的镜面反射选最近一级。地形保留四层颜色和 ORM、权重和基础层细节法线，省略多层三平面采样。粗糙度连续变化和陡坡处可能更容易看到分级和拉伸。

- 无裁剪、无染色和几何特效、只绑定引擎默认贴图的常量材质自动选择纯色专用 PS。普通网格和实例化网格都保留逐像素光照。纹理、裁剪与顶点遮罩材质按实际布局选用保留相应功能的 PS。缺少可选程序时使用完整材质路径。
- 匹配的全分辨率偶数视口自动尝试用 Compute 实现 Bloom 预滤波。资源、视口或能力不满足条件时自动走像素通道。详见[移动性能采集与优化](android-performance-capture.md)。
- `r.GpuDriven.OccluderMinRadius=1.0` 让更多物体参与预深度，默认 2.5 米。收益随遮挡变化，场景简单时要留意额外的深度绘制开销。0.5 和 0.75 米会让 ridge 的前景实例参与自遮挡，原始验收要求下限为 2,000，本机取 1.0 米时达到该值。

## Forward+ 局部光

| CVar | 默认 | Android | 作用 |
|---|---:|---:|---|
| `r.ForwardPlus.Enabled` | true | true | 允许场景请求分簇光照 |
| `r.ForwardPlus.Low` | false | false | 默认档为 256 灯、32 像素、24 层，低档为 64 灯、64 像素、16 层 |
| `r.ForwardPlus.MaxLocalLights` | 0 | 128 | 视图内点光和聚光的总槽位，1–256 |
| `r.ForwardPlus.TileSize` | 0 | 32 | 屏幕分块边长，8–128 像素 |
| `r.ForwardPlus.DepthSlices` | 0 | 16 | 对数深度分层数，1–64。更细的分层可减少重叠包围球带来的额外像素计算 |
| `r.ForwardPlus.MaxLightsPerTile` | 0 | 4 | 每个 XY 分块的每个深度层最多保留 1–256 盏局部灯，0 取消簇内限制 |

`Enabled` 和 `Low` 沿用引擎默认值，移动配置只覆盖具体预算。总槽位、分块边长和深度层数用 0 跟随预设。每簇的通用位掩码大小为 `4 × (1 + ceil(总槽位 / 16))` 字节。2280×1080 下共有 72×34×16 个簇，128 槽位的位掩码为 9 个 R32F，约 1.34 MiB。当视图容量大于 16 且每簇预算为 1–4 时，自动使用紧凑索引。紧凑路径保留 4 个 8 位槽号及单独计数，按原槽位顺序累加，0 号槽有效。此时每簇 2 个 R32F，约 0.30 MiB。总灯表单独按容量分配，不受紧凑索引影响。

灯表每行包含 11 个 RGBA32F，保留 Box 投影灯的发射轴、包围球和局部阴影矩阵。第 4 列的 w 分量低 16 位为接收层掩码。移动端在高 8 位保存偏移后的优先级，整值在 float32 可精确表示的范围内。选灯按包围球拟合深度，覆盖发射点在视锥外但光束可见的投影灯。

在移动端，入表局部灯只有点光或聚光、没有局部阴影图时，优先在 CPU 上传前准备视空间边界和方向。使用紧凑索引时 PBR 直接遍历紧凑灯槽，四次 PCF 可额外使用专用 PS，其他 PCF 设置保留通用阴影算法。该路径保留接收层过滤、主光阴影与大气透射。其他视图走共享灯光迭代器，可用 `projectors` 验证投影灯、分层和局部阴影。

[选灯代码](../../source/engine/Render/Lighting/ClusteredLighting.cpp)先按优先级、相机距离整米分组和节点 ID 排出视图灯表。移动端将对数深度范围拟合至入表局部光的影响范围。每帧仍更新相机、灯光和材质。灯表内容、数量、投影、相机基向量、网格或预算发生变化会重新构簇。空表、资源重建和构建失败后也不能直接复用。场景颜色和深度每帧正常绘制。

[构簇着色器](../../dev/data/shader/dx11/cluster-build.cs.hlsl)先做球体相交和聚光锥排除。移动端每簇预算 1–8 盏时，超额候选按优先级、估算辐射度和槽位筛选。超过 8 盏的预算和桌面沿用视图顺序。估计值不包含表面法线、材质和视线，跨簇时仍可能跳变。128 盏入表和 128 盏实际可见需分别验证。

在 `night-lighting` 的第 2 机位对照 `pipeline.forward_plus` 的 `local_count`、`truncated_local` 和 `max_lights_per_tile`。前两项反映视图级选择。精确 GPU 回读开启时，`max_cluster_lights` 给出截断后的峰值，未回读时可为 null。用 `cluster_heatmap` 看候选灯密度，再逐灯开关比对受光区域。出现缺光时先将簇内上限设为 0 对照，再试 16、8 或缩小分块。缺少 HDR、计算支持、合适投影或分簇资源时检查 `fallback`，回退路径使用最多四个共享灯槽。

## 太阳阴影

| CVar | 默认 | Android | 作用 |
|---|---:|---:|---|
| `r.Shadow.CSM.Quality` | 2 | 1 | 0 单图，1 两级且最远 100 米，2 四级。场景需启用 CSM |
| `r.Shadow.Directional.MapSize` | 1024 | 继承 | 单图请求边长，宿主可覆盖 |
| `r.Shadow.Directional.MaxSize` | 8192 | 1024 | 单图和整张 2×2 图集的边长硬上限，32–8192，同时受设备上限约束 |
| `r.Shadow.Directional.PcfSamples` | 0 | 4 | 每级深度比较次数可选 1、4、9、25。0 沿用两级 9 次、其他 25 次 |

标准四级默认图集 4096² D32F，约 64 MiB。Android 两级共用 1024²，单级 512²，整图约 4 MiB。级联过渡区会采样相邻两级。先看 `pipeline.csm` 的 `count`、`tile_size`、`atlas_size`、`map_size`、`pcf_samples`。远处锯齿先缩短覆盖距离或提高尺寸上限，像素耗时高时比较 4 与 9 次。级联不可用时可回退单图，单图同样受限。检查 `pipeline.fallback.csm` 和 `pipeline.shadow_map` 确认实际结果。

## 物理天空和静态云

| CVar | 默认 | Android | 作用 |
|---|---:|---:|---|
| `r.Atmosphere.Enabled` / `Quality` | true / 1 | true / 0 | 标准档天空 192×108、空气透视 32 层、环境图面宽 64，低档分别为 96×54、16、32 |
| `r.Atmosphere.SkyWidth` / `AerialSlices` | 0 / 0 | 96 / 16 | 天空宽度 32–1024，空气透视层数 16–64，均取 16 的倍数。0 跟随预设 |
| `r.Atmosphere.ViewSteps` / `AerialSteps` | 48 / 12 | 24 / 6 | 天空积分步数 1–128，空气透视步数 1–64 |
| `r.Atmosphere.SpecularSamples` | 128 | 32 | 镜面环境卷积每纹素采样 1–256 次 |
| `r.Clouds.Quality` | 2 | 1 | 0 关闭，1 默认 1024×256、32/4 步，2 默认 2048×512、48/6 步 |
| `r.Clouds.Width` | 0 | 512 | 云图宽度 64–4096，取 4 的倍数，高度为宽度的四分之一 |
| `r.Clouds.ViewSteps` / `ShadowSteps` | 0 / 0 | 16 / 3 | 视线步数 1–128，向光步数 1–32。云图宽度和步数为 0 时跟随预设 |

在 `outdoor-lighting` 中，持续转动相机时优先看空气透视的分辨率和积分步数。改动太阳、天空采样或云层参数时单独测重建帧。静态云复用已烘焙图，单张 RGBA16F 云图由 8 MiB 降至 0.5 MiB，重烘时可能同时保留上一张图和候选图。单改空气透视步数或层数只更新空气透视。

用 `pipeline.atmosphere` 和 `pipeline.clouds` 对照实际尺寸、步数、`lighting_revision` 和 `bake_count`。物理天空不可用时可回退普通环境，静态云依赖有效的物理天空。查看 `fallback` 与 `cloud_fallback`，同时检查渲染错误。已运行的天空在后续更新失败时可能直接报告 `lighting_update_failed`。
