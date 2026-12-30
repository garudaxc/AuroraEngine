# AuroraEngine 面向 AI Agent 室外场景构建的整体架构路线图

相关设计见 [程序化游戏内容规划 P1、P2、P4](procedural-game-roadmap.md)，涵盖参数化装配、多输出 PBR 烘焙、程序化动作与事件音频。

> [!IMPORTANT]
> **文档定位声明**：本文档仅作为 `AuroraEngine` 面向 AI Agent 自主搭建高品质室外场景（可碰撞地形 + 扫描资源 + 植被生态 + 大尺度光影）的**整体架构方向参考（Living Architecture Reference）**。本文档**不作为僵化的施工契约**，也不代表文中规划特性已在当前代码主干上线；当前已上线的引擎能力与 Agent 协议请以 [AGENTS.md](../../AGENTS.md) 与 [docs/agent/skills/](../agent/skills/) 为准。

---

## 1. 文档定位与架构演进原则

本路线图的目标是为后续“AI Agent 使用地形系统与扫描资源自主搭建高品质室外场景”提供全局视图、模块边界与分阶段推进参考。在具体工程落地中遵循以下三条原则：

1. **阶段详细设计先行**：每个里程碑（M0 ~ M5）开工前，必须结合当时的代码基线、硬件实测性能与实际扫描美术资产样本，完成独立的**阶段详细设计（Detailed Design）**，明确数据结构、DX11 / Vulkan 双后端差异、Shader 预算、Agent RPC 协议草案与验收指标。
2. **允许并鼓励反向修正路线**：阶段详细设计或原型验证中暴露的显存占用、带宽瓶颈、双后端兼容性、画面稳定性或 Agent 调用复杂度问题，**可以随时反向修正、裁剪、合并或重排本路线图**中的模块边界、技术选型与阶段顺序。
3. **保持轻量确定性与明确的技术边界**：坚持 `AuroraEngine` 一贯的轻量可控原则，**本路线图当前不引入 `Motion Vectors + TAA` 时域重投影抗锯齿管线，也不引入 `RVT`（Runtime Virtual Texture）运行时虚拟纹理系统，且暂不考虑纹理 Streaming（流式加载）**；优先统一现代管线规范（不背负旧格式的零破坏向后兼容包袱），选择无历史帧拖影、状态简单、单帧刷新结果确定且便于 AI Agent 截帧诊断的空间域与直接采样方案。

---

## 2. 当前引擎代码基线与核心差距诊断

### 2.1 已有优势底座

- **Agent 控制平面与事务回滚**：已具备 [AgentServer.h](../../source/engine/Core/AgentServer.h)、[SceneAgentBridge.h](../../source/engine/Scene/Agent/SceneAgentBridge.h) 与零依赖 Python CLI/SDK（[aurora_cli.py](../../tools/agent/aurora_cli.py)），支持权限隔离、摘要分页、版本校验与批次撤销。
- **实帧渲染快照与 RHI 抓帧诊断**：已具备 [SceneDiagnostics.h](../../source/engine/Render/Diagnostics/SceneDiagnostics.h)（`render.*`、`camera.*`）与 [RhiDebug.h](../../source/engine/Render/RHI/RhiDebug.h)（Pass 清单、Draw/Dispatch 检视、中间 RenderTarget 导出与像素拾取）。
- **双后端 RHI 与光追基础**：DX11 与 Vulkan 解耦构建，[Renderer.h](../../source/engine/Render/RHI/Renderer.h) 已支持 Compute Dispatch，Vulkan 端已具备硬件光追底座（[RtaoPass.h](../../source/engine/Render/Lighting/RtaoPass.h)、[RtShadowPass.h](../../source/engine/Render/Lighting/RtShadowPass.h)）。
- **确定性程序化几何与纹理底座**：已具备 [MeshGraph.h](../../source/engine/Render/MeshGen/MeshGraph.h)、[TextureGraph.h](../../source/engine/Render/TextureGen/TextureGraph.h) 与 GPU 实例化组件 [InstanceComponent.h](../../source/engine/Scene/InstanceComponent.h)。

### 2.2 面向公里级室外与扫描资源的 6 大现状瓶颈

1. **无真实地形组件与物理碰撞系统**：[CharacterController.cpp](../../source/sample/CharacterSample/CharacterController.cpp) 目前硬编码 `z = 0` 平面落地；现有地面能力仅限于 [InfiniteGround.h](../../source/engine/Render/Environment/InfiniteGround.h) 无限平面或 `MeshGen` 静态高度场网格（单轴上限 `512`），缺少 CDLOD、多图层混合与真实碰撞查询。
2. **全树遍历提取且无 GPU Driven 剔除**：[Scene.h](../../source/engine/Scene/Scene.h) 与 [SceneRenderExtractor.h](../../source/engine/Render/Pipeline/SceneRenderExtractor.h) 每帧 `VisitPreOrder` 线性遍历全场景；[InstanceComponent.h](../../source/engine/Scene/InstanceComponent.h) 虽支持 10 万实例，但缺少分簇视锥/遮挡剔除与多级 LOD；[GPUBuffer.h](../../source/engine/Render/RHI/GPUBuffer.h) 与 [Renderer.h](../../source/engine/Render/RHI/Renderer.h) 尚缺 Indirect Args 缓冲标志与间接绘制接口。
3. **扫描资源贴图未走块压缩与多级 LOD 管线**：DX11 后端（[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)）尚未实现 `SupportsTextureFormat` 与 `CreateTexture2DMips`；[SceneDynamicRenderer.cpp](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp) 当前将 glTF 贴图解码为无 Mip 的未压缩 `RGBA8`，法线展开为 `RGBA16F` 并拆分 ORM/Opacity 为多张冗余贴图，高规格扫描资产显存开销放大 6~9 倍；[Ktx2Loader.h](../../source/engine/Resource/Ktx2Loader.h) 尚未与静态场景加载及多级 `LODGroup` 打通。
4. **单级小范围阴影**：[DirectionalShadow.h](../../source/engine/Render/Lighting/DirectionalShadow.h) 与 [SceneComponents.h](../../source/engine/Scene/SceneComponents.h) 默认仅单张 `1024×1024`、`shadowBoundsRadius_ = 4.5m` 的正交阴影图，无法覆盖百米至公里级视距。
5. **光源数量硬上限**：[LightRig.h](../../source/engine/Render/Lighting/LightRig.h) 硬编码 `MaxLights = 4`，超出按优先级直接丢弃，难以支撑室外营地、聚落与林间多光源照明。
6. **单一全局静态环境光**：[StudioEnvironment.h](../../source/engine/Render/Environment/StudioEnvironment.h) 仅包含单个全局 Cubemap 与单组 Diffuse SH，缺少局部环境遮蔽、水面/湿地实时反射与物理动态大气。

---

## 3. 核心子系统架构参考方向

> 本章仅定义各子系统的职责边界与推荐技术方向；具体内存布局、Shader 接口与双后端实现方案留待各阶段详细设计敲定。

### 3.1 可碰撞地形系统与空间物理底座（Terrain & Collision World）

> 详细设计已落盘：[m1-terrain-and-physics.md](m1-terrain-and-physics.md)。

- **`TerrainComponent` 地形渲染与统一纹理抽象**：
  - 建立 **`ITextureSource` + `ManagedTexture` / `ManagedTextureArray`** 统一纹理对象抽象层，使高度图、权重图与 4 层地表材质均同时支持**外部纹理文件加载（`.ktx2`/`.png`/`.jpg`/`.tga`/`.r16`）、M0 扫描资产与运行时程序化生成**；默认以**声明式程序化参数**持久化于场景 JSON，采用 **2 的幂分辨率** `R16_UNORM` Heightmap 与 `BC7_UNORM` SplatMap。
  - **后台异步 Worker 线程块压缩**：将 CPU 端文件解码、Mip 生成与硬件块压缩（`AsyncBlockCompressor`，复用轻量 `bc7enc` + `rgbcx`）全部下沉至**后台异步 Worker 线程池**按 Band 并行执行，主线程仅按帧限额上传至 GPU（并保留同步 `WaitReady` 供 Headless / Agent 单帧确定性使用）。
  - 采用**四叉树 CDLOD + 硬件实例化 Patch + 连续顶点 Morph**，整片公里级地形仅需 1 次 Instanced Draw，支持精确 3D 视锥剔除、零 T-Junction 裂缝并直接复用定向阴影 Pass。
  - **4 层 PBR Splatting**：补齐双后端 RHI `Texture2DArray`，支持外部纹理文件、M0 扫描 `.ktx2` 与运行时 `TextureGen` 材质无缝混搭进同一压缩数组，像素端采用 **Height-Based Splat Blending**、陡坡自动切换 **Triplanar 三平面投影**以及远近双尺度 Macro Variation。
- **物理与碰撞层（裁剪版 `Jolt Physics`）**：
  - 集成纯 C++17 **裁剪版 `Jolt Physics`**（通过关闭 `JPH_OBJECT_STREAM` / `JPH_DEBUG_RENDERER`、CMake 目录白名单剔除 `Vehicle`/`SoftBody`/`Ragdoll`/`Skeleton`、最小化类型注册与链接期 LTCG/`--gc-sections` 严控三端体积），并在边界统一执行右手系 `Z-up ↔ Y-up` 精确正交映射。
  - 直接共享地形高度场构建 `HeightFieldShape`，加载 M0 离线生成的 `collider.json`（`ConvexHull` / `Capsule` / `Box`）并支持 `InstanceComponent` 批量静态碰撞体同步。
  - 基于 Jolt `CharacterVirtual` 重构 [CharacterController.cpp](../../source/sample/CharacterSample/CharacterController.cpp) 支持贴地行走、最大爬坡角滑落、台阶 Step-up 与 Checkpoint 确定性恢复；为 `CameraComponent` 增加基于 SphereCast 的防穿地/穿墙 SpringArm 约束。
  - 面向 Agent 提供 `terrain.*`（`summary`/`sample`/`set_recipe`/`sculpt`/`flush`）与 `physics.*`（`status`/`raycast`/`sweep`/`drop_to_ground`）协议。

### 3.2 扫描资源标准化管线与 AI Agent 资源发现（Asset Pipeline & `asset.*`）

> 详细设计已落盘：[m0-scanned-assets-and-discovery.md](m0-scanned-assets-and-discovery.md)。

- **离线/增量资产摄入工具（`AssetIngest`）**：
  - 独立离线 CLI 工具，仅在工具侧引入轻量纯 C++ 源码 `meshoptimizer` 与 `bc7enc_rdo`（`rgbcx` + `bc7enc`），不膨胀运行期 `engine.lib`，并预留 `--encoder external` 钩子。
  - 一等公民输入聚焦 **标准 `.glb`/`.gltf` 包**、**`.fbx` + 贴图文件**与**纯扫描地表材质贴图目录**（不耦合特定第三方商店私有格式）。
  - 统一转换为右手系 `Z-up` 米制单位，生成多级 `LOD0 ~ LOD3`（紧凑二进制 **`.mesh`** 格式）与简化碰撞体（`collider.json`），贴图离线转码为带完整 Mip 链的无超压缩硬件块 **`KTX2`（`BC1`/`BC4`/`BC5`/`BC7`）**；**暂不考虑纹理 Streaming**，通过离线分辨率上限与运行时 `GpuTextureCache` 路径去重控显存。
  - **统一 4 槽现代 PBR 规范**：不做旧格式向后兼容，全引擎直接重构为 `BaseTexture`（RGBA，Mask Alpha 直接走 `.a` 裁剪）+ `NormalMap`（UNORM XY/`BC5`）+ `OrmMap`（`R=AO, G=Roughness, B=Metallic`）+ `EmissiveMap`。
- **多模态资产卡片与语义索引（`asset_catalog`）**：
  - 自动生成 **4 视角带标尺缩略图（`preview_sheet.png`，Headless PBR 优先，无 GPU 回退 CPU 软渲染）**。
  - 自动提取物理与渲染指纹：`dimensions_m`、底面接地半径、各 LOD 三角面数、材质通道完整性、平均线性 Albedo 色度，以及**推荐入土下沉深度 `recommended_sink_m`**（防止底部未封口的扫描岩石露底穿帮）。
  - 结合可选旁路元数据与自动分析生成结构化语义字段（`category`、`biome_tags`、`scale_class`、`tags`），落盘为轻量 `catalog.json`。
- **面向 Agent 上下文预算的分级发现协议（`asset.*`）**：
  - `asset.summary`：低 Token 返回资产库分类树、可用群落（Biome）与数量统计；
  - `asset.search`：按类别、群落标签、尺寸区间、面数预算与色温/明度筛选 Top-K 候选；
  - `asset.inspect`：返回单资产完整规格、LOD/碰撞体信息及 `preview_sheet.png` 路径，供多模态 Agent 视觉确认造型；
  - `asset.recommend_palette`：按场景主题（如 `"alpine_pine_valley"`）结合 CIE Lab 色差距离确定性推荐色调协调的地形材质层、主乔木、灌木与大中小岩块组合。

### 3.3 场景空间加速、相机剔除与 GPU Driven 渲染

> 详细设计已落盘：[m2-spatial-and-gpu-driven.md](m2-spatial-and-gpu-driven.md)。

- **CPU 空间索引层与 `LODGroupComponent`**：
  - 为 [Scene.h](../../source/engine/Scene/Scene.h) 引入增量维护的 **Dynamic AABB Tree（动态 BVH，Fat AABB 15% 松弛边界 + SAH 最小增量插入 + 延迟脏队列）**与轻量组件类型注册表，替代每帧全场景树遍历，加速主视锥/阴影 AABB 提取、`scene.overlaps`（$O(N \log N + K)$）与 `scene.query_spatial`；
  - 新增 `LODGroupComponent` 统一管理屏幕占比阈值、`lodBias`、`cullDistanceM`、`minScreenSize`、`occluderRole` 与跨资产 LOD 槽位（零配置自动继承 M0 `.mesh` 内置 LOD）。
- **RHI 现代接口整理与双后端间接绘制（DX11 / Vulkan 同构）**：
  - 对 [Renderer.h](../../source/engine/Render/RHI/Renderer.h) 执行渐进式高杠杆重构（不做大爆炸式 CommandList/Explicit PSO 推倒重写）：引入 `RenderDeviceCaps` 聚合能力查询、统一 `TextureView`（含 `mipLevel` / `arraySlice`）与显式槽位 `ComputeDispatchDesc`、独立 `IndirectDrawDesc` + `ExecuteShaderDrawIndirect` + `ShaderProgram::DrawIndirect`，并将 Legacy 兼容虚函数分区隔离；
  - 在 [GPUBuffer.h](../../source/engine/Render/RHI/GPUBuffer.h) 中增加 `GPU_BUFFER_BIND_INDIRECT_ARGS`（DX11 配合 `Raw` 视图，Vulkan 同步启用 `drawIndirectFirstInstance` 与 `DRAW_INDIRECT` 屏障）；补齐 DX11 `DispatchCompute` 纹理/采样器绑定与双后端多级 Mip `CreateComputeTexture`（含 `FMT_R32F`），并扩展 `HdrScene` 共享可读 `FMT_D32F` 深度缓冲（提前为 M3 铺路）；
  - 双后端统一采用 **Material-Batched GPU Driven Indirect Draw + 双流可见实例压实**，100% 复用现有 `vs_4_0 / ps_4_0` 实例化管线与 4 槽 PBR，不引入 Vulkan-only Bindless 分裂架构。
- **百万级空间分簇与单帧确定性 Hi-Z 剔除管线**：
  - `InstanceComponent` 上限提升至 `1,000,000`，按 **30-bit Morton 空间码切分为 64 实例空间簇**并支持跨节点同原型合批；
  - 采用**同帧 Occluder Depth Pre-pass（地形 + 角色/大静态体 + 可选大巨石簇）+ 同帧保守奇边 3×3 `max` Hi-Z Depth Pyramid**（零跨帧历史状态、100% 单帧确定）；
  - **Compute Culling Pass（`[numthreads(64,1,1)]`）** 执行 Workgroup-Level Cluster 早退、视锥/距离剔除、屏幕占比 LOD 选择、4-tap Hi-Z 遮挡剔除与 LDS 聚合压实输出 Indirect 参数。
- **诊断回接**：
  - 采用实时异步环形 + 诊断同步双模式回读 `GpuCullStats`，将 GPU 剔除率、Cluster 早退率与各级 LOD 分布回接至 [SceneDiagnostics.h](../../source/engine/Render/Diagnostics/SceneDiagnostics.h)（`render.stats`、`render.culling`、`LodHeatmap` 与 Hi-Z Mip 导出）。

### 3.4 双轨植被与生态系统（Foliage & Biome System）

- **乔木、灌木与中大型地表物**：
  - 采用 `LOD0 ~ LOD2` 3D 网格 + `LOD3` 八面体 Impostor / Cross-Billboard；LOD 切换使用有序抖动（Ordered Bayer Dither）配合可选 Alpha-to-Coverage 平滑过渡。
  - 在 [SceneDynamicRenderer.h](../../source/engine/Render/Pipeline/SceneDynamicRenderer.h) 着色管线中补充 **树叶双面背光透射（Subsurface Transmission）** 与 **Mipmap Alpha Coverage Preserving**（防止远距离叶片因 Mip 降采样变稀疏）。
  - 增加全局层次风场（主干低频弯曲 + 枝叶高频摆动）及角色近身草木交互偏移。
- **高密度草丛与微碎石（GPU Procedural Clutter）**：
  - 不将百万级草叶写入场景 JSON，而是由 Compute Shader 围绕相机按环形网格实时采样地形 Heightmap、SplatMap 权重与道路排斥遮罩，动态生成实例并直接交由 Indirect 绘制。

### 3.5 大范围阴影体系（CSM + Contact Shadows + Far Terrain Shadows）

> **M3 首版范围以[室外光照详细设计](m3-outdoor-lighting.md)为准。** 以下 3.5 至 3.7 节保留长期备选方向。首版使用太阳级联图集，局部光无阴影，手动控日并同步重算环境光。B2 静态体积云只影响天空背景，太阳或云参数变化时当帧重算云图。地表云影、SSR、反射探针和水体等未列入本阶段。

- **Cascaded Shadow Maps（CSM）**：
  - 重构 [DirectionalShadow.h](../../source/engine/Render/Lighting/DirectionalShadow.h) 为 3~4 级 `Texture2DArray` 级联阴影，支持对数-线性混合视锥切分、**逐级联纹素对齐（Texel Snapping，抑制镜头移动时的阴影边缘跳动）**、级联边界平滑混合，以及远级联小物件过滤与隔帧缓存更新。
- **近端与超远端补齐**：
  - **近端**：引入 **Screen-Space Contact Shadows**，弥补草根与扫描小碎石底部因 CSM Bias 造成的浮空漏光；
  - **超远端**：利用地形 Heightmap 实现低成本 **Heightfield Raymarch 远山大阴影**与云影贴图；
  - **混合路径**：Vulkan 光追模式下可与现有 [RtShadowPass.h](../../source/engine/Render/Lighting/RtShadowPass.h) 协同工作（近距离 RT 阴影 + 远距离 CSM）。

### 3.6 Forward+ 多光源管线（Clustered Forward+）

- 针对室外近草（`0.05m`）与远山（数公里）同屏的大景深跨度，基于 Depth Pre-pass 实现 **3D Clustered Forward+**（屏幕 XY 瓦片 × 对数深度 Z 切片）。
- 由 Compute Shader 每帧并行分桶数百盏动态点光/聚光灯，替代硬编码 `MaxLights = 4` 的 `LightRig`，并天然兼容透明水面、粒子与 MSAA 路径。
- 规划高优先级局部光源 **Shadow Atlas**（如 `2048×2048` 动态分块图集），为相机附近的篝火、提灯等关键光源提供实时局部阴影。

### 3.7 实时反射、物理天空大气与水体系统

- **物理大气与昼夜联动（Time-of-Day）**：
  - 升级 [AtmosphereFog.h](../../source/engine/Render/Environment/AtmosphereFog.h)，引入物理大气散射（Sky-View / Aerial Perspective LUT）与 Froxel 体积雾；支持太阳角度驱动天空色、GPU 分帧重卷积全局 IBL 与雾色联动，降低 Agent 手动协调多组颜色参数的负担。
- **分级混合反射**：
  - **Hi-Z Screen-Space Reflections（SSR）**：针对水面、湿地与光滑岩石提供高频实时反射，配合**空间域双边滤波（Spatial Bilateral Filtering）**降噪；
  - **局部视差校正反射探针与天空遮蔽（Parallax-Corrected Reflection Probes / Sky Occlusion）**：弥补 [StudioEnvironment.h](../../source/engine/Render/Environment/StudioEnvironment.h) 单一全局 IBL 的局限，解决密林、峡谷与屋檐下暗部漏环境光问题，并作为 SSR 屏幕外区域的回退；
  - **Vulkan 可选 RT Reflections**：后续可在支持光追的设备上扩展现有 `RayTracingTLAS` 实现更高品质反射。
- **基础室外水体组件**：
  - 支持湖泊与溪流的水深吸收着色（Beer-Lambert）、岸边接触泡沫、沿河道样条生成的 FlowMap 流动波纹，以及与 SSR / 探针反射和地形水下折射的衔接。

---

## 4. 品质提升与 Agent 自主能力补充模块

本路线图在不引入跨帧历史缓冲抗锯齿与虚拟纹理页表系统的前提下，采用更轻量、单帧确定且易于调试的替代机制补齐室外品质与 Agent 自治闭环。

### 4.1 扫描资源混搭一致性与地形接缝融合

- **地形高度图接触混合（Terrain Heightmap Contact Blending）**：扫描岩石、树根与人工石阶在着色阶段直接采样世界空间地形 Heightmap 与低频地表材质色，在接近地形的接触过渡带（如 `0.2m ~ 0.5m`）按高度差平滑融合色调与法线，消除硬切割线。
- **世界空间风化层与反照率校准（Top-Down Weathering & Albedo Normalization）**：按世界法线朝向统一叠加顶部青苔、积雪、落灰或潮湿效果，并提供轻量的反照率明度/色偏校准参数，使不同来源的扫描资源融入同一自然氛围。
- **投射贴花（Projected Decals）**：支持泥泞车辙、碎石过渡边缘、落叶斑块与岩壁裂缝贴花。
- **伴生掩蔽（Companion Masking）**：在大型主石与树根周围自动散布碎石、草簇与蕨类，自然遮挡几何交接边界。

### 4.2 无历史帧的高频画质稳定与后处理补齐

- **Specular Anti-Aliasing + Alpha-to-Coverage + FXAA**：通过法线方差自动补偿高光粗糙度（Specular AA），结合植被 Mipmap Alpha 覆盖度保护与 FXAA（或可选 MSAA + Alpha-to-Coverage），在保持**单帧渲染 100% 确定性**（`render refresh` 单帧即所得、无历史拖影与跨帧收敛依赖）的同时有效抑制高频闪烁。
- **GTAO（空间域双边滤波）**：为 DX11 及非光追路径补齐接缝与植被根部的屏幕空间环境光遮蔽（与 Vulkan [RtaoPass.h](../../source/engine/Render/Lighting/RtaoPass.h) 互补）。
- **GPU 亮度直方图自动曝光与色调映射升级**：适应强日照开阔地与密林阴影之间的高动态范围切换。

### 4.3 面向 AI Agent 的高层空间搭景原语

避免让 LLM 直接手算大量三角面贴合与零散坐标，提供语义级声明式工具：

- **非破坏性地形修饰栈与样条线开路**：支持基础噪声、水力侵蚀（`Hydraulic Erosion`）、山峰 Stamp，以及 **Spline 道路/溪流算子**（按控制点自动挖填压平路基/河床、平滑边坡、刷写对应地表层权重并标记植被排斥区）。
- **`terrain.analyze` 地形语义拓扑分析**：自动提取山脊线、山谷汇水线、适合营地/建筑落位的**平坦台地候选区（Flat Plateaus）**以及推荐观景机位。
- **多点底面采样智能接地（Smart Multi-Point Grounding）**：依据资产底面轮廓进行多点地形高度采样，结合 `recommended_sink_m` 自动匹配斜坡倾角与入土下沉深度，防止扫描巨石在斜坡上单侧悬空露底。
- **主次伴生簇散布（Hero-to-Scatter Companion Clustering）**：放置大型主石或古树时，自动在其背阴侧与根部伴生中小型碎石、灌木与地被植物簇，打破机械均匀分布。

### 4.4 AI Agent 自主视觉质检与可玩性验收闭环

- **`scene.audit_outdoor` 自动巡检**：检测并返回浮空或露底资产、异常倾斜的树木、刚性建筑构件严重穿模以及阻塞道路的障碍物。
- **室外专项诊断视图**：在 `RenderVisualizationMode` 中按需补充 `AlbedoCheck`、`LODHeatmap`、`ShadowCascades`、`LightClusterHeatmap`、`WalkableSlope`。
- **`verify.traverse_path` 自动漫游验收**：驱动真实带碰撞的 `CharacterController` 沿道路样条从起点行进至终点，自动校验可通行性、相机防穿模、帧耗时分布与零渲染错误。
- **程序化参数与分块混合持久化**：M1 起地形高度图与权重图默认以轻量确定性程序化参数（算子栈 JSON）保存（并兼容外部纹理文件输入），由后台异步 Worker 线程生成与块压缩，天然规避巨型 JSON 与协议体积上限；面向后续十万级实例缓存，再按需评估二进制实例分块持久化。

---

## 5. 分阶段演进路线参考（M0 ~ M5）

> 以下阶段划分与依赖关系用于指导排期；**每个阶段开工前必须完成独立详细设计，且阶段实测结论可反向修改后续阶段的范围与顺序**。

```mermaid
flowchart LR
    M0["M0: 扫描资产管线与语义目录"] --> M1["M1: 可碰撞地形与物理底座"]
    M0 --> M2["M2: 空间索引与 GPU Driven 剔除"]
    M1 --> M3["M3: CSM、Forward+、大气、静态云与动态环境光"]
    M2 --> M3
    M2 --> M4["M4: 双轨植被与地形接触融合"]
    M3 --> M4
    M4 --> M5["M5: Agent 高层原语与自主验收闭环"]
    M5 -. "详细设计与实测反馈修正" .-> M1
    M3 -. "性能/画质实测反向调整" .-> M2
```

| 阶段 | 阶段目标 | 核心交付方向 | 关键分层验证口径 | 开工前需决策的设计议题（Open Questions） |
| :--- | :--- | :--- | :--- | :--- |
| **M0** | 打通高规格扫描资源摄入与 Agent 检索能力 | 补齐 DX11 `CreateTexture2DMips` 与双后端 `BC1`/`BC4`/`BC5`、全引擎统一 4 槽 PBR 重构、`GpuTextureCache`、`AssetIngest`（`meshoptimizer` + `bc7enc_rdo`）、`.mesh` 多 LOD 几何 + 简化碰撞体 + 无超压缩 `KTX2`、4 视角缩略图烘焙、`asset.*` 分级检索协议 | 显存较原始 `RGBA8` 下降 `>= 70%`；CPU 单测与双后端回归通过且 Vulkan 零错误；Agent 可通过 CLI 检索并读取缩略图 | **已定案**（详见 [m0-scanned-assets-and-discovery.md](m0-scanned-assets-and-discovery.md)：内置离线编码、聚焦 `.glb/.gltf` 与 `.fbx`+贴图、`KTX2`+`.mesh`、暂不做纹理 Streaming、统一 4 槽 PBR） |
| **M1** | 建立三维起伏可碰撞地形与角色/相机防穿模 | 双后端 `FMT_R16_UNORM` + `Texture2DArray`、统一纹理抽象（`ITextureSource`/`ManagedTexture`/`ManagedTextureArray`，同时支持外部文件与程序化生成）、后台异步 Worker 块压缩池 `AsyncBlockCompressor`、`TerrainComponent`（四叉树 CDLOD 实例化 Patch + 连续 Morph、4 层 Height-Based Splatting / Triplanar / Macro Variation）、裁剪版 `Jolt Physics` 碰撞底座、基于 `CharacterVirtual` 升级 `CharacterController` 与相机 SphereCast 防穿模、`terrain.*` & `physics.*` 协议 | 百米级起伏山坡与扫描巨石上角色行走/跳跃/台阶/滑坡正常，相机零穿地，Checkpoint 确定性恢复；外部/扫描/程序化异构源混搭正确，异步压缩不阻塞主线程且显存降 `>= 70%`；双后端渲染一致且 Vulkan 零错误 | **已定案**（详见 [m1-terrain-and-physics.md](m1-terrain-and-physics.md)：裁剪版 Jolt Physics、四叉树 CDLOD、4 层 `Texture2DArray`、统一纹理对象抽象 + 后台异步 Worker 压缩） |
| **M2** | 支撑十万至百万级室外多 LOD 实例高效渲染 | `IRenderDevice` 现代层精准重构（`RenderDeviceCaps`、`TextureView`、显式槽位 `ComputeDispatchDesc`、`IndirectDrawDesc`）、双后端 Indirect Draw 与多级 Compute Mip、`SceneSpatialIndex` 增量动态 BVH + 延迟脏队列、`LODGroupComponent`、`HdrScene` 共享可读 `FMT_D32F` 深度、同帧 Occluder Depth Pre-pass + 保守 Hi-Z 金字塔、百万级 30-bit Morton 64-实例分簇与 Material-Batched Compute 剔除压实、`render.culling` / `scene.query_spatial` / `LodHeatmap` 诊断回接 | 10 万~100 万级扫描岩石/树木实例下山体背后 Hi-Z 遮挡剔除率 `> 80%`，零误剔且单帧 100% 确定；CPU 提交开销恒定 `O(唯一原型材质 × LOD)`；`render.culling` / `render.stats` 与 DX11/Vulkan 双后端画面一致且 Vulkan 零错误 | **已定案**（详见 [m2-spatial-and-gpu-driven.md](m2-spatial-and-gpu-driven.md)：渐进式整理 `IRenderDevice` 现代层、统一 Material-Batched Indirect + 双流压实、暂不做 Vulkan Bindless、同帧 Depth Pre-pass + 保守 Hi-Z、Morton 64-实例分簇早退，拆分为 `M2.1 ~ M2.4`） |
| **[M3](m3-outdoor-lighting.md)** | 室外方向阴影、多光源、天空与环境光 | 4 级 CSM、3D Clustered Forward+、物理大气与空气透视、动态漫反射 SH 与天空镜面 IBL。手动控日，太阳或云参数变化时当帧同步更新 B2 静态体积云。云不影响场景光照。点光和聚光仅照明，不做场景反射 | Windows DX11 与 Vulkan 分别在 RTX 3060、1080p 以稳定帧 60 FPS 为目标。编辑帧单测延迟和首帧一致性 | 已确认 4096² 图集、每级 2048²、范围 300 m、每帧刷新及低档回退。灯数、LUT 和预算由原型实测校准 |
| **M4** | 消除室外拼接感与死寂感，落地自然生态 | 乔木/灌木双面透射着色、Impostor 远景 LOD、层次风场与角色交互弯曲、GPU Compute 动态环形草丛与微碎石、地形高度图接触混合、世界空间顶部风化层与投射贴花 | 扫描岩石与树根接缝自然无硬边；远近植被过渡平滑；无历史帧抗锯齿方案下远景枝叶与高光稳定度可接受 | Impostor 烘焙工具流（离线 vs 引擎内 Headless）；风场顶点动画与阴影通道的一致性；接触混合采样频率与 Shader 开销 |
| **M5** | 形成 AI Agent 自主搭建与质检室外场景闭环 | 非破坏性地形修饰栈与 Spline 道路/溪流、`terrain.analyze`、多点智能接地与主次伴生簇散布、`scene.audit_outdoor`、专项诊断视图、`verify.traverse_path` 自动跑图验收、配套技能手册与端到端范例 | Agent 根据单句高层需求完成选材、雕刻开路、生态铺设、主景陈设、光影布置与碰撞跑图验收，全程零错误 | 修饰栈节点表达形式与序列化体积上限；`audit_outdoor` 启发式阈值标定；端到端室外范例场景资产打包与版权策略 |

---

## 6. 架构守护准则（Guardrails）

1. **保持单帧诊断确定性**：暂停态下的 `render refresh`、`screenshot` 与 `rhi.capture_frame` 应保持单帧确定结果，避免引入需要多帧历史收敛才能判断画质对错的状态。
2. **严守 Agent 上下文预算**：所有新增的 `asset.*`、`terrain.*`、`physics.*` 查询接口默认返回 `summary` 与分页信息（含 `truncated` / `omitted` / `next_offset`），按需支持 `detail: "full"`。
3. **双后端能力分级透明化**：DX11 与 Vulkan 保持核心室外功能可用；仅 Vulkan 支持的高阶能力（如硬件光追反射/阴影、`DrawIndexedIndirectCount`、Bindless）统一通过 `render capabilities` 如实报告，并保留清晰的回退路径。
4. **坚持声明式数据与外部编排**：不引入嵌入式通用脚本语言；继续沿用声明式 JSON、受限字节码/图结构、二进制图块资产，以及 `tools/agent/` Python SDK/CLI 外部编排模式。
5. **坚持分层验证纪律**：每阶段涉及渲染、碰撞或状态机改动时，必须同步通过对应构建、CPU 单测、DX11/Vulkan 实景截图对比、Vulkan 零 Validation Error 检查与 Agent CLI 回归测试。
