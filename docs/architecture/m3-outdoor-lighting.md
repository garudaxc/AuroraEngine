# M3 室外光照、物理天空与动态环境光

**M3 实施方案 · 基线 `995a907` · Windows DX11 / Vulkan**

实现入口为 [SceneRenderer](../../source/engine/Render/Pipeline/SceneRenderer.cpp)，验收场景为 [outdoor-lighting](../../dev/data/sample/character/demos/outdoor-lighting.json)。[实机验收记录](m3-validation.md)列出实际运行环境、测量口径和已知限制。下表区分产品范围与需要校准的预算。

以工业货场为综合验收场景。正午跟随角色穿过吊机阴影，拉远相机检查山脊和级联交界。手动把太阳调到低仰角，观察天空、远山、箱体背光和金属表面的天空高光是否同帧变化。保持太阳不动，提高云量让厚云遮住太阳盘，检查地面和金属球受光保持不变。再降低太阳并点亮工作灯，逐一关闭局部灯检查受光范围。整个过程无需等待多帧收敛。

## 1. 范围与决策

| 已确认的选择 | 工程含义 |
| --- | --- |
| Windows 双后端，RTX 3060、1920×1080、60 FPS，保留低档回退 | 两端分别验收，整帧预算约 16.67 ms。先测现状，再分配增量预算 |
| 太阳 CSM，3D Clustered Forward+ | 一盏太阳投影。标准档 4 级，每级 2048²，共用一张 4096² D32F 图集，覆盖 300 m，每帧刷新。低档缩小。点光和聚光仅直接照明 |
| 物理天空、空气透视、动态漫反射 SH 与天空镜面 IBL | 共用太阳方向与能量。手动控制太阳，参数变化的当帧同步更新全部光照，接受编辑帧卡顿 |
| B2 静态体积云，仅影响可见天空 | 从地面、山坡仰视可见厚度、明暗和逆光银边。云不飘动。太阳或云参数变化时当帧同步重算，云不参与场景光照 |
| 取消 SSR | 只保留天空镜面 IBL。无场景反射通道、局部反射探针、平面反射或 RT 反射。无需为反射扩展 MRT 或采集额外表面数据 |

### 已实现的默认档位

下表对应当前实现。第 7 节保留设计预算与验收目标，实测数据单列在验收记录中。

| 项目 | 标准档 | 低档 |
| --- | --- | --- |
| 阴影 | 4×2048，300 m，5×5 PCF | 2×1024，100 m，3×3 PCF |
| 局部光 | 32×32 像素，24 个深度层，最多 256 盏 | 64×64 像素，16 层，最多 64 盏 |
| 天空和环境光 | SkyView 192×108，环境每面 64²，7 级 mip | SkyView 96×54，每面 32²，6 级 mip |
| B2 云层半球图 | 2048×512，主射线 48 步、向光 6 步 | 1024×256，主射线 32 步、向光 4 步，可关闭 |
| 空气透视 | 32×18×32 个体素 | 16×9×16 个体素 |

相对[总体路线图](outdoor-agent-roadmap.md)，首版暂缓接触阴影、远山高度场阴影、局部光阴影、近 RT 远 CSM 混合、自动昼夜、云层飘动、穿云视角、地表云影、局部体积雾、水体系统、GTAO、自动曝光与时域重投影。保留现有 Vulkan RTAO 和 RTShadow 专项。

## 2. 对现有代码的影响

| 已核对的入口 | 基线约束 | M3 处理 |
| --- | --- | --- |
| [SceneRenderer](../../source/engine/Render/Pipeline/SceneRenderer.cpp#L647) · [SceneFrame](../../source/engine/Render/Pipeline/SceneFrame.h) | 同步执行 Prepare、Depth、Shadows、Cull、Compose。阴影和主视图复用间接绘制参数 | 新能力由引擎按视图调度。样例只提供配置、机位和输入。阴影每级剔除紧接绘制，最后重建主视图可见集 |
| [SceneRenderExtractor](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp#L107) · [LightRig](../../source/engine/Render/Lighting/LightRig.h#L43) | 优先级先于灯型，第一盏可能是点光，当前只把前四盏写入灯常量 | 在截断前得到方向光和局部光的完整快照，单独解析太阳，保留旧四灯路径 |
| [HiZPass](../../source/engine/Render/Visibility/HiZPass.cpp#L152) · [预深度](../../source/engine/Render/Pipeline/SceneRenderer.cpp#L289) | 只有地形和遮挡体。常规深度，远平面为 1。半分辨率起始的 max 金字塔服务于剔除 | 分簇不依赖遮挡体深度，空气透视使用已有世界位置 |
| [HdrScene](../../source/engine/Render/PostProcess/HdrScene.cpp#L198) · [合成](../../source/engine/Render/Pipeline/SceneRenderer.cpp#L449) | 透明和粒子仍在 objects 回调内。FXAA 可能触发重绘。Vulkan 嵌套输出时[拒绝计算派发](../../source/engine/vulkan/VulkanPipelines.cpp#L202) | 全部计算工作在输出栈外完成。保留当前单颜色目标和回调顺序，在材质内应用空气透视 |
| [HdrSky](../../source/engine/Render/PostProcess/HdrScene.cpp#L167) · [背景着色器](../../dev/data/shader/dx11/studio-sky.ps.hlsl) | 当前按视线采环境 Cube 的 mip 0。[样例的 clouds.json](../../source/sample/CharacterSample/CharacterSample.cpp#L219) 用于[粒子密度](../../source/engine/Render/Particles/SceneParticlePass.cpp#L119) | 物理天空单独绑定 B2 半球图，保留旧背景和粒子路径。云图不写入环境 Cube |
| [环境重建](../../source/engine/Render/Pipeline/SceneRenderer.cpp#L138) · [StudioEnvironment](../../source/engine/Render/Environment/StudioEnvironment.cpp) | 既有环境失效会连带重建 HDR、地面、蒙皮。单改灯光也未必触发环境重建 | 静态环境保持原流程。物理天光按输入版本更新资源和绑定，避免逐帧重建整个 SceneLighting |
| [DX11 着色器反射](../../source/engine/DX11/ShaderAssetsDX11.cpp#L177) · [Vulkan 着色器反射](../../source/engine/vulkan/VulkanShaderAssets.cpp#L283) | DX11 图形着色器是 SM4，结构化缓冲读取仅在计算路径可用。常量反射限制数组 | 图形阶段用纹理 Load 和具名常量。计算阶段用 SM5 与对应 SPIR-V。打包工具同时校验两端布局 |

### 2.1 每帧数据与执行顺序

建议从 `ExtractedRenderScene` 构造只读 `ViewLighting`。保存相机、解析后的太阳、方向灯、局部光、环境版本、质量档及回退原因。每视图独立持有级联矩阵、分簇网格和屏幕纹理。可共享同一输入版本的天空卷积结果。设备世代、场景身份或视口尺寸变化时按依赖重建。

```text
模拟更新 → 场景提取 → 读取太阳方向和能量 → 按需完成大气 LUT、晴空 SH 和镜面卷积
  → 按需生成 B2 云图 → 校验并发布本帧所需资源
  → M2 遮挡体预深度 + 遮挡 Hi-Z（按需）
  → 逐级剔除并绘制太阳阴影 → 主视图 GPU 剔除 → 构建局部光分簇
  → HDR 天空背景（晴空 + 太阳盘，经 B2 合成） → 不透明材质（方向光 + 局部光 + 环境光，最后应用空气透视）
  → 透明与加法粒子 → Bloom → 色调映射 → FXAA → Overlay → 发布诊断
```

- 采用右手 Z 向上、米制。正向视深 `z = dot(P − eye, camera.forward)`，供级联与分簇共用。屏幕坐标采用像素中心、左上角 UV 原点、裁剪深度 [0,1]，HLSL 沿用行向量乘矩阵。禁止将非线性 D32 当作米数。
- 同一请求的 FXAA 重播复用太阳、灯表、卷积世代、云图和粒子状态。重新准备干净的主深度和颜色，保留 M2 遮挡结果，禁止重复推进模拟、重算环境或累计两份统计。
- 首先支持显式开启的全屏、单采样、HDR Lit 视图。FBXViewer 子视口及线框深度、DigitalHuman 专用材质和现有 ScenePlayer 场景保留原路径。未来宿主通过相同视图能力接入。普通旧场景加载不自动开启 M3。

## 3. 太阳级联阴影 CSM

### 3.1 级联划分和稳定性

建议基于 [Microsoft CSM 技术说明](https://learn.microsoft.com/en-us/windows/win32/dxtecharts/cascaded-shadow-maps) 与现有 [ShadowRender](../../source/engine/Render/Lighting/ShadowRender.cpp) 扩展。保留原单张阴影，新增 `DirectionalShadowFrame` 的多级数据。每级记录矩阵、有效起止深度、过渡区、世界纹素大小、深度跨度和 UV 变换。

1. 设 `n=cameraNear`，`f=min(cameraFar,shadowDistance)`。若 `f≤n` 则禁用并报告。分割端点 `dᵢ=lerp(n+(f−n)u, n(f/n)^u, λ)`，`u=i/N`，λ 初值 0.75。以正向视深选级，最后 10% 区间采相邻级再做 smoothstep 混合。下一级拟合时向前包含整个重叠区，末级平滑淡至全亮。
2. 从真实投影逆推每段视锥角点。按包围球固定光空间 XY 半径，保留 PCF 与取整保护边，中心以世界纹素为单位舍入。平移不改变半径。用太阳方位定义稳定的光空间坐标系，靠近天顶时用有界备用轴，检查绕天顶连续性。Z 只覆盖受光区和相关投影物，留出 bias 安全量。
3. 向太阳方向拉伸接收体形成候选区，长度按场景投影范围或显式上限约束。通过 [ExtractShadowOnlyModels](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp#L351) 和空间 BVH 查询屏外投影者，合并去重。不要用相机可见模型替代投影集合。场站吊机驶出镜头后地面阴影仍须存在。保留蒙皮、遮罩裁剪、普通实例、间接绘制与地形，远级联先不丢小物件。
4. 每级的世界纹素尺度独立驱动法线偏移，常量和斜率 bias 随深度跨度换算，保留原单图 bias 语义。调试视图分别显示级联编号、重叠区和最终可见度，避免用统一增大 bias 掩盖漏光。

### 3.2 阴影资源和执行

标准档每级 2048²，在单张 D32F 4096² 图集排成 2×2，共 64 MiB。近面 0.05 m、最远 300 m、λ=0.75 时分割约 19.09 / 40.41 / 81.82 / 300 m。每帧刷新四级。与路线图最初设想的深度数组相比，图集可复用当前单深度目标和 t4 Texture2D，省去分层 DSV 接口，但需要显式隔离相邻级的采样。

首次开启深度通道时清整图为 1，此后各级保留先前内容，Vulkan 沿用 [LOAD/STORE](../../source/engine/vulkan/RendererVulkan.cpp#L508) 并确保深度写入依赖与布局转换正确。为每级设置 tile 视口及裁剪范围。投影留至少 3 纹素保护边，按 tile 原点与宽高换算 UV，5×5 PCF 的每个 tap 限制在本级内。低档降为 2×1024²，使用 2048² 图集，缩短至 100 m，降为 3×3 PCF。

- [DirectionalShadowPass](../../source/engine/Render/Lighting/DirectionalShadow.cpp#L202) 每级先在输出栈外运行 `ShadowPass` Compute，随后开启本级深度通道并立即消费间接参数，关闭通道后才能开始下一级。检查上一轮间接读到下一轮 UAV 写的同步。完成全部级联再执行 MainView 剔除，禁用相机 Hi-Z 对投影者的裁剪。 [FreezeCulling](../../source/engine/Render/Visibility/GpuDrivenScene.cpp#L1103) 会跳过阴影剔除。冻结时保留主视图参数快照，阴影用独立的剔除缓冲或绘制后从快照恢复，不得把主视图的可见集当成任一级阴影候选。
- [TerrainRenderer](../../source/engine/Render/Terrain/TerrainRenderer.cpp#L1417) 现在复用一个地形投影实例缓冲。改为每级独立缓冲或不可变分段，覆盖 GPU 仍在读的在途帧。Vulkan 录制后不得覆盖已引用数据。按级联世界纹素选择地形 LOD，与近处可见地形核对接地误差。
- [接收端](../../dev/data/shader/dx11/directional-shadow.hlsli) 保留 b3/t4 语义，矩阵具名 `ShadowWorldToClip0…3`，分割值、偏移和尺度打包为 float4，防止常量反射拒绝数组。普通与遮罩投影、GPU 实例和接收者使用相同光空间基准。
- 显式 `shadow_mode=off` 或主太阳未开启 `cast_shadows` 时不绘制。兼容平地既有 `shadow_mode=rt` 且实际可用时不额外计算 CSM。地形等不支持 RT 的场景按请求回落 CSM → 原单图 → 关闭，报告原因。申请失败时整套降级，禁止混用跨帧级联。

## 4. 直接光与 3D Clustered Forward+

### 4.1 太阳和局部灯分开提取

1. 在当前激活且启用的灯中查找 `Environment.sun_node` 指定的方向光。未指定则取最高 priority 的方向光，同级按 NodeId 升序。显式引用失效时上报 `invalid_sun`，不借用点光方向。启用物理天空却无有效太阳时停用 CSM 与太阳直射，物理天空回退到稳定的静态环境，继续局部照明。
2. `L = normalize(direction_to_light)` 从表面指向太阳，遵循 [LightComponent](../../source/engine/Scene/SceneComponents.h#L128) 的负节点前向。主太阳排在方向灯首槽，另外最多 3 盏方向灯只作无影直射。方向光用 b9，全局计算一次。局部灯不再进入该循环。无方向灯时显式跳过旧的默认方向光分支。
3. 点光和聚光按影响球与相机视锥相交选入，不能只判灯中心。按 priority、距离和 NodeId 做稳定排序，优先级高者保留，超上限按顺序截断并报告。使用有界、可复现的距离分档缓解边界跳变。局部灯 `cast_shadows=true` 报 `local_shadow_unsupported`，不取消照明。旧场景保留原四灯排序与诊断。
4. 关闭 Forward+ 或簇计算失败时，若仍开 CSM 或物理天空，先固定太阳到 b9 首槽，再从其余可见灯补足四槽，不再绑定局部灯表。无太阳时不生成假方向光。所有 M3 能力关闭时完全恢复旧排序。

### 4.2 分簇和灯表

以 [Clustered Deferred and Forward Shading](https://diglib.eg.org/items/6342d4d6-5220-4376-a5c6-a153058f4a3c) 的三维分簇为基础，首轮按视锥生成保守网格，允许空簇有灯。避免在 M2 的不完整深度上做激进剔除。

- 标准档按 32×32 像素、24 层对数视深分割。1080p 为 60×34×24 = 48,960 簇，假设最多 256 盏可见局部光。令 `n=max(cameraNear,ε)`、`f=cameraFar`，`k=clamp(floor(log(z/n)×Nz/log(f/n)),0,Nz−1)`。CPU/CS/PS 共享参数。非透视视图未验证时回退四灯。尾格使用真实边界。
- 每簇由投影逆变换得到 8 个角点，求视空间 AABB。将灯变换到同一视空间，以光源 range 为球半径与盒求交，保守包含聚光的受光体，最终按现有 [multi-light.hlsli](../../dev/data/shader/dx11/multi-light.hlsli) 计算距离、锥角和衰减。用同一份量化后灯表做分簇与着色，必要时按位置量化误差膨胀球半径。
- 标准档局部光表 `t12` 是 4×256 的 RGBA32F 纹理，四个 texel 依次保存相机相对位置及类型、方向及半径、线性 RGB 及强度、内外锥余弦及 range 和预留字段。增量上传参考 [UploadTextureRows](../../source/engine/vulkan/VulkanResources.cpp#L368)。灯表和分簇共用 FP32 坐标，避免远处小范围光的相对位置被半精度舍入。两端扩展了 RGBA32F 动态行上传。
- 选择固定 256 位掩码，避免全局追加和单簇列表溢出。每 16 盏一组，每簇 1 个组存在掩码和 16 个成员掩码。CS 写 R32F UAV，整数 0～65535 按数值写入，PS 以 `Texture2D<float>.Load` 转回 uint，禁止按位重解释或线性过滤。纹理布局为 `(tileX×17+word, tileY+tilesY×k)`，共 1020×816，约 3.18 MiB，绑定 t13。低档 64 盏只需 5 个字，图宽按 tile 数乘以 5 计算。每帧完整覆盖有效范围，零灯时绑定空表并跳过派发。
- [ClusterBuild](../../dev/data/shader/dx11/cluster-build.cs.hlsl) 每组 64 线程共同计算 4 个簇，每簇 16 个线程各测试一组灯，再在组内归并存在掩码。边界无效线程仍参与同步。PS 跳过空组，按索引升序遍历有效位，避免依赖 SM5 位扫描指令。上限情形需测约 1253 万次球盒测试以及灯光高度重叠时的片元代价。若不达标，先加屏幕大块预筛，再决定是否改索引结构。
- 把 [模型](../../dev/data/shader/dx11/pbr-pixel-common.hlsli#L109)、[地形](../../dev/data/shader/dx11/terrain-cdlod.ps.hlsl#L197) 和[无限地面](../../dev/data/shader/dx11/infinite-ground.ps.hlsl#L76)的直射汇入同一函数，覆盖普通、蒙皮、实例和遮罩 PBR。主光使用 CSM，其余方向灯和局部灯无需采阴影。透明专用材质和自发光粒子不自动纳入受光面。验证第一到第四盏没有被重复计算。

## 5. 物理天空、空气透视、动态环境光与静态体积云

### 5.1 统一太阳与大气输入

采用 [Hillaire 的低维 LUT 方案](https://onlinelibrary.wiley.com/doi/full/10.1111/cgf.14050)组织地表附近的天空与空气透视。保留现有 `studio / outdoor / hdri` 语义，新增显式 `physical_sky` 模式。所有大气距离在边界处由米转千米。相机海拔来自世界 Z 与可配置海平面，局部地表采用固定 Z 向上，暂不处理轨道和全球漫游。

- 线性 RGB 单位沿用项目 HDR 约定。物理模式将 `Light.color × intensity` 解释为大气层外相对太阳辐照度，沿太阳方向采透射率得到场景参考海拔处的直射。太阳盘辐亮度按盘的投影立体角归一，保留独立曝光，限制极端值并报告溢出。不要将旧 `sun_radiance` 再乘一次。以中午灰球标定相对强度，不在旧材质中引入 lux 换算。
- 参考[论文表 1](https://diglib.eg.org/server/api/core/bitstreams/f17c98cb-60c8-4a58-b459-181dd009ef4e/content#page=3)换算到千米制，并把项目 Mie 单次散射反照率暂定为 0.9。地面半径 6360 km、大气顶 6460 km，Rayleigh 和 Mie 指数标高初值 8 和 1.2 km。Rayleigh 散射系数初值 RGB=(0.005802,0.013558,0.033100) km⁻¹，Mie 散射 0.003996、消光 0.004440 km⁻¹，非对称因子 0.8。吸收项可选臭氧层，密度在 10–40 km 间以 25 km 为峰，RGB 峰值消光 (0.000650,0.001881,0.000085) km⁻¹。预设为调试起点，提供密度倍率、地表反照率和海拔，不自由组合负系数。
- 相位约定为相机到采样点的方向与 `L` 点积，正对太阳时 Mie 前向峰最大。以球面求交截断至地面或大气顶，沿线积分光学厚度，透射 `T=exp(−τ)`，散射源包含单次散射、天空多次散射近似和地面反照。太阳落入地球遮挡时直射归零，保留沿途仍受光的暮光，太阳盘不写入环境卷积，避免重复出现太阳高光。

| 建议资源 | 内容及触发条件 | 验证重点 |
| --- | --- | --- |
| Transmittance 256×64，RGBA16F | 高度和天顶余弦到 RGB 透射率。气体、半径变化时重建 | 接地与掠射方向，日落地球遮挡，T 在 [0,1] |
| MultiScattering 32×32，RGBA16F | 高度与太阳天顶余弦。单位太阳能量下预积分多次散射，依赖前表和反照率 | 固定方向序列，用高采样 CPU 基准检查极端值 |
| SkyView 192×108，RGBA16F | 按太阳相对方位、高度角参数化，地平线加密。太阳、海拔、大气变化时更新 | 天顶奇点、地平接缝、太阳盘只由背景着色器绘入 |
| Aerial Perspective 32×18×32 | 视锥 XY 与非线性距离切片。一张 RGBA16F 2D 图集的上、下半区分别存 RGB 散射和 RGB 透射，8×4 片，每片留 1 像素保护边 | 投影、相机、太阳、大气变化时刷新。片内双线性、片间手动插值，近端 S=0、T=1，最远层覆盖相机远角 |

空气透视在现有 [ApplyAtmosphereFog](../../dev/data/shader/dx11/fog.hlsli) 位置分支。由世界位置、相机和投影求体素坐标，材质在直接光、间接光和自发光求和后执行一次 `C = T_rgb × C_surface + S_rgb`。物理模式不再叠原有指数雾。背景采 SkyView、绘太阳盘，再按 §5.5 合成云层，无需查场景深度。预乘透明只对散射项乘覆盖率，加法粒子仅乘透射。未适配的透明材质报告降级。非物理模式保留原雾和背景纹理。

### 5.2 间接光的数值契约

- 漫反射 SH 和镜面 IBL 只采样无云、无太阳盘的晴空，地平线以下按地表反照率和半球辐照近似。输入是各向环境方向场，不能直接拿当前相机截图卷积。以 [StudioEnvironment](../../source/engine/Render/Environment/StudioEnvironment.cpp#L73) 的 +X、−X、+Y、−Y、+Z、−Z 和向下行序生成 64²×6，使用固定采样序列。
- 对照 [DiffuseSphericalHarmonics](../../source/engine/Render/Lighting/DiffuseSphericalHarmonics.cpp) 做立体角加权、FP32 分组归约。实 SH 基顺序为 1、y、z、x、xy、yz、3z²−1、xz、x²−y²，各带缩放 1、2/3、1/4。已含 Lambert 卷积与除 π。动态九系数用光照表前九个 texel 供 PS Load，旧 b4 保留。恒定辐亮度的全天空输入在任意法线下应还原原色。
- 旧环境沿用 [environment.hlsli](../../dev/data/shader/dx11/environment.hlsli) 的 t6/s1 立方体。物理天空在独立 RGBA16F 图集中按六面和粗糙度存放 GGX 预滤结果。标准档 7 级，mip0 为原辐射，mip 1–6 采用 128 样本、V=N、`r=mip/(mipCount−1)`、`α=r²`、N·L 归一。用相邻两级线性插值。
- [AtmosphereLayout](../../source/engine/Render/Environment/AtmosphereLayout.h) 把 6 个面横排，按级别纵向堆叠，每面留 1 纹素保护边。标准档 396×142，低档 204×76。首行保留给 SH 和太阳透射。这样 [计算着色器](../../dev/data/shader/dx11/atmosphere-lighting.cs.hlsl) 可直接写入双后端支持的单层 `RWTexture2D`，无需改变逐面 UAV 语义。照明使用场景参考高度的晴空作为源，与写入图集分离。

### 5.3 手动控日与同帧同步更新

- 手动调日只编辑方向光的 `direction_to_light`、颜色和强度。用现有 `scene.set` 或一次 `scene.batch` 统一提交，支持撤销和重载。无时间轴、日周期、相位推演或后台追赶。一次请求中的多处编辑先合并成最终快照。
- 比较规范化输入键，而非只看 `EnvironmentDirty`。键含太阳 NodeId、世界方向、颜色、能量、气体与地面参数、照明参考高度、质量档和设备代次。灯的父节点旋转也应失效。太阳方向或能量变化时，在下一次显示该编辑的绘制内完成天空、太阳透射、空气透视、SH、全部镜面 mip、直射、级联和已启用的 B2 云图。太阳变化时可复用输入未变的基础积分表和云密度噪声。
- 相机变化时，每视图重算级联和簇。相机姿态、投影或海拔变化更新空气透视，海拔变化另更新 SkyView。选固定场景海拔作为局部照明参考，默认为海平面，独立于相机。全局 SH 与镜面图集按该高度另取全天空，不因角色跳跃重复卷积。太阳直射也在该参考高度采透射率，首版不处理山顶与谷底的照明高度差。
- 计算使用 [`recordInFrame=true`](../../source/engine/vulkan/VulkanPipelines.cpp#L575) 在输出栈外按依赖录制，避免逐面独立提交和等待。完成各张 LUT 后，按依赖写入 SH、镜面 镜面图集 和云图，插入 UAV 写到 SRV 读的依赖，再绑定到所有接收者。同步表示本帧画面必须使用完整新结果，无需 CPU 强制全设备空闲。严禁分帧发布、新旧混合或等下一帧才刷新。每次 `render.refresh`、截图、FXAA 重播复用已完成的版本。

### 5.4 资源发布和故障处理

1. 物理模式的 t14 光照图集首行前 10 个纹素组成光照表，0–8 为 SH，最后一项为地面太阳 RGB 透射与可见度。PBR 对太阳只乘一次该项，其余方向光和局部灯不乘。天空背景单独采 SkyView 和可选云图。光照表和环境 镜面图集 以同一方向和光色求值。
2. 按视图和设备代次管理候选资源，提前完成内存、Shader 和绑定检查。DX11 在计算写入前解绑冲突 SRV，绘制前解绑 UAV。Vulkan 校验目标格式支持 sampled/storage，写入后逐子资源同步到计算和像素读取。检查所有面的所有 mip 已完成。
3. 统一更新 [HDR 天空](../../source/engine/Render/PostProcess/HdrScene.cpp#L92)、[无限地面](../../source/engine/Render/Environment/InfiniteGround.cpp)、[蒙皮](../../source/engine/Render/Characters/SceneSkinnedPass.cpp)、[动态模型](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp) 与地形。延迟释放仍在使用的旧资源。失败则报告 `lighting_update_failed`，没有新版本的成功截图，可保留上一完整画面并明确标记 stale。首次初始化能力不足时，整套回退到旧静态环境与雾。
4. 检查点保存灯光、环境及云参数和种子，不保存 GPU 句柄。切场、恢复和设备重建时废弃旧身份的资源键，在恢复后的第一帧重建匹配光照。显式报告 `input_revision`、`published_revision` 与 `environment_rebuilt`，便于核对暂停状态。

### 5.5 B2 静态体积云预计算

**在参数变化时计算云体，稳定帧只采一张半球图。** 首版用于地面和山坡仰视。从场景固定参考点看出去，云体有厚度和自遮挡，转动相机能看到不同方向的云。相机平移、上坡没有近景云视差，山体通过后续不透明绘制遮住背景。镜头进入云层或从云上俯视超出本版范围。

**云形与光照**

1. 以场景照明参考海拔为视点，按世界方向生成上半球。令单位视线为 `D`，`u = frac(atan2(D.y,D.x)/(2π) + 0.5)`，`v = asin(saturate(D.z))/(π/2)`。U 循环、V 钳制，天顶一行使用相同的竖直射线，查表时为竖直方向指定固定 U 以避开 `atan2(0,0)`，地平线附近将结果平滑混合到 `(0,0,0,1)`，下半球直接取晴空。此坐标独立于 SkyView 的太阳相对方位。调日只改变云的明暗和颜色，不旋转云形。
2. 云底、云顶和参考海拔以同一海平面为零点。以地球半径加云底、云顶高度构造两个同心球，取正向交点间的云段，避免掠射方向除以接近零的高度分量。用固定种子生成平铺的二维覆盖图，叠加垂直密度曲线、低频三维团块与高频边缘侵蚀。首版建议将三维噪声切片排入带保护边的二维图集，相邻切片手动插值，两端沿用现有 2D 纹理接口。无时间、风速、逐帧抖动或历史输入。
3. 在计算着色器 `CloudBake` 中由近及远积分。云内距离用米，`σₜ` 取 `extinction_per_m`，密度 `ρ∈[0,1]`，每步 `t = exp(−σₜ ρ Δs)`。初值 `Lᶜ=0, Tᶜ=1`，先累加 `Lᶜ += Tᶜ (1−t) J`，再更新 `Tᶜ *= t`。`J` 包含晴空环境散射及太阳单次散射。采样点向太阳短程步进估计云内透射，结合该点的大气透射和地球遮挡压暗云芯，以前向散射相函数在逆光薄边形成银边。太阳光来自同帧大气输入，禁止从合成后的背景取光。
4. 跳过空样本的向光步进，透射足够小时提前退出。用稀薄满天云和厚云分别压测长射线与自遮挡，必要时在同一帧分块派发，所有块完成后才发布。禁止将重算摊到多个显示帧。

**线性 HDR 合成**

在云段入口用相同大气模型估计参考点到云前的空气散射 `Sₐ` 与 RGB 透射 `Tₐ`，直接沿半球方向求值，避免依赖当前相机的空气透视视锥。首版把云视为位于该距离的一层，忽略层内空气与云的多次耦合。将云前空气预先折入结果，避免厚云把近处空气一并抹掉。

```text
CloudMap.rgb = Tₐ × Lᶜ + (1 − Tᶜ) × Sₐ
CloudMap.a   = Tᶜ
C_clear      = SkyView + 经过大气衰减的太阳盘
C_sky        = CloudMap.rgb + CloudMap.a × C_clear
```

`CloudMap` 使用线性 RGBA16F。A 为透射率，空云为 `(0,0,0,1)`。RGB 已含云遮挡权重，不再乘一次不透明度。`HdrSky` 在 Bloom 和色调映射之前合成，输出 alpha 保持 1。遵循[视图覆盖与 show_sky](../../source/engine/Render/Pipeline/SceneRenderer.cpp#L263) 和 [Lit 限制](../../source/engine/Render/Diagnostics/RenderVisualization.cpp#L214)，隐藏天空时太阳盘和云一并隐藏，环境受光保留。

**云只影响可见天空。** 即便厚云遮住画面中的太阳盘，地面仍有阳光和物体阴影，金属表面仍反射晴空。云图只供背景读取，不调制太阳直射、不产生地表云影，不进入 CSM、局部照明、SH、镜面 IBL、场景空气透视或旧雾。

### 5.6 云图的失效与同帧发布

以场景和设备代次区分缓存。启用 B2 后，每次绘制比较下表的实际输入，使用同一批编辑的最终快照，最多生成一版新云图。云参数有独立的失效标记，避免沿用[整个环境重建](../../source/engine/Scene/SceneComponents.cpp#L761)的回调。

| 变化 | 本帧处理 |
| --- | --- |
| 首次启用、切场、恢复检查点、设备重建 | 在首个有效绘制中生成匹配的云图。旧场景缺省关闭，主动关闭后立即显示晴空 |
| 太阳世界方向、颜色、强度或云依赖的大气、参考高度变化 | 按 §5.3 更新晴空与场景光照，并基于相同输入重算云图。固定种子时云形不随太阳移动 |
| 只改云量、种子、云层高度、消光、噪声资源版本或云质量档 | 在当帧更新受影响的密度资源并重算云图。沿用已有晴空 LUT、SH 与 GGX mip，保持场景光照的正常调度 |
| 移动或旋转相机、变更 FOV 或窗口大小、时间推进、重复刷新、截图、FXAA 重播 | 云图尺寸和输入未变时直接复用。相机相关的 SkyView 和空气透视仍按 §5.3 更新 |

`CloudBake` 在输出栈外录制，按 §5.4 处理读写冲突与同步。用候选图完成全部写入后再切换。输入版本核对分别覆盖晴空和云图，只有二者都匹配当前请求才算 B2 成功。若仅云功能不支持或生成失败，明确报告 `cloud_fallback` 和原因，显示同帧晴空，不沿用旧云图，也不把降级帧计为成功。无有效物理天空时随主路径关闭云。

## 6. 接口、资产与诊断

**以下是新增的场景字段示例。** 旧数据没有这些字段时保留原行为，旧枚举值不得重排。字段随场景保存、复制、撤销与重载，反射和 schema 同步注册。

```json
{
  "Environment": {
    "mode": "physical_sky",
    "sun_node": "/SunLight",
    "atmosphere": { "sea_level_m": 0, "lighting_altitude_m": 0, "aerosol_scale": 1.0, "ground_albedo": [0.18, 0.18, 0.18] },
    "clouds": {
      "enabled": true, "seed": 17, "coverage": 0.55,
      "base_altitude_m": 1500, "top_altitude_m": 2500, "extinction_per_m": 0.008
    }
  },
  "PostProcess": {
    "shadow_mode": "shadowmap",
    "csm": { "enabled": true, "distance_m": 300 },
    "forward_plus": { "enabled": true }
  }
}
```

- `Environment.clouds` 仅在 `physical_sky` 生效，默认关闭。示例值供原型调试。`seed` 为无符号 32 位整数，`coverage` 限于 [0,1]，`extinction_per_m` 非负，参考海拔 < 云底 < 云顶 < 大气顶。拒绝非有限值和无效层高。云量或消光为零时直接返回透明云图的等价结果，无需派发。
- `r.Shadow.CSM.Quality` 和 `r.Clouds.Quality` 的 0、1、2 分别为关闭、低档、标准档。`r.ForwardPlus.Enabled`、`r.ForwardPlus.Low` 切换局部光路径与容量。`r.Atmosphere.Enabled`、`r.Atmosphere.Quality` 控制物理天空，质量 0 为低档，1 为标准档。质量覆盖不写回场景。
- 分配 b10 给簇参数、b11 给大气，t12 灯表、t13 掩码、t14 光照表、t15 空气散射和透射。由公共光照着色器声明，天空背景有独立的绑定布局，新增 `CloudMap` 及 U 循环、V 钳制的线性采样器。保留 t4 阴影、t6 天空、t9/t10 RT、t11 BRDF。DigitalHuman 有专用资源，不注入 M3 include。以着色器反射结果统计实际的采样纹理、采样器和常量数量并检查上限，不能以最大槽编号代替计数。
- HLSL 和 .shader 清单放在 `dev/data/shader/dx11`，两端沿用同一源。保留旧版，M3 共用一套光照 include，按功能位和有效占位纹理处理可选资源，避免变体数量随开关组合增长。验证 ShaderPack、独立运行目录和着色器缺失时的回退。无界面、关闭 Agent 时不依赖 Python 运行时。
- [SceneFrameInfo](../../source/engine/Render/Pipeline/SceneFrame.h) 和 [SceneDiagnostics](../../source/engine/Render/Diagnostics/SceneDiagnostics.cpp#L598) 从实际提交结果发布。保留旧 `max_lights` 的四槽语义并增加 `lighting_path`、方向/局部容量与当前数量。更新 `render.lights` 的选中、分组、排除原因和阴影状态，不能再把第 5 盏起统一显示为未选中。所有结果附 `render_serial`、`stale`，逐灯与逐级数据优先在 full 或分页中查看。

| 诊断入口 | 可复验的关键信息 |
| --- | --- |
| `render.capabilities`、`render.stats` | requested / supported / active / fallback，各级分割与投影者、可见局部灯及截断数、簇最大灯数、空气与天光版本、云图分辨率与输入/发布版本、`cloud_rebuilt` 与累计重算次数、带来源请求号的 GPU 时间 |
| `rhi.capture_frame`、`rhi.export_target` | 按阶段识别 CSM0…3、ClusterBuild、SkyView、AerialPerspective、SkyLighting、CloudBake、HdrSky、HdrOpaque。独立导出级联、簇热力图、天空、镜面 mip、空气透射切片和云图 RGB/透射率 |
| `PostProcess.visualization_mode` | 级联分色和混合带、阴影、灯光数量、仅间接光。天空漫反射和镜面、空气透射、云散射与云透射率通过上一行的目标导出检查 |

交互帧按 `prof.Enabled` 异步读取 GPU 时间戳，标注原始请求号。分簇掩码精确计数需要同步读回，性能测试显式关闭。未采集的时间保留为空。只读模式不能改变灯光、大气或云参数。

手动调日以已有 `/SunLight` 的 `Light.direction_to_light` 为入口。建议固定三个测试方向，正午 `[0,0,1]`、低角度 `[0,-0.984808,0.173648]` 和落日后 `[0,-0.996195,-0.087156]`，固定曝光及相机。每次只提交一个方向，分别检查阴影方向、地面能量、天空盘位置和环境光版本。

示例验收顺序为 `scene.set` 修改太阳方向，`render.refresh` 刷新一次，随后核对 `render.stats` 与 `render.lights` 的实际生效版本，再执行 `rhi.capture_frame` 和截图。检查第一次刷新已经更新照明，重复捕获未再次生成天光。将调用放在同一暂停会话中，写入使用最近响应的顶层 revision，失败后按是否已提交处理。

## 7. 预算和验收

### 7.1 稳定帧和编辑帧分开测量

**目标为 1080p 整帧 60 FPS，实测与估算分列。** 首轮建议用 [station](../../dev/data/sample/character/demos/station.json) 全景与货箱近景构造同内容开关对照。常规路线放置 128 盏点光和聚光，256 灯重叠、[ridge](../../dev/data/sample/character/demos/ridge.json) 10.2 万实例与 [depot](../../dev/data/sample/character/demos/depot.json) 千箱分别作为压力项。性能目标绑定常规路线和固定机位，不从压力项的提交数量推算帧率。

| 1080p 下的建议 GPU 增量上限 | 时间 | 主要资源估算 |
| --- | ---: | --- |
| CSM 相对单图 | 2.0 ms | 标准图集 64 MiB，替换单图，低档 16 MiB |
| 分簇与额外直接光 | 1.1 ms | 标准掩码 3.18 MiB，光源表 16 KiB |
| 天空（含一次云图采样）、空气透视和环境光采样 | 0.9 ms | LUT、镜面图集、SH 和中间纹理按 2 MiB 起算，另加标准档云图 8 MiB |

建议将常规帧新增 GPU 时间控制在 4.0 ms 左右，给原路径留约 12.67 ms。若基线超出余量，先测阴影投影绘制成本、局部光重叠与空气透视重算，再调分辨率和档位。CPU、GPU 分开采样，整帧实测优先于分项估算。标准档主要资源由约 69.2 MiB 增至约 77.2 MiB，未扣替换的旧阴影图，不含驱动对齐、云噪声图集、地形实例缓冲、在途多份缓冲、瞬时重建和读回。从旧场景冷启动无需分配 M3 专用目标。运行时关闭功能后部分图集和掩码可留在渲染器缓存中。

云图按单层无 mip、每像素 8 字节计算。低档 1024×256 为 2 MiB，标准档 2048×512 为 8 MiB。若逆光边缘清晰度不足，可对照 4096×1024 的 32 MiB 版本。标准档新旧云图同时驻留时额外占 8 MiB，64³ 格点噪声使用 528² RGBA16F 切片图集，另占约 2.13 MiB。临时资源与在途副本另测。稳定帧不派发 `CloudBake`，其重算耗时单列到编辑帧。

- **稳定帧采样**使用固定驱动、后端、Release、分辨率、种子、光照和相机路线，覆盖静置、水平移动、旋转和上下坡。关闭垂直同步、捕获、精确读回与验证层，预热后各测 600 帧，重复 5 次，分别报告 CPU/GPU 中位数和 P95、整帧 P95、峰值显存。建议两端常规路线各自整帧 P95 ≤16.67 ms。与相机有关的空气透视刷新包含在此预算。复用 [BeginGpuInterval / TryGpuInterval](../../source/engine/Render/RHI/Renderer.h#L378)，延迟查询，计时无效报告 unavailable。
- **编辑帧采样**以固定相机分别改太阳方向、颜色、强度、气溶胶密度、地表反照率、云量、层高和种子，另测一次批量同时改太阳和云。每类重复 20 次，分开记录首次初始化、提交到首次匹配画面的延迟中位数、P95、最大值、卷积及 `CloudBake` 的 GPU 耗时和峰值显存。允许编辑帧超过 16.67 ms，必须在首次成功绘制时满足 `input_revision == published_revision`。拖动连续产生输入时按每帧最终值重算，不能延迟到松手。未编辑的下一帧不再重复卷积或生成云图。

### 7.2 建议交付顺序

| 步骤 | 交付范围 | 放行条件 |
| --- | --- | --- |
| M3.0 基线 | 保存当前七场景的机位、图像、耗时和灯光诊断。先做深度多级保持、簇纹理传递、可写镜面图集、空气透视纹理读取、半球图写后采样和嵌套输出的最小 GPU 实验 | 两端图像哨兵值一致，失败可回退，输出栈还原。先验证风险最大的资源组合 |
| M3.1 太阳和 CSM | 提取太阳、分割拟合、逐级剔除、接收与诊断 | 低角度吊机屏外投影、角色、遮罩栏杆、实例、山脊不丢影。近面、分界和天顶扫过无明显跳变，跨级保护边无串色 |
| M3.2 分簇照明 | CPU 参考、CS 分簇、共用 PBR 直射、灯光诊断 | 0/1/4/5/64/256/257 灯，与 CPU 暴力求交比较无漏灯。覆盖相机在光内、聚光锥外、尾格、全重叠、无预深度和高优先级点光 |
| M3.3 大气 | 静态太阳下的透射、多次散射、天空背景和空气透视 | 正午、黄昏、太阳落下、相机升高对照 CPU。检查地平接缝、近处恒等、远山渐隐和旧雾互斥。旧 Studio/HDRI 不变 |
| M3.4 同步环境光 | 手动调太阳、SH 归约、GGX 预滤与同帧原子切换 | 恒色天空 SH 误差建议 ≤1%，镜面查六面接缝和 mip。暂停改光的第一张图中，直射、阴影、天空、灰球和金属球应同时变化，重复截图稳定 |
| M3.4b 静态体积云 | 实现 B2 密度、向光步进、半球图预计算和 `HdrSky` 合成 | 仰视可辨厚度、暗部与逆光银边。调日或改云当帧更新，稳定帧零重算。仅改云时场景光照不变 |
| M3.5 联调 | 在 CharacterSample 增加可复现的 `outdoor-lighting` 场景与专项，扩展 [verify_demo.py](../../tools/agent/verify_demo.py) | 角色穿过级联、调低太阳、改变云量、打开工作灯、存档后切至 inspection 再恢复。相同输入下连续 refresh、截图和 FXAA 重播不改变逻辑状态 |

### 7.3 回归和证据

- CPU 测试按模块组织，覆盖分割单调性、相机稳定、近远面、簇索引与溢出、SH 参考、视深分层、版本失效与恢复。GPU 测试补入 [SceneRendererGpuTests](../../tests/SceneRendererGpuTests.cpp)，覆盖奇数分辨率、深度清除、图集保留、资源别名、失败重播、设备重建和旧单目标。截取 raw 资源，不能只看 pass 名称。
- **B2 画面**。两端固定曝光，在地面和山坡拍同一组晴空、薄云逆光、厚云遮盘、低太阳和日落后画面。水平旋转一周并扫过天顶、地平线和山脊，检查接缝、拉伸、噪点和漏光。检查空云等于晴空、透射率有限且在 [0,1]，固定云参数调日时透射率图保持不变。
- **B2 隔离**。固定太阳与相机，仅切换云或改变云量。比较 Bloom、FXAA 前的不透明物体内部像素、灰球、金属球、阴影图、SH 和镜面各 mip，结果应保持一致。天空应有差异。关闭 `show_sky` 后太阳盘和云同时消失，环境光仍在。
- **B2 同步**。暂停时用一次 `scene.batch` 同改太阳与云量，首次 `render.refresh` 核对晴空和云输入均已生效，云图只生成一次。单改云不触发天光卷积。连续移动相机、步进时间、重播和截图，重算计数不增加。补测撤销、恢复、切档、设备重建和云着色器缺失，禁止旧云配新太阳。
- 每个实施阶段遵循[构建和测试指南](../agent/skills/build-and-test.md)。两端均跑 Release、CPU 和相关 GPU CTest、Python SDK 与 CLI、综合 Demo、FBXViewer 与 CharacterSample 联合试玩。公共路径合并前补跑七个既有场景、新专项和 Vulkan DigitalHuman。比对同机位线性颜色、目标 ROI、级联接缝与曝光变化，记录误差分布和异常像素图。
- Vulkan 开启验证，`logs.query(min_severity="error")` 为 0，stdout/stderr 无 `Validation Error`。若默认环境受隐式层影响，保留原始结果，按指南执行单进程对照。证据按 `tools/out/m3/<commit>/<backend>/<case>/` 存配置、程序和着色器摘要、report.json、图片、性能原始数据与日志。
- 先以 M3.0 验证建议参数。若标准档不能满足已确认的 300 m、4 级每帧阴影和 60 FPS 目标，单列数据与备选措施重新评审，避免静默减少阴影更新或把天光更新改成跨帧任务。
