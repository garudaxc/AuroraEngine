# 阶段 M2 详细设计：场景空间加速、多 LOD 管理与双后端 GPU Driven 剔除管线

> [!IMPORTANT]
> **文档定位**：本文档为 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md) 中 **阶段 M2** 的独立详细设计，覆盖已拍板的技术决策、**`IRenderDevice` 现代层渐进式接口重构**（`RenderDeviceCaps`、`TextureView`、显式槽位 `ComputeDispatchDesc`、独立 `IndirectDrawDesc`）与 DX11 / Vulkan 双后端实现、增量动态 BVH 空间索引（`SceneSpatialIndex`）、`LODGroupComponent`、十万至百万级 Morton 空间分簇与单帧确定性 Hi-Z Compute 剔除管线、诊断统计回接、Agent 控制平面协议与合并后的 4 阶段（`M2.1 ~ M2.4`）分层验收标准。实施与实测过程中如发现新约束，可直接修订本文档并将结论反向同步回整体路线图。

---

## 1. 目标、定位与已拍板的设计决策

M2 的核心目标是消除每帧全场景树线性遍历与 $O(N^2)$ 空间重叠检测瓶颈，将 `AuroraEngine` 的静态扫描资产与程序化实例渲染规模推进至**十万至百万级多 LOD 实例**，在 **DX11 与 Vulkan 双后端保持功能、画质与单帧确定性完全一致**的前提下，实现山体与大型遮挡物背后的零绘制提交，并将 GPU 剔除与 LOD 统计透明回接至 AI Agent 诊断体系。

| 决策项 | 已定案方案 | 关键理由与边界 |
| :--- | :--- | :--- |
| **`IRenderDevice` 接口重构尺度** | **渐进式高杠杆重构（做 5 项精准重构，不做 CommandList/Explicit PSO 大爆炸推倒）**：① 统一 `RenderDeviceCaps` 聚合能力查询；② 引入 `TextureView`（含 `mipLevel` / `arraySlice`）与显式槽位 `ComputeDispatchDesc`（一次性迁移全库仅 5 个调用文件）；③ 独立 `IndirectDrawDesc` + `ExecuteShaderDrawIndirect` + `ShaderProgram::DrawIndirect`；④ 明确 `RenderPassDesc` 外部深度复用语义；⑤ 在 [Renderer.h](../../source/engine/Render/RHI/Renderer.h) 中将 Modern RHI Core 与 Legacy 兼容虚函数清晰分区隔离 | 直击现有 `IRenderDevice` 56 个虚函数的三大债务（`Supports*` 碎片膨胀、Compute 平行裸指针稀疏数组、`RenderOperator` 混杂废弃材质字段），同时为 M2 Hi-Z、M3 CSM `Texture2DArray` / Clustered Forward+ / SSR / GTAO 与 M4 GPU 草丛一次铺平接口；保持 DX11/Vulkan/OpenGL 与全部既有 Sample 零破坏，避免陷入脱离主线的重型 RHI 重写泥潭 |
| **CPU 空间索引层** | 增量维护的 **Dynamic AABB Tree（动态 BVH）**（Fat AABB 15% 松弛扩展 + SAH 最小增量插入 + 局部树旋转 + 延迟脏队列 `FlushDirty`）配合轻量组件类型注册表 | 天然适应室外多尺度 3D 对象共存（`0.2m` 碎石、`30m` 乔木、`512m` 地形、空中光源），不退化；一树同时加速主相机视锥提取、阴影 AABB 提取、`scene.overlaps`（$O(N^2) \to O(N \log N + K)$）与 `scene.query_spatial` |
| **DX11 / Vulkan 批处理与着色器路线（路线图议题 1 定案）** | **统一 Material-Batched GPU Driven Indirect Draw + 双流可见实例压实（Compacted Vertex Stream）**；**本阶段不引入 Vulkan-only Bindless Descriptor Indexing** | 室外百万级实例通常仅对应 `20 ~ 150` 个独立原型×材质批次；Compute Culling 将可见实例的 64 字节 `GpuInstanceData` 直接压实写入兼具 `VERTEX \| UAV(Raw)` 的实例顶点流，绘制阶段 **100% 复用现有 `vs_4_0 / ps_4_0` 双流实例化管线与 4 槽 PBR 规范**；双后端零着色器架构分裂，百万实例下 CPU 提交开销恒定 `O(唯一原型材质 × LOD)`；Vulkan 端同步探测启用 `drawIndirectFirstInstance` / `multiDrawIndirect` 并透明上报 |
| **Hi-Z 遮挡剔除策略（路线图议题 2 定案）** | **同帧 Occluder Depth Pre-pass + 同帧保守 Hi-Z Depth Pyramid（奇边 3×3 `max` 规约）+ Compute Workgroup-Cluster 早退剔除** | **100% 无跨帧历史状态、严格单帧确定性**（彻底满足路线图 Guardrail #1：相机瞬移、首帧、`render.refresh`、`screenshot`、`rhi.capture_frame` 零闪烁、零错剔）；共享 `FMT_D32F` 深度图同步让主 Opaque Pass 获得 Early-Z 红利，并为 M3 Clustered Forward+ / GTAO / SSR 一次性打好底座 |
| **百万级实例组织与抗原子竞争** | `InstanceComponent::kMaxInstances` 提升至 **`1,000,000`**；超阈值实例集合在上传 GPU 前按 **30-bit Morton 3D 空间码重排并切分为 64 实例空间簇（Cluster）**；Compute Shader 采用 `[numthreads(64,1,1)]` 执行 **Workgroup-Level Cluster Early-Out** + **LDS Group-Shared Local Prefix Sum** | 整个 64 实例簇在视锥外或被山体 Hi-Z 遮挡时，64 线程瞬间早退零读取单实例数据（带宽降 `80%+`）；每个 Workgroup 每 LOD 至多执行 1 次全局 `InterlockedAdd`，消除百万线程全局原子竞争热点 |
| **多 LOD 控制与零配置兼容** | 新增 **`LODGroupComponent`**（支持屏幕占比阈值覆盖、`lodBias`、`cullDistanceM`、`minScreenSize`、`forcedLod`、`occluderRole`、异构 LOD 槽位与 M4 `fadeMode` 预留）；未挂载时自动继承 M0 `.mesh` 内置 LOD | 兼容已有场景零改动；既支撑单资产自动多 LOD，也支撑建筑/定制树跨资产 LOD 切换与极小碎石远距自动剔除 |
| **诊断统计回读模式** | **双模式自动切换**：交互实时帧采用 2 帧环形 Staging 缓冲零阻塞异步回读；Headless / `render.refresh` / `screenshot` / `render.culling` 同步精确回读 64B `GpuCullStats` 与批次存活数 | 兼得实时流畅帧率与 AI Agent 截帧/自省单帧 100% 精确统计 |

---

## 2. 代码基线核查发现与反向架构修正

### 2.1 现有源码核查发现

深度核查 M1 完成后代码主干，识别出 7 项必须由 M2 正面解决的真实底层缺口与约束：

1. **`IRenderDevice` 已有 56 个虚函数，存在三项迫切需要理顺的结构性债务**：
   - **能力查询碎片化**：[Renderer.h](../../source/engine/Render/RHI/Renderer.h) 目前散落 `SupportsCompute()`、`SupportsRayTracing()`、`SupportsTextureFormat(...)`，若 M2/M3 继续按老路新增 `SupportsDrawIndirect()`、`SupportsDrawIndirectFirstInstance()`、`SupportsMultiDrawIndirect()` 等，虚表会持续膨胀；
   - **`ComputeDispatchDesc` 平行裸指针数组易错且不利于槽位复用**：现有 14 个平行指针+计数字段强假设资源按 `0..N-1` 连续排布；然而在 HLSL / DX11 中，Compute 的 `t` 槽位（`StructuredBuffer` 与 `Texture2D`）及 `u` 槽位（`RWByteAddressBuffer` 与 `RWTexture2D`）共享同一编号空间——若将 `HiZPyramid` 绑在 `t3` 而 `t0..t2` 为 Buffer，分离数组迫使调用方构造 `{nullptr, nullptr, nullptr, hiZ}` 稀疏数组，再加上 Mip 选择指针数组后可读性与安全性急剧恶化；且全仓库 `DispatchCompute` 调用方仅 5 个文件（[GPUParticleSystem.cpp](../../source/engine/Render/Particles/GPUParticleSystem.cpp)、[SkinningPass.cpp](../../source/engine/Render/Characters/SkinningPass.cpp)、[RtaoPass.cpp](../../source/engine/Render/Lighting/RtaoPass.cpp)、[RtShadowPass.cpp](../../source/engine/Render/Lighting/RtShadowPass.cpp)、[FbxPreviewSwitchTest.cpp](../../source/sample/FBXViewer/FbxPreviewSwitchTest.cpp)），共 8 处调用，重构迁移成本极低；
   - **`RenderOperator` 混杂历史遗留与不适配间接绘制的计数语义**：`RenderOperator` 仍带废弃的 `pMaterial` / `pMtlInst` 字段，且 [RhiDebug.cpp](../../source/engine/Render/RHI/RhiDebug.cpp) 的 `OnDraw` 假设 CPU 端已知 `IndexCount × InstanceCount`；若硬把 Indirect 参数塞进 `RenderOperator`，既臃肿又会污染 RHI 抓帧和三角形计数；
   - **同时明确重构边界**：`OpenGL` 后端（[GLRenderDeviceBase.h](../../source/engine/OpenGL/GLRenderDeviceBase.h)）与旧式 `BaseShader` 仍继承 `IRenderDevice`，因此本阶段应将旧式接口分区隔离而非一刀切删除，也不引入全量 CommandList / Explicit PSO 重写，保持稳健演进。
2. **DX11 `DispatchCompute` 缺失纹理与采样器绑定**：
   - Vulkan 后端（[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)）的 `DispatchCompute` 已完整支持纹理、采样器与 `recordInFrame`；
   - DX11 后端（[ShaderDX11.cpp](../../source/engine/DX11/ShaderDX11.cpp)）的 `DispatchCompute` 目前**仅绑定 `srvBuffers`、`uavBuffers`、`constantBuffers`**，完全忽略了纹理与采样器；配合重构后的显式槽位绑定表，DX11 可直接按 `slot` 统一合并 Buffer 与 Texture 的 SRV/UAV 绑定并校验槽位冲突，与 Vulkan 100% 严丝合缝。
3. **双后端 `CreateComputeTexture` 不支持多级 Mip 与 DX11 `FMT_R32F`**：
   - [TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp) 与 [VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp) 的 `CreateComputeTexture` 当前均限制 `desc.nMipLevels == 1`，且 DX11 未放开 `Surface::FMT_R32F`；
   - 构建 Hi-Z 深度金字塔需要 `FMT_R32F` 多级 Mip 存储纹理并支持逐 Mip 绑定为 SRV（读 Mip `m-1`）与 UAV（写 Mip `m`），且 Vulkan 端必须按 Mip 粒度独立追踪 `VkImageLayout` 发出精确子资源 Barrier，避免触发 Validation Error。
4. **DX11 默认深度缓冲不可采样 & Vulkan Compute 禁止嵌套在 RenderPass 内**：
   - [RendererDX11.cpp](../../source/engine/DX11/RendererDX11.cpp) 默认 SwapChain 深度为无 `SRV` 标志的 `DXGI_FORMAT_D24_UNORM_S8_UINT`；
   - [VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp) 明确检查 `!outputStack_.empty()` 时拒绝 `DispatchCompute`（Vulkan 规范不允许在 Active RenderPass 内录制 Compute Dispatch）；
   - 核查 [TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp) 与 [RendererVulkan.cpp](../../source/engine/vulkan/RendererVulkan.cpp)：双后端的 `CreateDepthTarget(w, h, Surface::FMT_D32F)` 均已原生支持 `DSV + SRV`，且 Vulkan 在 `EndOutputPass()` 时自动将可采样深度切至 `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`。因此 **Occluder Depth Pre-pass -> Hi-Z Build -> Compute Culling 必须在 `TryDrawFxaa` / `HdrScene::Draw` 之前的顶层（`outputStack_.empty()`）执行**，再将已填充的 `sceneDepthTarget_` 传入 `HdrScene::Draw` 复用。
5. **DX11 Indirect Args 硬件互斥约束 & Vulkan `drawIndirectFirstInstance` 特性缺口**：
   - DX11 硬件规范禁止同时设置 `D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS` 与 `D3D11_RESOURCE_MISC_BUFFER_STRUCTURED`；Indirect Args 缓冲必须搭配 **`GPUBufferViewType::Raw`**（HLSL `RWByteAddressBuffer`）；
   - 核查 [RendererVulkan.cpp](../../source/engine/vulkan/RendererVulkan.cpp)：当前设备创建未探测与启用 `VkPhysicalDeviceFeatures::drawIndirectFirstInstance`（以及 `multiDrawIndirect`），且 `DispatchCompute` 后的全局内存屏障未包含 `VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT` 与 `VK_ACCESS_INDIRECT_COMMAND_READ_BIT`。若未启用 `drawIndirectFirstInstance` 而在间接命令中写入非零 `firstInstance`，Vulkan Validation Layer 将直接报错。
6. **DX11 `vs_4_0` 反射边界与双流实例化高度契合**：
   - [ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp) 图形阶段采用 `vs_4_0` / `ps_4_0` 且仅允许 Compute 阶段反射 `StructuredBuffer` / `ByteAddressBuffer`；
   - 而双后端（[BufferDX11.cpp](../../source/engine/DX11/BufferDX11.cpp) / [VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)）早已支持 `GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_UNORDERED_ACCESS`（`Raw`，已由 `SkinningPass` 验证），且 [pbr-instanced.vs.hlsl](../../dev/data/shader/dx11/pbr-instanced.vs.hlsl) 已使用 Slot 1 的 64 字节 `GpuInstanceData`。采用 **Compute 压实至可见实例顶点流** 可零侵入复用全部现有图形管线与 Shader 反射契约。
7. **`FbxViewerVulkanShaders.cmake` 普通 Compute 编译参数缺漏**：
   - [FbxViewerVulkanShaders.cmake](../../source/cmake/FbxViewerVulkanShaders.cmake) 第 60 行编译普通（非 `vulkan_rt/`）Compute Shader 时缺少 `-I "${shader_root}"` 与 `-fvk-s-shift 192 0`（而 [VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp) 第 325 行反射端早已按 `compute ? 192 : 160` 映射），需在 M2.1 顺手补齐。
8. **`Scene` 遍历与 `scene.overlaps` 线性/平方瓶颈**：
   - [SceneRenderExtractor.cpp](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp) 每帧 `VisitPreOrder` 扫描全树并重复做 8 角点 `WorldBounds` 矩阵变换；
   - [SceneAgentBridge.cpp](../../source/engine/Scene/Agent/SceneAgentBridge.cpp) 的 `QueryOverlaps` 采用 $O(N^2)$ 双重嵌套循环；
   - 现有无 PS 深度着色器（[terrain-shadow-caster.vs.hlsl](../../dev/data/shader/dx11/terrain-shadow-caster.vs.hlsl)、[shadow-caster.vs.hlsl](../../dev/data/shader/dx11/shadow-caster.vs.hlsl)、[shadow-caster-instanced.vs.hlsl](../../dev/data/shader/dx11/shadow-caster-instanced.vs.hlsl)）的顶点变换顺序与主 PBR 通道逐操作一致，可直接复用于 Occluder Depth Pre-pass，实现 Early-Z 深度零误差且零额外图形 Shader 膨胀。

### 2.2 反向同步回整体路线图的调整

以下结论同步回写至 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md)：

- **RHI 现代层精准重构**：在 M2.1 统一整理 `IRenderDevice` 现代能力面（`RenderDeviceCaps`、`TextureView`、显式槽位 `ComputeDispatchDesc`、独立 `IndirectDrawDesc` + `ExecuteShaderDrawIndirect` + `ShaderProgram::DrawIndirect`），分区隔离 Legacy 接口；不做脱离主线的 CommandList/Explicit PSO 推倒重写；
- **M2 批处理架构定案**：双后端统一采用 **Material-Batched GPU Driven Indirect Draw + 双流可见实例压实**，不在 M2 引入 Vulkan-only Bindless Descriptor Indexing，确保 DX11/Vulkan 架构、Shader 与画质 100% 一致；
- **M2 Hi-Z 遮挡策略定案**：采用 **同帧 Occluder Depth Pre-pass + 同帧保守 Hi-Z Pyramid**，彻底放弃带历史帧状态的重投影/跨帧两阶段方案，守住单帧诊断确定性底线，同时提前向 M3 交付共享可读 `FMT_D32F` 场景深度缓冲；
- **M2 实例规模与空间分簇**：将 `InstanceComponent` 单节点上限扩展至 `1,000,000`，以 64 实例 Morton 空间簇实现 Workgroup 级早退剔除。

---

## 3. `IRenderDevice` 现代接口重构与双后端 RHI 扩展

涉及文件：[GPUBuffer.h](../../source/engine/Render/RHI/GPUBuffer.h)、[Renderer.h](../../source/engine/Render/RHI/Renderer.h)、[ShaderProgram.h](../../source/engine/Shader/ShaderProgram.h)、[ShaderProgram.cpp](../../source/engine/Shader/ShaderProgram.cpp)、[BufferDX11.cpp](../../source/engine/DX11/BufferDX11.cpp)、[ShaderDX11.cpp](../../source/engine/DX11/ShaderDX11.cpp)、[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)、[RendererDX11.cpp](../../source/engine/DX11/RendererDX11.cpp)、[VulkanInternal.h](../../source/engine/vulkan/VulkanInternal.h)、[RendererVulkan.cpp](../../source/engine/vulkan/RendererVulkan.cpp)、[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)、[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)、[HdrScene.h](../../source/engine/Render/PostProcess/HdrScene.h)、[HdrScene.cpp](../../source/engine/Render/PostProcess/HdrScene.cpp)、[RhiDebug.h](../../source/engine/Render/RHI/RhiDebug.h)、[RhiDebug.cpp](../../source/engine/Render/RHI/RhiDebug.cpp)、[FbxViewerVulkanShaders.cmake](../../source/cmake/FbxViewerVulkanShaders.cmake)，以及迁移的 5 个既有 `DispatchCompute` 调用方（[GPUParticleSystem.cpp](../../source/engine/Render/Particles/GPUParticleSystem.cpp)、[SkinningPass.cpp](../../source/engine/Render/Characters/SkinningPass.cpp)、[RtaoPass.cpp](../../source/engine/Render/Lighting/RtaoPass.cpp)、[RtShadowPass.cpp](../../source/engine/Render/Lighting/RtShadowPass.cpp)、[FbxPreviewSwitchTest.cpp](../../source/sample/FBXViewer/FbxPreviewSwitchTest.cpp)）。

### 3.1 `IRenderDevice` 渐进式重构边界与 `RenderDeviceCaps`

- **重构原则**：**理顺现代核心面、隔离历史遗留面、不做大爆炸重写**。
  - **在 [Renderer.h](../../source/engine/Render/RHI/Renderer.h) 中明确分区**：
    1. **Modern RHI Core**：设备能力查询（`GetCapabilities`）、现代资源创建（`CreateBuffer` / `CreateGeometryBuffer(desc)` / `CreateTexture2D*` / `CreateTextureCube` / `CreateTexture2DArray` / `CreateComputeTexture` / `CreateColorTarget` / `CreateDepthTarget` / `CreateShaderStage`）、RenderPass（`BeginRenderPass` / `EndRenderPass`）、状态与绑定（`SetRasterizerState` / `SetDepthStencilState` / `SetBlendState` / `BindConstantBuffer` / `BindShaderTexture` / `SetShaderSampler`）、绘制与计算（`ExecuteShaderDraw` / `ExecuteShaderDrawIndirect` / `DispatchCompute` / `DispatchTextures`）、光追与帧读回；
    2. **Legacy Compatibility（隔离注释区）**：`CreateGPUShaderObject`、`CreateTexture(File*)`、`CreateRenderTarget`、`SetRenderTarget`、`CreateShaderParameterBuffer`、`CreateShaderTextureBinding`、`CreateBlendState` / `CreateRasterizerState`、`ExecuteOperator`、`BindGraphicsProgram` / `BindMaterial` 保留现状供 OpenGL 与旧测试编译通过，新代码一律禁止调用。
  - **不引入的过度设计**：不在 M2 将 `IRenderDevice` 推倒改为 DX12/Vulkan 风格显式 `CommandList` / `PipelineStateObject` / `RenderGraph`（当前 DX11 ImmediateContext + Vulkan 自动缓存 Pipeline 稳定高效，推倒重做会波及三端平台与全部既有 Sample，投入产出比低）。
- **聚合能力结构体 `RenderDeviceCaps`**（取代不断新增 `Supports*()` 虚函数）：
  ```cpp
  struct RenderDeviceCaps
  {
      bool compute = false;
      bool rayTracing = false;
      bool drawIndirect = false;
      bool drawIndirectFirstInstance = false;
      bool multiDrawIndirect = false;
      bool textureCompressionBC = false;
      bool textureCompressionASTC = false;
      bool fillModeNonSolid = false;
      bool samplerAnisotropy = false;
      float maxSamplerAnisotropy = 1.0f;
      uint32 maxTexture2DSize = 0;
      uint32 maxComputeWorkGroupCount[3]{0, 0, 0};
  };
  ```
  - `IRenderDevice` 新增 `virtual RenderDeviceCaps GetCapabilities() const { return {}; }`；
  - 既有 `SupportsCompute()` / `SupportsRayTracing()` 保持保留（可由后端直接返回 `GetCapabilities().compute` / `.rayTracing`），全库零破坏；
  - Vulkan 后端（[RendererVulkan.cpp](../../source/engine/vulkan/RendererVulkan.cpp)）在 `Initialize` 探测并按支持情况启用 `available.drawIndirectFirstInstance` 与 `available.multiDrawIndirect`；DX11 在 Feature Level `>= 11_0` 时 `drawIndirect = true`、`drawIndirectFirstInstance = true`。

### 3.2 统一 `TextureView` 与显式槽位 `ComputeDispatchDesc`（重构 Compute 绑定）

1. **引入子资源纹理视图 `TextureView`**（同时服务 M2 Hi-Z 逐级 Mip 与 M3 CSM `Texture2DArray` 切片）：
   ```cpp
   struct TextureView
   {
       static constexpr uint32 kAllMips = 0xFFFFFFFFu;
       static constexpr uint32 kAllSlices = 0xFFFFFFFFu;

       const Texture* texture = nullptr;
       uint32 mipLevel = kAllMips;     // SRV: kAllMips=全链, 具体值=单级 Mip; UAV: 默认取 mip 0 或指定 Mip
       uint32 arraySlice = kAllSlices; // kAllSlices=全部切片, 具体值=单切片 (M3 预留)
   };

   struct ComputeBufferBinding   { uint32 slot = 0; const GPUBuffer* buffer = nullptr; };
   struct ComputeRWBufferBinding { uint32 slot = 0; GPUBuffer* buffer = nullptr; };
   struct ComputeTextureBinding  { uint32 slot = 0; TextureView view{}; };
   struct ComputeRWTextureBinding{ uint32 slot = 0; Texture* texture = nullptr; uint32 mipLevel = 0; uint32 arraySlice = 0; };
   struct ComputeSamplerBinding  { uint32 slot = 0; SamplerDesc sampler{}; };
   struct ComputeTlasBinding     { uint32 slot = 0; const RayTracingTLAS* tlas = nullptr; };
   ```
2. **重构 `ComputeDispatchDesc` 为显式槽位切片**（彻底告别 16 个易错平行指针与稀疏 `nullptr` 数组）：
   ```cpp
   struct ComputeDispatchDesc
   {
       GPUShaderObject* shader = nullptr;
       const ComputeBufferBinding*    constantBuffers = nullptr; uint32 constantCount = 0;
       const ComputeBufferBinding*    srvBuffers = nullptr;      uint32 srvBufferCount = 0;
       const ComputeTextureBinding*   srvTextures = nullptr;     uint32 srvTextureCount = 0;
       const ComputeRWBufferBinding*  uavBuffers = nullptr;      uint32 uavBufferCount = 0;
       const ComputeRWTextureBinding* uavTextures = nullptr;     uint32 uavTextureCount = 0;
       const ComputeSamplerBinding*   samplers = nullptr;        uint32 samplerCount = 0;
       const ComputeTlasBinding*      tlasBindings = nullptr;    uint32 tlasCount = 0;
       uint32 groupCountX = 0;
       uint32 groupCountY = 0;
       uint32 groupCountZ = 0;
       bool recordInFrame = false;
       const char* debugName = nullptr;
   };
   ```
   - 一次性迁移全部 5 个既有调用文件（8 处调用）及 [RhiDebug.cpp](../../source/engine/Render/RHI/RhiDebug.cpp) 的 `OnDispatchCompute`；
   - **DX11（[ShaderDX11.cpp](../../source/engine/DX11/ShaderDX11.cpp)）**：按显式 `slot` 构造合并的 `ID3D11ShaderResourceView*`（Buffer SRV + Texture SRV）与 `ID3D11UnorderedAccessView*`（Buffer UAV + Texture UAV）绑定表，若同一 `t`/`u` 槽位重复绑定则直接校验失败返回 `false`；同时绑定 `samplers`、`constantBuffers`，Dispatch 后清空全部绑定槽防 D3D11 读写冲突警告；
   - **Vulkan（[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)）**：在反射循环中按 `binding.slot` 直接查找对应的显式槽位条目（零稀疏占位），依据 `mipLevel` 选择整链 `img->view` 或单级 `img->mipViews[mip]`，并在 Compute 结束后的内存屏障中补上 `VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT` 与 `VK_ACCESS_INDIRECT_COMMAND_READ_BIT`。

### 3.3 Indirect Args 缓冲与独立间接绘制接口（`IndirectDrawDesc`）

1. **在 [GPUBuffer.h](../../source/engine/Render/RHI/GPUBuffer.h) 扩展**：
   ```cpp
   enum GPUBufferBindFlags : std::uint32_t
   {
       GPU_BUFFER_BIND_NONE             = 0,
       GPU_BUFFER_BIND_VERTEX           = 1u << 0,
       GPU_BUFFER_BIND_INDEX            = 1u << 1,
       GPU_BUFFER_BIND_CONSTANT         = 1u << 2,
       GPU_BUFFER_BIND_SHADER_RESOURCE  = 1u << 3,
       GPU_BUFFER_BIND_UNORDERED_ACCESS = 1u << 4,
       GPU_BUFFER_BIND_INDIRECT_ARGS    = 1u << 5,
   };

   // Identical binary layout to D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS and VkDrawIndexedIndirectCommand.
   struct DrawIndexedIndirectArgs
   {
       std::uint32_t indexCountPerInstance = 0;
       std::uint32_t instanceCount = 0;
       std::uint32_t startIndexLocation = 0;
       std::int32_t  baseVertexLocation = 0;
       std::uint32_t startInstanceLocation = 0;
   };
   static_assert(sizeof(DrawIndexedIndirectArgs) == 20, "DrawIndexedIndirectArgs must be 20 bytes.");
   ```
   - **DX11（[BufferDX11.cpp](../../source/engine/DX11/BufferDX11.cpp)）**：当含 `GPU_BUFFER_BIND_INDIRECT_ARGS` 时，校验 `usage == Default`（或无 UAV 的 `Immutable`）、`byteSize >= 20 && (byteSize % 4) == 0` 且 **`viewType != GPUBufferViewType::Structured`**（严格满足 DX11 硬件互斥约束），设置 `d3dDesc.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS`（与 `Raw` 合法共存）；
   - **Vulkan（[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)）**：附加 `VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT`。
2. **独立间接绘制描述符与接口（不污染遗留 `RenderOperator`）**：
   ```cpp
   struct IndirectDrawDesc
   {
       CGPUGeometryBuffer* geometryBuffer = nullptr;      // 必含 IndexBuffer
       const GPUBuffer* instanceBuffer = nullptr;         // 可选 Slot 1 实例顶点缓冲
       uint32 instanceBufferByteOffset = 0;               // Slot 1 起始字节偏移（兼作无 drawIndirectFirstInstance 回退）
       const GPUBuffer* indirectArgsBuffer = nullptr;     // 必含 GPU_BUFFER_BIND_INDIRECT_ARGS
       uint32 indirectArgsOffset = 0;                     // 字节偏移，4 字节对齐且 +20 <= buffer.byteSize
       CVertexFactory* vertexFactory = nullptr;
       RenderOperator::EPrimitiveType primType = RenderOperator::PT_TRIANGLELIST;
       const char* debugName = nullptr;
   };
   ```
   - `IRenderDevice` 新增：`virtual bool ExecuteShaderDrawIndirect(const IndirectDrawDesc&, const GPUShaderObject&) { return false; }`；
   - `ShaderProgram`（[ShaderProgram.h](../../source/engine/Shader/ShaderProgram.h) / [.cpp](../../source/engine/Shader/ShaderProgram.cpp)）抽出私有 `BindGraphicsState` / `UnbindGraphicsResources` 辅助方法，新增 `bool DrawIndirect(const IndirectDrawDesc& draw, const Parameters& view, const Parameters& material, const Parameters& object)`，零重复代码；
   - **双后端执行**：
     - DX11（[RendererDX11.cpp](../../source/engine/DX11/RendererDX11.cpp)）：绑定 Slot 0（偏移 0）、Slot 1（偏移 `instanceBufferByteOffset`）、IndexBuffer 与 InputLayout，执行 `ImmediateContext->DrawIndexedInstancedIndirect(indirect->Buffer(), desc.indirectArgsOffset)`；
     - Vulkan（[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)）：同上并执行 `vkCmdDrawIndexedIndirect(frame_, indirect->storage->buffer, desc.indirectArgsOffset, 1, sizeof(DrawIndexedIndirectArgs))`；当 `GetCapabilities().drawIndirectFirstInstance == false` 时，`GpuDrivenScene` 自动把 `startInstanceLocation` 设为 `0` 并通过 `instanceBufferByteOffset = lodVisibleOffset * 64` 完成零失效回退；
   - **统计与 RHI 抓帧**：`Profiler` 新增 `RecordIndirectDrawCall()`，[RhiDebugTracker](../../source/engine/Render/RHI/RhiDebug.h) 新增 `OnDrawIndirect(const IndirectDrawDesc&)`（记录 `type = "draw_indirect"` 与 `indirectArgsOffset`，避免将 GPU 未知的间接实例数误算成 `0` 污染普通三角形统计）。

### 3.4 多级 Compute Mip、`HdrScene` 外部深度共享与 Vulkan Compute 编译修正

1. **多级 Mip `CreateComputeTexture`（双后端统一）**：
   - 允许 `desc.nMipLevels >= 1`（`0` 自动推导完整 Mip 链，上限 `<= 16`），DX11 同步放开 **`Surface::FMT_R32F`**；
   - **DX11（[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)）**：`SampledTextureDx11` 保留完整 Mip 链默认 SRV（`HALHandle`），并逐级缓存 `mipSrvs[m]`（`MostDetailedMip = m, MipLevels = 1`）与 `mipUavs[m]`（`MipSlice = m`）；
   - **Vulkan（[VulkanInternal.h](../../source/engine/vulkan/VulkanInternal.h) / [VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)）**：`ImageStorage` 缓存逐级 `mipViews[m]` 并引入 `std::vector<VkImageLayout> mipLayouts` 独立追踪每级 Mip 布局，新增 `TransitionImageMip` / `TransitionAllMips` 发出精确子资源 `VkImageMemoryBarrier`，保证 Hi-Z 逐级读写与全链采样在 Vulkan Validation Layer 下零 Error / 零 Warning。
2. **`HdrScene` 外部可读深度共享（[HdrScene.h](../../source/engine/Render/PostProcess/HdrScene.h) / [.cpp](../../source/engine/Render/PostProcess/HdrScene.cpp)）**：
   - 新增向后兼容重载接收可选 `RenderTarget* externalDepth = nullptr`；当非空时，`HdrOpaque` Pass 配置 `opaquePass.depthTarget = externalDepth; opaquePass.useActiveDepth = false; opaquePass.clearDepth = false;` 直接复用顶层 Depth Pre-pass 写好的深度；`FBXViewer` 继续传 `nullptr` 保持原有行为与后续线框叠加零回归。
3. **修正 [FbxViewerVulkanShaders.cmake](../../source/cmake/FbxViewerVulkanShaders.cmake)**：
   - 为非 RT 的 `Compute` Shader 编译命令补齐 `-I "${shader_root}"` 与 `-fvk-s-shift 192 0`，与 [VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp) 反射偏移保持一致。

---

## 4. CPU 场景空间索引（`SceneSpatialIndex`）与 `LODGroupComponent`

### 4.1 增量动态 BVH：`SceneSpatialIndex`

新增 `source/engine/Scene/SceneSpatialIndex.h/.cpp`，由 [Scene](../../source/engine/Scene/Scene.h) 直接持有并通过 `scene.SpatialIndex()` 暴露。

#### 1. 数据结构与组件快速注册表

```cpp
enum SpatialCategoryMask : std::uint32_t
{
    SPATIAL_NONE      = 0,
    SPATIAL_MODEL     = 1u << 0, // 启用且可见的 ModelComponent
    SPATIAL_INSTANCED = 1u << 1, // 同时挂载启用的 InstanceComponent
    SPATIAL_TERRAIN   = 1u << 2, // 启用且可见的 TerrainComponent
    SPATIAL_LIGHT     = 1u << 3, // 启用的 LightComponent（含范围包围盒）
    SPATIAL_ALL       = 0xFFFFFFFFu,
};

struct SpatialFrustumPlanes
{
    // 归一化平面 ax + by + cz + d >= 0 表示在视锥内侧（左/右/下/上/近/远）
    Vector4f planes[6];
    static SpatialFrustumPlanes FromViewProj(const Matrix4f& viewProj);
};

class SceneSpatialIndex
{
public:
    void MarkNodeDirty(NodeId id);
    void MarkNodeRemoved(NodeId id);
    void Clear();

    // 批量刷新全部脏节点（Transform/Bounds/Active/Component 变更）；返回本次刷新节点数与重构次数。
    SpatialSyncStats FlushDirty(const Scene& scene);

    void QueryFrustum(const SpatialFrustumPlanes& frustum, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QueryAabb(const AABB& queryBox, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QuerySphere(const Vector3f& center, float radius, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QueryRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
        std::uint32_t mask, const std::function<void(NodeId, float tEnter)>& visitor) const;
    void QueryAllOverlaps(float minPenetration,
        const std::function<void(NodeId a, NodeId b, const AABB& overlapBox, float penetration)>& visitor) const;

    // 尚未取得有效包围盒的新增/待加载节点（确保 Prepare() 首帧不遗漏）
    const std::vector<NodeId>& PendingBoundsNodes() const;
    AABB GlobalBounds() const;
    SpatialIndexStats Stats() const;
};
```

- **动态 BVH 实现要点**：
  - 平面节点数组 `std::vector<BvhNode>` + 空闲节点链表（零频繁堆分配、缓存友好）；
  - **Fat AABB 松弛策略**：对叶节点真实紧致包围盒 `tightBounds` 向六面各外扩 `margin = max(0.05f, halfExtent * 0.15f)` 得到 `fatBounds`；微幅移动或动画抖动只要未越出 `fatBounds`，仅原地刷新 `tightBounds`，**零树修改**；
  - **SAH 最小表面积路径插入 + AVL 树旋转平衡**：保证无论节点按顺序阵列插入还是随机散布，树高始终维持 $O(\log N)$；
  - **视锥三态剪枝**：遍历内部节点时执行 `ClassifyAabbVsFrustum`（`Outside` 直接整子树剪枝；`Inside` 标记父级全包含，子树免做全部 6 平面测试直接收集；`Intersect` 继续下钻）。
- **脏标记挂接点（$O(1)$ 零树操作）**：
  - 在 [SceneNode.cpp](../../source/engine/Scene/SceneNode.cpp) 的 `MarkTransformDirty()`、`SetActive()`、`AttachComponentInternal()`、`RemoveComponentByType()`；
  - 在 [Scene.cpp](../../source/engine/Scene/Scene.cpp) 的节点创建/删除/Reparent/`Deserialize`；
  - 在 `ModelComponent::MarkGeometryDirty()`、`ModelComponent::SetStats()`、`InstanceComponent::MarkDirty()`、`TerrainComponent::MarkDirty()`；
  - 均仅调用 `scene_->MarkSpatialDirty(id)`（去重位集 + 脏队列），不在单次编辑 API 中执行昂贵树维护。
- **全局少量组件注册表（消除 `FindFirstComponent` / `FindComponents` 全树遍历）**：
  - `Scene` 同步维护 6 个小数组：`cameraNodes_`、`lightNodes_`、`environmentNodes_`、`postProcessNodes_`、`terrainNodes_`、`particleNodes_`，组件增删时 $O(1)$ 更新。在万级节点场景下查找相机/光源/环境/地形耗时从 $O(N)$ 降至 **$O(1)$**。

### 4.2 `SceneRenderExtractor` 视锥与阴影定向提取升级

升级 [SceneRenderExtractor.h](../../source/engine/Render/Pipeline/SceneRenderExtractor.h) / [.cpp](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp)：

```cpp
struct ExtractRenderOptions
{
    bool enableFrustumCulling = true;
    bool extractShadowCandidates = false;
    AABB shadowQueryBounds; // 非空时额外提取视锥外但位于阴影范围内的投射体
};
```

1. 调用 `scene.SpatialIndex().FlushDirty(scene)` 刷新本帧脏节点；
2. 直接从 `Scene` 组件注册表获取 Primary `Camera`、`Light`、`Environment`、`PostProcess`、`Particle`、`Terrain`；
3. 若 `hasCamera && options.enableFrustumCulling`：
   - 构造 `SpatialFrustumPlanes::FromViewProj(out.camera.viewProj)`；
   - 对 `SPATIAL_MODEL` 执行 `QueryFrustum`，仅将视锥可见节点加入 `out.dynamicModels` / `out.externalModels`；
   - 同时合并 `PendingBoundsNodes()` 中尚未生成 `localBounds_` 的新建模型节点（保证首次 `Prepare()` 加载网格后立刻回填真实 AABB 至 BVH）；
4. 阴影投射体防漏影机制：
   - `ExtractedRenderScene` 新增 `std::vector<ExtractedModelDraw> shadowOnlyModels`（或由阴影阶段调用 `scene.SpatialIndex().QueryAabb(shadowBounds, SPATIAL_MODEL, ...)`），确保**位于相机背后或视锥外但高耸入画的巨树/山岩仍能正确向画面内投射阴影**！
5. `Scene::ComputeSceneBounds()` 与 `SceneAgentBridge::QueryOverlaps()` 全面切换至 `SceneSpatialIndex`，`scene.overlaps` 在 2000 节点场景下从数十毫秒降至 `< 0.5 ms`。

### 4.3 `LODGroupComponent` 设计

新增 `source/engine/Scene/LODGroupComponent.h/.cpp`（接入 `TypeBuilder`、`SceneComponentRegistry` 与 `SceneSerializer`）：

```cpp
enum class OccluderRole : std::uint8_t
{
    Auto = 0,          // 不透明且世界包围球半径 >= r.GpuDriven.OccluderMinRadius 时作为 Occluder
    ForceOccluder = 1, // 强制纳入 Depth Pre-pass 写入 Hi-Z
    NeverOccluder = 2, // 永不写入 Depth Pre-pass（如植被、细碎石、透明/Mask 物体）
};

enum class LodFadeMode : std::uint8_t
{
    None = 0,
    CrossFadeDither = 1, // M2 持久化预留，M4 像素着色启用有序 Bayer Dither 过渡
};

struct LodGroupEntry
{
    std::uint32_t level = 0;      // 0..3
    std::string assetPath;        // 可选：异构跨资产 LOD（如 "asset://pine_impostor_01"），空则使用本节点 ModelComponent 对应级
    float screenSizeThreshold = 0.0f; // 0 = 自动继承
};

class LODGroupComponent final : public SceneComponent
{
public:
    float lodBias_ = 1.0f;
    float cullDistanceM_ = 0.0f;    // <= 0 表示无硬距离上限
    float minScreenSize_ = 0.006f;  // 屏幕高度占比低于该值时剔除（0 表示不按屏占比剔除）
    int   forcedLod_ = -1;          // -1 自动，0..3 强制锁定（优先于 ModelComponent::forcedLod_）
    std::array<float, 4> thresholdOverrides_{0.0f, 0.0f, 0.0f, 0.0f}; // 非零项覆盖默认阈值
    OccluderRole occluderRole_ = OccluderRole::Auto;
    LodFadeMode fadeMode_ = LodFadeMode::None;
    std::vector<LodGroupEntry> entries_;
};
```

- **解析优先级**：`LODGroupComponent::forcedLod_` > `ModelComponent::forcedLod_` > 按 `screenSize * lodBias_ * globalLodBias` 匹配 `thresholdOverrides_`（若全 0 则继承 `.mesh` 内置 `screenSizeThreshold`）；
- **零配置兼容**：不挂 `LODGroupComponent` 的节点自动套用默认策略（`lodBias = 1.0`、`cullDistanceM = 0`、`minScreenSize = 0.004`、`occluderRole = Auto`）。

---

## 5. GPU Driven 场景管理、空间分簇与同帧 Hi-Z 剔除管线

新增核心渲染模块：
- `source/engine/Render/Visibility/HiZPass.h/.cpp`（共享可读 `sceneDepthTarget_` 管理 + 保守 Hi-Z Depth Pyramid Compute 构建 + 调试读回/导出）；
- `source/engine/Render/Visibility/GpuDrivenScene.h/.cpp`（百万级实例注册、Morton 3D 空间分簇、Material-Batched 合批、Compute Culling 调度、Indirect Draw 发射与环形/同步统计回读）。

### 5.1 单帧确定性渲染主流程（严格适配 DX11 / Vulkan）

```mermaid
flowchart TB
    S0["0. SceneSpatialIndex.FlushDirty & 视锥提取\nPrepare 网格/贴图 + GpuDrivenScene 增量同步 (Morton 分簇)"]
    S1["1. Stage 1: Occluder Depth Pre-pass (顶层, outputStack 空)\n写入共享 sceneDepthTarget_ (FMT_D32F):\nCDLOD 地形 + 角色 + 大型不透明静态体 + 可选大半径遮挡实例簇"]
    S2["2. Stage 2: Hi-Z Pyramid Compute (顶层, outputStack 空)\nhiz-copy (Depth -> Mip0) + hiz-downsample (Mip0 -> MipN)\n非 2 的幂采用奇边 3x3 保守 max 规约"]
    S3["3. Stage 3: GPU Driven Culling Compute (顶层, outputStack 空)\ngpu-cull-clear + gpu-cull ([numthreads(64,1,1)])\nCluster 早退 -> 视锥/距离/LOD -> 4-tap Hi-Z 遮挡 -> LDS 聚合压实"]
    S4["4. Stage 4: Directional Shadow Pass\nSpatialIndex AABB 查询 + 可选 Shadow Frustum-only GPU 剔除 Indirect 绘制"]
    S5["5. Stage 5: Main Forward HDR Opaque Pass (HdrScene 复用 sceneDepthTarget_)\n地形/角色 Early-Z (LessEqual, depthWrite=false)\n可见 GPU 压实实例 DrawIndexedInstancedIndirect (LessEqual, depthWrite=true)"]
    S6["6. Stage 6: 后处理 (Bloom/Tonemap/FXAA) + 双模式统计回读\n交互: 2 帧环形异步回读 | Headless/refresh: 同步精确回读 -> SceneDiagnostics"]

    S0 --> S1 --> S2 --> S3 --> S4 --> S5 --> S6
```

> **Vulkan 零冲突保证**：Stage 1 `EndRenderPass()` 后，`outputStack_` 为空且 `sceneDepthTarget_` 已自动转至 `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`；Stage 2 & Stage 3 的全部 `DispatchCompute` 都在顶层录制（`recordInFrame = true`），完全满足 Vulkan 禁止在 Active RenderPass 内执行 Compute 的硬约束；Stage 5 进入 `HdrScene::Draw(..., sceneDepthTarget_)` 时直接无缝复用作深度附件。

### 5.2 百万级实例布局与 Morton 3D 空间分簇

1. **上限提升**：将 [InstanceComponent.h](../../source/engine/Scene/InstanceComponent.h) 中的 `kMaxInstances` 由 `100,000` 提升至 **`1,000,000`**（同时支持通过 CVar `r.GpuDriven.MaxTotalInstances` 配置全局预算上限，默认 `1,000,000`）。
2. **跨节点同原型合批（Auto-Instancing Batching）**：
   - 每个参与 GPU Driven 管线的对象（含全部启用的 `InstanceComponent` 节点，以及无骨骼、静态、数量达到阈值或共享原型的 `CatalogAsset` / `Procedural` / `GltfStatic` / `Primitive` 节点），在同步入库时将节点自身 `WorldMatrix` **预乘进每实例 64 字节 `GpuInstanceData`**（绘制时 `DrawParams.World = Identity`）；
   - 按 **`BatchKey = (meshKey, materialOverrideHash, receiveShadow, lodGroupSignature)`** 聚合为 `GpuDrawBatch`：
     - 例如场景中 Agent 用模板阵列放置了 500 个独立岩石节点 + 1 个包含 20 万块同款岩石的 `InstanceComponent`，全部合并进 **1 个 `GpuDrawBatch`**，4 级 LOD 至多仅产生 **4 次 `DrawIndexedInstancedIndirect`**！
   - 仅当原节点 `generationRevision_`、世界变换或材质属性变化时，才增量重建受影响批次的 GPU 数据，静态帧 **CPU 上传字节数 = 0**！
3. **30-bit Morton 空间重排分簇（64 实例/簇）**：
   - 当某批次实例数 `> 64` 时，先求全部实例中心的总 AABB，将每个中心归一化到 `[0, 1023]^3` 计算 30-bit Morton 交错码（10 bit per axis）并按 Morton 码排序；
   - 每连续 64 个实例组成一个 `GpuInstanceCluster`，计算该簇精确紧致世界包围球（取簇 AABB 中心或 Ritter 迭代包围球，半径加上单实例世界半径上界）；
   - 排序仅在实例生成/修改时于 CPU 执行一次（10 万实例 `< 4 ms`，100 万实例 `< 45 ms`），使空间相邻的 64 块岩石或树木紧挨在一起，令 GPU 剔除 Cluster 早退命中率提升 `5~10×`！
4. **严格对齐的 GPU 结构体（C++ 与 HLSL 逐字节一致）**：

```cpp
// 80 bytes per instance (uploaded to StructuredBuffer<GpuSceneInstance>, SRV t0)
struct alignas(16) GpuSceneInstance
{
    GpuInstanceData xformAndColor; // 64 B: row0, row1, row2 (已预乘 World), linearColor
    float worldSphere[4];          // 16 B: xyz = worldCenter, w = worldRadius
};
static_assert(sizeof(GpuSceneInstance) == 80);

// 32 bytes per cluster of 1..64 spatially coherent instances (StructuredBuffer<GpuInstanceCluster>, SRV t1)
struct alignas(16) GpuInstanceCluster
{
    float boundSphere[4];          // 16 B: xyz = clusterCenter, w = clusterRadius
    std::uint32_t firstInstance;   // 起始实例索引
    std::uint32_t instanceCount;   // 1..64
    std::uint32_t batchIndex;      // 所属 GpuDrawBatchDesc 索引
    std::uint32_t flags;           // bit0:castShadow, bit1:isOccluder, bit2:skipHiZ, bit3:receiveShadow
};
static_assert(sizeof(GpuInstanceCluster) == 32);

// 80 bytes per draw batch (StructuredBuffer<GpuDrawBatchDesc>, SRV t2)
struct alignas(16) GpuDrawBatchDesc
{
    std::uint32_t lodCount;              // 1..4
    std::int32_t  forcedLod;             // -1 自动, 0..3 锁定
    float         lodBias;               // 含节点与全局乘子
    float         cullDistanceSq;        // <= 0 不限
    float         minScreenSize;         // <= 0 不限
    float         pad0[3];
    float         lodThresholds[4];      // LOD0..LOD3 最小屏幕高度占比
    std::uint32_t lodArgIndices[4];      // 指向 IndirectArgsBuffer 的槽位索引 (每个槽位 20 B)
    std::uint32_t lodVisibleOffsets[4];  // 该 (Batch, LOD) 在 VisibleInstanceBuffer 中的起始实例下标
    std::uint32_t lodVisibleCapacities[4]; // 分配容量上限（防越界）
};
static_assert(sizeof(GpuDrawBatchDesc) == 80);

// 64 bytes global GPU culling counters (RWByteAddressBuffer, UAV u2)
struct alignas(16) GpuCullStats
{
    std::uint32_t totalClusters = 0;
    std::uint32_t clustersCulledFrustum = 0;
    std::uint32_t clustersCulledDistance = 0;
    std::uint32_t clustersCulledHiZ = 0;
    std::uint32_t totalInstances = 0;
    std::uint32_t instancesCulledFrustum = 0;
    std::uint32_t instancesCulledDistance = 0;
    std::uint32_t instancesCulledHiZ = 0;
    std::uint32_t visibleTotal = 0;
    std::uint32_t visibleByLod[4]{};
    std::uint32_t overflowDropped = 0;
    std::uint32_t pad[2]{};
};
static_assert(sizeof(GpuCullStats) == 64);
```

- **显存预算账单校验**：

| 实例规模 | `SceneInstance` (80B) | `Cluster` (32B) | `VisibleInstance` (64B，默认配额) | `IndirectArgs` + `BatchDesc` + `Hi-Z (1080p)` | 总计显存 |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **10 万实例** | `8.0 MB` | `0.05 MB` | `6.4 MB`（100% 最坏配额） | `< 2.5 MB` | **`~17 MB`** |
| **50 万实例** | `40.0 MB` | `0.25 MB` | `32.0 MB`（或按可视上限 `16 MB`） | `< 2.5 MB` | **`~59 ~ 75 MB`** |
| **100 万实例** | `80.0 MB` | `0.50 MB` | `64.0 MB`（或按可视上限 `32 MB`） | `< 2.5 MB` | **`~115 ~ 147 MB`** |

> **多 SubMesh 材质槽处理**：同一资产的某一 LOD 若含多个材质槽（如树干 + 树冠），它们共享同一组 `(Batch, LOD)` 的可见实例区间 `visibleInstanceBuffer_[lodVisibleOffsets[lod] .. +count]`，仅在 Indirect Args 缓冲中各自拥有 1 条 20 字节的 `DrawIndexedIndirectArgs`（`indexCount` / `firstIndex` / `baseVertex` 不同，而 `instanceCount` 与 `firstInstance` 相同；`gpu-cull` 只需原子写入主槽位并同步镜像更新同 LOD 其余 SubMesh 的 `instanceCount`，或将同一 Batch 的 SubMesh 槽位映射在 `BatchDesc` 中最多支持 `4` 个 SubMesh，超出时拆分为独立 Batch），**彻底避免重复存储多份可见实例变换**！

### 5.3 Stage 1：Occluder Depth Pre-pass 详情

1. `HiZPass` 持有分辨率自适应的 `std::unique_ptr<RenderTarget> sceneDepthTarget_`（`CreateDepthTarget(width, height, Surface::FMT_D32F)`）；
2. 开启顶层 `RenderPassDesc`：`colorTarget = nullptr, depthTarget = sceneDepthTarget_.get(), clearDepth = true, clearDepthValue = 1.0f, debugName = "DepthPrepass"`，深度状态 `DepthEnable = true, DepthWrite = true, DepthFunc = Less`；
3. 依次写入不透明大遮挡物（**零 Pixel Shader，纯顶点光栅化，直接复用已有深度着色器**）：
   - **CDLOD 地形**：调用 `TerrainRenderer::DrawDepth(extracted, error)` —— 复用已有 `terrain-shadow-caster.shader` 传入主相机 `viewProj`、`eye` 与本帧主视锥 `visiblePatches_`，与主 Opaque Pass 顶点坐标逐比特一致；
   - **角色与大型静态不透明网格**：`occluderRole != NeverOccluder`、非 Alpha Mask、且世界包围球半径 `>= r.GpuDriven.OccluderMinRadius`（默认 `2.5 m`），使用已有 `directional-shadow-caster.shader`；
   - **大型遮挡实例簇（可选，默认开启 `r.GpuDriven.OccluderInstances = 1`）**：对标记为 `isOccluder`（`ForceOccluder` 或不透明大巨石）的簇，在 Depth Pre-pass 之前先跑一次极轻量的 **Frustum-only 粗剔除**（关闭 Hi-Z，仅涉及少量巨石簇），再用 `directional-shadow-caster-instanced.shader` + `DrawIndexedInstancedIndirect` 写入 `sceneDepthTarget_`——使大型扫描巨石阵即使在平地上也能完整遮挡其背后成千上万的中小碎石与树木！

### 5.4 Stage 2：保守 Hi-Z Depth Pyramid 生成（非 2 的幂精确数学）

- **尺寸与格式约定**：
  - `hiZWidth = max(1u, (depthWidth + 1u) / 2u)`、`hiZHeight = max(1u, (depthHeight + 1u) / 2u)`（例如 `1280×720 -> 640×360`、`1920×1080 -> 960×540`）；
  - 创建单张多级 Mip 计算纹理 `hiZPyramid_`：`Surface::FMT_R32F`、`nMipLevels = 1 + floor(log2(max(hiZWidth, hiZHeight)))`（`640×360` 共 10 级 Mip，总显存仅 **`1.2 MB`**）；
  - 每一级 Mip 尺寸精确遵循硬件 Mipmap 公式 `mipW = max(1u, hiZWidth >> m)`、`mipH = max(1u, hiZHeight >> m)`。
- **奇边保守 `3×3 max` 规约（彻底杜绝非 2 的幂分辨率下的漏采样误剔）**：
  - `AuroraEngine` 双后端均采用标准 `[0, 1]` 深度（`0 = Near, 1 = Far`），保守遮挡规约算子为 **`max`**（只要任何源像素深度更大/更远，归并结果就取更远值，绝不低估遮挡物深度）：
    ```hlsl
    // dstCoord = (x, y) in [0, dstW-1] x [0, dstH-1], 对应源尺寸 (srcW, srcH)
    uint2 srcBase = dstCoord * 2;
    float d = max(
        max(LoadSrc(srcBase + uint2(0, 0)), LoadSrc(min(srcBase + uint2(1, 0), srcMax))),
        max(LoadSrc(min(srcBase + uint2(0, 1), srcMax)), LoadSrc(min(srcBase + uint2(1, 1), srcMax))));

    // 当源宽度为奇数且处于最右边界时，额外纳入最右 1 列参与 max（涵盖 3x2 / 3x3）
    bool extraX = (srcW & 1u) != 0u && (dstCoord.x == dstW - 1u) && (srcBase.x + 2u < srcW);
    bool extraY = (srcH & 1u) != 0u && (dstCoord.y == dstH - 1u) && (srcBase.y + 2u < srcH);
    if (extraX)
        d = max(d, max(LoadSrc(uint2(srcBase.x + 2u, srcBase.y)),
                       LoadSrc(uint2(srcBase.x + 2u, min(srcBase.y + 1u, srcMax.y)))));
    if (extraY)
        d = max(d, max(LoadSrc(uint2(srcBase.x, srcBase.y + 2u)),
                       LoadSrc(uint2(min(srcBase.x + 1u, srcMax.x), srcBase.y + 2u))));
    if (extraX && extraY)
        d = max(d, LoadSrc(uint2(srcBase.x + 2u, srcBase.y + 2u)));
    ```
  - **数学严格性**：归纳可得任意 Mip `m` 的任意纹素 `(x, y)` 必然覆盖对应全分辨率深度区域且满足 `hiZ[m](x,y) >= max(所有被覆盖原始深度像素)`，在任意窗口比例（`1280×720`、`1366×768`、`1920×1080`、任意缩放拖拽尺寸）下均 **0% 误剔**！
- **执行 Dispatch**：
  - Pass 0（`hiz-copy.cs.hlsl`，`[numthreads(8, 8, 1)]`）：`srvTextures = {{0, {sceneDepthTarget_, kAllMips}}}`，`uavTextures = {{0, hiZPyramid_, 0}}`；
  - Pass `1 .. mipLevels-1`（`hiz-downsample.cs.hlsl`，`[numthreads(8, 8, 1)]`）：依次绑定 `srvTextures = {{0, {hiZPyramid_, m - 1}}}`、`uavTextures = {{0, hiZPyramid_, m}}`。全程 `Load` 整数寻址，无需 Sampler，总 GPU 耗时 `< 0.15 ms`。

### 5.5 Stage 3：Workgroup-Cluster 早退与 LDS 聚合压实（`gpu-cull.cs.hlsl`）

1. **前置复位（`gpu-cull-clear.cs.hlsl`）**：单次 Dispatch 清零全部活跃 `IndirectArgs[k].instanceCount` 与 64B `GpuCullStats`（保留 `indexCount` / `firstIndex` / `baseVertex` / `firstInstance` 静态字段不变）。
2. **主剔除核心逻辑（`[numthreads(64, 1, 1)]`，`groupCountX = activeClusterCount`）**：
   - **Step 1：Cluster 级早退（仅 `groupThreadId == 0` 执行，经 `groupshared uint sClusterState` 广播）**：
     1. 6 平面视锥测试：`any(dot(plane[p].xyz, center) + plane[p].w < -radius)` -> 整簇视锥剔除（累加 `clustersCulledFrustum` 与 `instancesCulledFrustum += count`）；
     2. 距离测试：若 `cullDistanceSq > 0` 且 `max(0, length(center - camPos) - radius)^2 > cullDistanceSq` -> 整簇距离剔除；
     3. Hi-Z 保守遮挡测试（当 `HiZEnabled && !(cluster.flags & SKIP_HIZ)`）：
        - 将球体保守外接 AABB（`center ± radius`）转换到视角空间与裁切空间；
        - **近平面安全守卫**：若任意角点 `clip.w <= nearPlane`（相机位于包围盒内部或跨越近平面），直接判为可见跳过 Hi-Z，彻底杜绝近裁面误剔；
        - 计算 8 角点投影后的紧致 NDC 矩形 `[minU, maxU] × [minV, maxV]`（Y 轴映射对齐 DX11/Vulkan 顶部为 `0`）与最近深度 `objMinZ = min(clip.z / clip.w)`；
        - 计算矩形在 Mip 0 像素空间覆盖尺寸 `rectW = (maxU - minU) * hiZWidth`、`rectH = (maxV - minV) * hiZHeight`；
        - 选择 Mip 级：`mip = clamp((int)ceil(log2(max(max(rectW, rectH), 1.0))), 0, maxHiZMip)`（保证矩形在所选 Mip 上跨度 `<= 1` 纹素，从而 4 个角点整数坐标 `2×2` `Load` 严格覆盖整个投影区域）；
        - 采样 4 角点深度取最大值 `occluderMaxZ = max(max(z00, z10), max(z01, z11))`；
        - 若 `objMinZ > occluderMaxZ + depthBias`（默认 `depthBias = 1e-4`），整簇被遮挡，累加 `clustersCulledHiZ` 与 `instancesCulledHiZ += count`；
     4. `GroupMemoryBarrierWithGroupSync()`；若 `sClusterState == 0`，**64 个线程直接 `return`（0 字节单实例全局内存读取）！**
   - **Step 2：单实例精细测试 + 屏幕占比 LOD 选择（64 线程并行）**：
     1. 读入 `GpuSceneInstance inst = SceneInstances[cluster.firstInstance + lane]`；
     2. 单实例视锥测试 -> 距离剔除 -> 计算屏幕高度占比：
        $$\text{screenSize} = \frac{2.0 \cdot r_{\text{world}}}{\max(d_{\text{cam}}, 10^{-4}) \cdot \tan(\text{fovY} / 2)} \cdot \text{batch.lodBias}$$
        若 `batch.minScreenSize > 0 && screenSize < batch.minScreenSize` -> 距离剔除；
     3. 选择 LOD `0 .. batch.lodCount - 1`（`forcedLod >= 0` 直接锁定，否则匹配 `lodThresholds[]`）；
     4. 若 `HiZEnabled && !(cluster.flags & SKIP_HIZ)`，执行单实例精确 Hi-Z 4-tap 测试（若被遮挡累加 `instancesCulledHiZ`）；
   - **Step 3：LDS Group-Shared 聚合 + 每 LOD 单次全局原子加**：
     ```hlsl
     groupshared uint sLodCount[4];
     groupshared uint sLodGlobalBase[4];
     if (lane < 4) sLodCount[lane] = 0;
     GroupMemoryBarrierWithGroupSync();

     uint localSlot = 0;
     if (alive)
         InterlockedAdd(sLodCount[selectedLod], 1, localSlot);
     GroupMemoryBarrierWithGroupSync();

     if (lane < batch.lodCount && sLodCount[lane] > 0)
     {
         const uint argByteOffset = batch.lodArgIndices[lane] * 20u + 4u; // instanceCount field
         uint prevCount = 0;
         IndirectArgs.InterlockedAdd(argByteOffset, sLodCount[lane], prevCount);
         // 同步多 SubMesh 镜像计数并截断上限防越界
         sLodGlobalBase[lane] = prevCount;
         // 累加全局统计 visibleTotal / visibleByLod[lane]
     }
     GroupMemoryBarrierWithGroupSync();

     if (alive)
     {
         const uint dstIndex = sLodGlobalBase[selectedLod] + localSlot;
         if (dstIndex < batch.lodVisibleCapacities[selectedLod])
         {
             const uint byteOffset = (batch.lodVisibleOffsets[selectedLod] + dstIndex) * 64u;
             StoreGpuInstanceData64(VisibleInstances, byteOffset, inst.xformAndColor);
         }
         else
         {
             // 记录 overflowDropped，并由后续保护或回退容量截断
         }
     }
     ```
   - **容量防溢出保护**：若任一帧检测到 `overflowDropped > 0`，下一帧自动按 2 倍扩容 `visibleInstanceBuffer_` 并在诊断日志与 `render.culling` 中明示 `overflow_dropped`，确保既绝不发生 GPU 越界写崩溃，又能被自动化回归第一时间捕获！

### 5.6 Stage 4 & Stage 5：绘制提交、Early-Z 复用与阴影协同

1. **主 Opaque Pass Early-Z 协同**：
   - `TerrainRenderer::DrawOpaque` 新增可选参数 `bool depthPrepassed = false`：当为 `true` 时将深度状态切换为 `DepthFunc::LessEqual`、`depthWrite = false`，免去整片地形重复深度写入并让被前方山坡/建筑遮挡的复杂 4 层 Triplanar 像素被硬件 Early-Z 100% 剔除；
   - 已参与 Depth Pre-pass 的角色与大静态体同样使用 `DepthFunc::LessEqual`；
   - `GpuDrivenScene::DrawOpaque` 遍历各 `GpuDrawBatch` -> 遍历各活跃 `lod = 0 .. lodCount-1` -> 遍历该 LOD 下各 SubMesh：
     - 仅在材质变更时切换 4 槽贴图与 `MaterialParams`；
     - 复用 [routed-opacity.hlsli](../../dev/data/shader/dx11/routed-opacity.hlsli) 中现成的 `float MaterialParamsPad`（重命名为 `float DrawLodLevel`），写入 `static_cast<float>(lod)`，供 `RenderVisualizationMode::LodHeatmap` 直接着色；
     - 设置 `DrawParams.World = Matrix4f::IDENTITY`（因 `GpuInstanceData` 已预乘世界矩阵），提交 `DrawIndexedInstancedIndirect`！
     - GPU 自动以零代价跳过 `instanceCount == 0` 的空桶。
2. **定向阴影 Pass 协同**：
   - 主阴影 Pass 先用 `scene.SpatialIndex().QueryAabb(shadowBounds, SPATIAL_MODEL)` 收集常规静态阴影投射体（确保视锥外也能投射阴影）；
   - 对 GPU Driven 实例，在 `shadowPass_.Render(...)` 的 `extraCasters` 回调中触发一次极轻量 **Shadow Frustum-only Culling Pass**（复用同一份 `gpu-cull.cs.hlsl`，传入 `lightWorldToClip` 的 6 平面、`HiZEnabled = 0`、`minLod = min(1, lodCount-1)` 降级阴影几何复杂度），再用 `shadow-caster-instanced` + `DrawIndexedInstancedIndirect` 渲染阴影，避免百万远景实例拖垮定向阴影图！
3. **优雅回退（Graceful Fallback）**：
   - 当 `!GRenderDevice->GetCapabilities().compute`、`!GRenderDevice->GetCapabilities().drawIndirect` 或 CVar `r.GpuDriven.Enabled == false` 时，`SceneDynamicRenderer` 自动无缝退回现有 CPU `DrawIndexedInstanced` 路径，确保任何设备/平台零破坏。

---

## 6. Shader 清单与寄存器契约（严格零冲突校验）

所有 M2 新增 Shader 均置于 `dev/data/shader/dx11/`，由 `ShaderPackDX11`（`cs_5_0`）与 `FbxViewerVulkanShaders.cmake`（DXC `cs_6_0 -> SPIR-V 1.1` + `spirv-val`）双端自动编译打包；Depth Pre-pass **零新增图形 Shader**，直接复用现有无 PS 深度着色器。

| Shader ID | 源文件 | Pass | 寄存器绑定契约（严格遵守 `ComputeParams` 命名规范） |
| :--- | :--- | :---: | :--- |
| **`hiz-copy`** | `hiz-copy.cs.hlsl` | `Compute` | `b0`: `ComputeParams` (`SrcSize`, `DstSize`)；`t0`: `Texture2D<float> SceneDepth`；`u0`: `RWTexture2D<float> HiZMip0` |
| **`hiz-downsample`** | `hiz-downsample.cs.hlsl` | `Compute` | `b0`: `ComputeParams` (`SrcSize`, `DstSize`)；`t0`: `Texture2D<float> SrcHiZ`；`u0`: `RWTexture2D<float> DstHiZ` |
| **`gpu-cull-clear`** | `gpu-cull-clear.cs.hlsl` | `Compute` | `b0`: `ComputeParams` (`ArgCount`)；`u0`: `RWByteAddressBuffer IndirectArgs`；`u1`: `RWByteAddressBuffer CullStats` |
| **`gpu-cull`** | `gpu-cull.cs.hlsl` | `Compute` | `b0`: `ComputeParams`（`ViewProj`、6 视锥平面、`CameraPos`、`TanHalfFovY`、`NearPlane`、`HiZSize`、`MaxHiZMip`、`DepthBias`、`ClusterCount`、`Flags`）；`t0`: `StructuredBuffer<GpuSceneInstance>`；`t1`: `StructuredBuffer<GpuInstanceCluster>`；`t2`: `StructuredBuffer<GpuDrawBatchDesc>`；`t3`: `Texture2D<float> HiZPyramid`；`u0`: `RWByteAddressBuffer IndirectArgs`；`u1`: `RWByteAddressBuffer VisibleInstances`；`u2`: `RWByteAddressBuffer CullStats` |

- **图形着色器增量改动（零新增槽位）**：
  - [routed-opacity.hlsli](../../dev/data/shader/dx11/routed-opacity.hlsli)：`cbuffer MaterialParams : register(b2)` 末位原有 `float MaterialParamsPad;` 启用为 `float DrawLodLevel;`（零字节扩容）；
  - [visualization.hlsli](../../dev/data/shader/dx11/visualization.hlsli)：`SelectVisualizationColor` 扩展 `mode == 14`（`LodHeatmap`），根据 `DrawLodLevel` 输出标准热力色（LOD0 绿 / LOD1 蓝 / LOD2 黄 / LOD3 橙红）。

---

## 7. 诊断统计回接、调试开关与 AI Agent 控制平面协议

### 7.1 `SceneDiagnostics`、`RenderVisualizationMode` 与 CVar 扩展

1. **新增 CVar 调试开关（`RegisterGpuDrivenCVars()`）**：
   - `r.GpuDriven.Enabled`（`bool`, 默认 `true`）：总开关（关闭即回退 CPU 路径，便于 A/B 画质与性能对比）；
   - `r.GpuDriven.HiZEnabled`（`bool`, 默认 `true`）：开关 Hi-Z 遮挡剔除（可一键验证山体遮挡剔除前后的实例数与帧耗时差异）；
   - `r.GpuDriven.FreezeCulling`（`bool`, 默认 `false`）：**冻结剔除视锥与 Hi-Z 结果**，允许自由移动观察相机从侧面直接观察视锥裁剪范围与山脊背后的 Hi-Z 遮挡剔除空洞；
   - `r.GpuDriven.LodBias`（`float`, 默认 `1.0`）：全局 LOD 屏幕占比乘子；
   - `r.GpuDriven.OccluderInstances`（`bool`, 默认 `true`）与 `r.GpuDriven.OccluderMinRadius`（`float`, 默认 `2.5`）；
   - `r.GpuDriven.ReadbackMode`（`auto | async | sync`，默认 `auto`：实时交互用 2 帧环形异步零阻塞回读，Headless / `render.refresh` / `screenshot` 自动强制同步精确回读）。
2. **`SceneFrameInfo` 与 `render.capabilities` / `render.stats` 回接（[SceneDiagnostics.h](../../source/engine/Render/Diagnostics/SceneDiagnostics.h) / [.cpp](../../source/engine/Render/Diagnostics/SceneDiagnostics.cpp)）**：
   - `render.capabilities` 新增字段：
     - `gpu_driven_culling`: `bool`
     - `hiz_occlusion_culling`: `bool`
     - `draw_indirect`: `bool`
     - `draw_indirect_first_instance`: `bool`
     - `multi_draw_indirect`: `bool`
     - `max_instances_per_node`: `1000000`
   - `render.stats` 新增 `gpu_driven` 与 `spatial_index` 对象：
     ```json
     "gpu_driven": {
       "enabled": true,
       "hiz_enabled": true,
       "depth_prepass": true,
       "readback_exact": true,
       "batches": 18,
       "indirect_draws": 54,
       "total_clusters": 1564,
       "clusters_culled_frustum": 812,
       "clusters_culled_hiz": 405,
       "total_instances": 100000,
       "culled_frustum": 54210,
       "culled_distance": 8120,
       "culled_hiz": 24890,
       "visible_instances": 12780,
       "visible_by_lod": [420, 1840, 4120, 6400],
       "overflow_dropped": 0
     },
     "spatial_index": {
       "indexed_nodes": 1284,
       "dirty_flushed": 3,
       "frustum_passed": 241
     }
     ```
   - `RenderVisualizationMode`（[RenderVisualization.h](../../source/engine/Render/Diagnostics/RenderVisualization.h)）新增 `LodHeatmap = 14`（字符串 `"lod_heatmap"` / `"lod-heatmap"`）。

### 7.2 新增与增强 Agent 命令清单

在 [SceneDiagnostics.cpp](../../source/engine/Render/Diagnostics/SceneDiagnostics.cpp) 与 [SceneAgentBridge.cpp](../../source/engine/Scene/Agent/SceneAgentBridge.cpp) 注册/增强：

| 命令 | 权限 | 主要参数 | 返回要点（默认 `detail="summary"`） |
| :--- | :--- | :--- | :--- |
| **`render.culling`** | `ReadOnly` | 可选 `offset`、`limit`（默认 32，上限 128）、`detail: "summary\|full"` | 完整 GPU 剔除账单：Hi-Z 分辨率/Mip 数、视锥/距离/Hi-Z 剔除率、Cluster 早退率、LOD0~3 分布、是否冻结剔除；`full` 下分页返回各 `GpuDrawBatch` 的输入/存活/分 LOD 实例数与关联节点数 |
| **`scene.query_spatial`** | `ReadOnly` | `shape: "aabb"\|"sphere"\|"frustum"\|"ray"` + 对应几何参数、可选 `categories`、`offset`、`limit`（默认 64，上限 256）、`count_only` | 基于 `SceneSpatialIndex` 的高速 3D 空间查询，返回命中节点 ID/路径/世界包围盒及 `truncated` / `next_offset` |
| **`scene.overlaps`**（增强） | `ReadOnly` | 保持现有参数 100% 兼容 | 底层切换为 `SceneSpatialIndex::QueryAllOverlaps`（$O(N \log N + K)$），协议与输出字段零破坏 |
| **`rhi.export_target`**（增强） | `ReadOnly` | `attachment` 新增支持 `"hiz_mip0"` .. `"hiz_mipN"` 与 `"scene_depth"` | 导出指定 Hi-Z 深度金字塔 Mip 级的灰度/伪彩 PNG 及 `[min, max]` 深度统计，供多模态 Agent 直接检验遮挡体轮廓 |

### 7.3 Python CLI / SDK 扩展范例

同步扩展 [aurora_client.py](../../tools/agent/aurora_client.py)、[aurora_cli.py](../../tools/agent/aurora_cli.py) 与 [scene_templates.py](../../tools/agent/scene_templates.py)：

```powershell
# 查看 GPU Driven 剔除率、Hi-Z 山体遮挡效果与 LOD 分布
python .\tools\agent\aurora_cli.py render culling --session outdoor
python .\tools\agent\aurora_cli.py render culling --session outdoor --detail full

# 切换 LOD 热力图或冻结剔除视锥开展可视化排查
python .\tools\agent\aurora_cli.py scene set --session outdoor --node /PostProcess --prop visualization_mode --value lod_heatmap
python .\tools\agent\aurora_cli.py cvar set --session outdoor --name r.GpuDriven.FreezeCulling --value true

# 高速 3D 空间范围检索
python .\tools\agent\aurora_cli.py scene query-spatial --session outdoor --sphere 0,0,0,60 --limit 32
```

---

## 8. 子阶段拆解（M2.1 ~ M2.4）与分层验收标准

将 M2 收敛为 **4 个边界清晰、体量均衡、每阶段独立可闭环验证**的紧凑子阶段：

| 子阶段 | 核心工程内容 | 验收标准（分层验证） |
| :--- | :--- | :--- |
| **M2.1：RHI 现代层重构与双后端底座** | 1. **渐进式整理 `IRenderDevice`**：新增 `RenderDeviceCaps` 聚合查询、引入 `TextureView` 与显式槽位 `ComputeDispatchDesc`（一次性迁移既有 5 个调用文件与 `RhiDebugTracker`）、独立 `IndirectDrawDesc` + `ExecuteShaderDrawIndirect` + `ShaderProgram::DrawIndirect` + `RhiDebugTracker::OnDrawIndirect`，将旧式兼容虚函数分区隔离。<br>2. **双后端能力落地**：`GPU_BUFFER_BIND_INDIRECT_ARGS` + `DrawIndexedIndirectArgs`（DX11 `Raw` 约束、Vulkan `drawIndirectFirstInstance`/`multiDrawIndirect` 与 `DRAW_INDIRECT` 屏障）；双后端 `CreateComputeTexture` 多级 Mip（DX11 放开 `FMT_R32F`、Vulkan 逐 Mip Layout 屏障）；补齐 DX11 `DispatchCompute` 纹理/采样器显式槽位绑定；修正 `FbxViewerVulkanShaders.cmake` 普通 Compute 参数；扩展 `HdrScene::Draw` 接收可选外部可读深度。 | 编译通过 + 既有粒子/蒙皮/RTAO/RTShadow 零回归；`GaUnitTests` / 双后端 RHI 自测验证 DX11 & Vulkan 均跑通 `Compute 写 IndirectArgs -> ExecuteShaderDrawIndirect` 与多级 Compute Mip 逐级降采样读写；Vulkan 零 Validation Error |
| **M2.2：CPU 动态 BVH 空间索引与 `LODGroupComponent`** | 1. 实现 `SceneSpatialIndex`（动态 BVH + 15% Fat AABB + SAH + 局部树旋转 + 延迟脏队列 `FlushDirty`）及 `Scene` 轻量组件注册表，接通全场景节点与组件脏通知钩子。<br>2. 升级 `SceneRenderExtractor` 视锥提取与阴影 AABB 防漏影提取；`Scene::ComputeSceneBounds` 与 `scene.overlaps` 切换至 BVH 自交遍历（$O(N^2) \to O(N \log N + K)$）。<br>3. 新增 `LODGroupComponent` 反射与序列化；在 `SceneAgentBridge` 注册 `scene.query_spatial`。 | `GaUnitTests` 覆盖 10,000 节点动态 BVH 增删改/视锥/球体/射线/重叠查询与暴力穷举 **100% 一致**；2,000 节点 `scene.overlaps` `< 2 ms`；`LODGroupComponent` 序列化往返与 `scene.query_spatial` 单测通过 |
| **M2.3：同帧 Depth Pre-pass、Hi-Z 金字塔与百万级 GPU Driven 剔除管线** | 1. 实现 `HiZPass`（共享 `FMT_D32F` 深度、`hiz-copy`、`hiz-downsample` 奇边 3×3 保守 `max` 规约）与 `TerrainRenderer::DrawDepth`，接入 `CharacterSample` 顶层 Depth Pre-pass 并在 `HdrScene` 复用 Early-Z。<br>2. `InstanceComponent::kMaxInstances` 升至 `1,000,000`；实现 `GpuDrivenScene`（跨节点 Material-Batched 合批、30-bit Morton 64-实例空间分簇、`gpu-cull-clear`、`gpu-cull` Workgroup 早退 + 4-tap Hi-Z + LDS 聚合压实、双流 `DrawIndirect`、阴影 Frustum-only Indirect 协同、容量防溢出保护与无 Compute 优雅回退）；接入 `CharacterSample` 与 `FBXViewer`。 | 非 2 的幂窗口（如 `1003×617`）Hi-Z 逐级保守性对比零低估；百米山脊前后 `100,000` 扫描岩石/树木实测：面向山脊时 `instances_culled_hiz > 80%`、`clusters_culled_hiz > 70%`，高空俯视零误剔，CPU DrawCall 恒定 `O(原型材质 × LOD)`；开关 `r.GpuDriven.Enabled` 同视角截图一致；`500,000 ~ 1,000,000` 实例稳定渲染无越界/OOM；DX11 & Vulkan 双后端画面一致且 Vulkan 零错误 |
| **M2.4：诊断回接、可视化调试、Agent 控制平面与全量验收** | 1. 实现双模式（2 帧环形异步 + 诊断同步）`GpuCullStats` 回读；扩展 `SceneDiagnostics`、`render.capabilities`、`render.stats`、`render.culling`、`rhi.export_target`（Hi-Z Mip 导出）、`RenderVisualizationMode::LodHeatmap` 与 `r.GpuDriven.FreezeCulling` 等 CVar。<br>2. 扩展 Python SDK/CLI，新增十万级室外山脊范例 `tools/agent/examples/nordic_boulder_field.json`、端到端回归测试 `tools/agent/tests/test_gpu_driven_culling.py` 与技能文档 `docs/agent/skills/gpu-driven-and-lod.md`，跑通全量双后端验收。 | 权限隔离校验通过；`render.refresh` 后 `render.culling` 100% 单帧确定；`lod_heatmap` 与 `FreezeCulling` 视觉验证清晰；`ctest -L cpu` 零新增失败、Python 全量 unittest 通过、`CharacterSample` & `FBXViewer` DX11/Vulkan 双后端 `playthrough` 全部通过且 Vulkan `logs.query(min_severity="error") == 0` 零 Validation Error |
