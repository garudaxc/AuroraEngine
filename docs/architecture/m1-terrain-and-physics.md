# 阶段 M1 详细设计：可碰撞程序化地形系统与裁剪版 Jolt 物理底座

> [!IMPORTANT]
> **文档定位**：本文档为 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md) 中 **阶段 M1** 的独立详细设计，覆盖已拍板的技术决策、代码级 RHI 扩展、**统一纹理对象抽象层（同时支持外部文件加载与运行时程序化生成）**、**后台异步 Worker 线程纹理块压缩与主线程分帧上传**、四叉树 CDLOD 渲染、裁剪版 Jolt Physics 集成、角色/相机碰撞重构、Agent `terrain.*` / `physics.*` 协议与分层验收标准。实施与实测过程中如发现新约束，可直接修订本文档并将结论反向同步回整体路线图。

---

## 1. 目标、定位与已拍板的设计决策

M1 的核心目标是打破 `CharacterSample` 长期硬编码 `z = 0` 平面的限制，建立**百米至公里级三维起伏地形渲染与真实物理碰撞底座**，使角色能够在复杂山地与 M0 扫描巨石/树木间自然行走、跳跃、上台阶与滑坡，相机具备防穿地/穿墙约束，同时让 AI Agent 通过纯声明式程序化参数实时生成地形并执行物理空间查询。

| 决策项 | 已定案方案 | 关键理由与边界 |
| :--- | :--- | :--- |
| **物理与碰撞后端** | **集成裁剪版 `Jolt Physics`**（MIT 纯 C++17），通过宏裁剪 + CMake 白名单 + 最小类型注册剥离 `Vehicle` / `SoftBody` / `Ragdoll` / `ObjectStream` / `DebugRenderer` | 工业级 `HeightFieldShape`、`ConvexHullShape`、`CapsuleShape` 与 `CharacterVirtual` 开箱即用；为未来可能的刚体互动保留演进空间，同时借 LTCG / `--gc-sections` 严控 Windows / Android / HarmonyOS 三端体积增量 |
| **地形几何 LOD 架构** | **四叉树 CDLOD + 硬件实例化 Patch + 连续顶点 Morph** | 整片公里级地形仅需 **1 次 `DrawIndexedInstanced`**；支持精确 3D 视锥剔除与阴影通道复用；连续 Morph 彻底消除 T-Junction 裂缝与 LOD 弹出，且单帧 100% 确定 |
| **地形多层 PBR 与 RHI** | 补齐双后端 RHI **`Texture2DArray`** 与 **`FMT_R16_UNORM`**；默认 **4 层扫描/程序化 PBR 地表**（1 张 `RGBA8` -> `BC7` SplatMap），像素端支持 **Height-Based Splatting + 陡坡 Triplanar + 双尺度 Macro Variation** | `Texture2DArray` 同时服务 M1 地表层与 M3 级联阴影（CSM）；4 层兼顾自然表现与像素着色预算；统一格式数组使 M0 扫描 `.ktx2` 与运行时 `TextureGen` 材质无缝混搭 |
| **地形持久化、统一纹理抽象与异步压缩** | **高度图与权重图默认以程序化参数保存于场景 JSON**，同时在纹理对象层建立 **`ITextureSource` + `ManagedTexture` / `ManagedTextureArray` 统一抽象**，使高度图、权重图与 4 层地表纹理均无缝支持**外部纹理文件加载（`.ktx2`/`.png`/`.jpg`/`.tga`/`.r16`）、M0 扫描资产与运行时程序化生成**；**CPU 端解码、生成与块压缩全部置于后台异步 Worker 线程池执行**，主线程仅按帧限额轻量提交 GPU（并保留同步 `WaitReady` 供 Headless / Agent 单帧确定性使用） | 避免巨型二进制位图污染场景文件与触发 Agent `4 MiB` 协议上限；消除渲染器对“外部文件 vs 程序化生成”的耦合分支；后台多线程并行块压缩实现主线程零 CPU 卡顿，并把 SplatMap 与未压缩外部/程序化地表显存压缩 75% |

---

## 2. 代码基线核查发现与反向架构修正

### 2.1 现有源码核查发现

1. **双后端 Vertex Texture Fetch（VTF）与硬件实例化均已就绪**：
   - DX11（[ShaderDX11.cpp](../../source/engine/DX11/ShaderDX11.cpp) `BindShaderTexture`/`SetShaderSampler`）与 Vulkan（[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp) `BindDrawDescriptors`、[VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp)）均已支持在 `ShaderStage::Vertex` 阶段绑定采样纹理与采样器；
   - [ShaderProgram.cpp](../../source/engine/Shader/ShaderProgram.cpp) 已自动将 VS 与 PS 同名纹理/采样器归并为统一 `Material` 参数并在绘制时绑定至对应阶段；
   - `InstanceComponent`（[InstanceComponent.h](../../source/engine/Scene/InstanceComponent.h)）已验证双后端双流硬件实例化（Slot 0 几何 + Slot 1 每实例缓冲），CDLOD 实例化 Patch 可直接复用同一 RHI 路径。
2. **RHI 与 Shader 反射的两项硬缺口与命名约束**：
   - [Texture.h](../../source/engine/Resource/Texture.h) 尚无 `Surface::FMT_R16_UNORM`（16 位线性可双线性滤波高度图格式）与 `Texture::TP_2D_ARRAY`，[Renderer.h](../../source/engine/Render/RHI/Renderer.h) 尚无 `CreateTexture2DArray`；
   - [ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp)、[VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp)、[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)、[ShaderAsset.h](../../source/engine/Shader/ShaderAsset.h) 与 [ShaderValue.h](../../source/engine/Shader/ShaderValue.h) 目前仅识别 `Texture2D` 与 `TextureCube`，需扩展支持 `Texture2DArray`；
   - [ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp) 中 `BufferScope()` 严格限定图形常量缓冲命名必须为 `ViewParams` / `ViewParams_*`（`View` 作用域）、`MaterialParams`（`Material` 作用域）与 `DrawParams`（`Draw` 作用域），且字段仅允许 `float`/`float2`/`float3`/`float4`/`float4x4`（不含 `uint`/`int` 或定长数组）。所有新增地形 Shader 必须严格遵守该反射契约。
3. **与 M0 资产产物的零改造衔接**：
   - [AssetCatalog.h](../../source/engine/Resource/AssetCatalog.h) 已原生支持 `category == "surface_material"`，提供 `albedoTex` / `normalTex` / `ormTex` / `heightTex`（`.ktx2`）及 `physicalTileSizeM`；
   - [GeometryProcessor.cpp](../../source/tools/AssetIngest/GeometryProcessor.cpp) 已为扫描模型落盘标准 `collider.json`（`schema_version: 1`，支持 `convex_hull` 含 `hull_vertices` + `hull_indices`、`capsule` 含 `radius`/`height`/`base` 及 `box` 含 `bounds_min`/`bounds_max`）。
4. **角色、相机与诊断现状**：
   - [CharacterController.cpp](../../source/sample/CharacterSample/CharacterController.cpp) 当前硬编码 `position_.z <= 0.0f` 落地，无碰撞体、无坡度限制、无台阶 Step-up；
   - [SceneComponents.cpp](../../source/engine/Scene/SceneComponents.cpp) 的 `CameraComponent::SyncNodeFromRig()` 仅以静态 `minEyeZ_` 钳制相机 Z 坐标，无防穿地/防穿石约束；
   - [CharacterSample.cpp](../../source/sample/CharacterSample/CharacterSample.cpp) 在 `SceneAgentHooks::onSceneRestored` 中已接通 Checkpoint 恢复回调，可在同一挂载点恢复物理角色状态。

### 2.2 反向同步回整体路线图的调整

以下 M1 详细设计结论同步回写至 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md)：

- **物理引擎选型定案**：采用**裁剪版 `Jolt Physics`**（非纯自研碰撞求解器），通过三层裁剪保持跨平台轻量可控；
- **地形持久化路线升级**：高度图与权重图**默认以声明式程序化参数保存于场景 JSON、运行时确定性生成**，同时通过统一纹理源抽象兼容外部高度图/权重图/贴图文件输入，替代原先预想的专用预烘焙 `.r16` 分块存档格式（为 M5 非破坏性地形修饰栈提前统一同一套算子栈 Schema）；
- **统一纹理对象抽象与后台异步 Worker 压缩**：建立 `ITextureSource` + `ManagedTexture` / `ManagedTextureArray` 抽象层，将文件加载（`.ktx2`/`.png`/`.jpg`/`.tga`/`.r16`）、M0 扫描资产与运行时程序化生成收敛为同一纹理载荷流；将 M0 引入的轻量纯 C++ 编码库 `ga_bc7enc`（`bc7enc.cpp` + `rgbcx.cpp`，使用小查表 `rgbcx_table4_small.h`，Release 增量仅约 `~80~150 KB`）封装为引擎级 **`AsyncBlockCompressor`**，将 CPU 端解码、Mip 生成与硬件块压缩全部下沉至**后台异步 Worker 线程池**执行，主线程仅按帧限额上传至 GPU 纹理与 `Texture2DArray`；
- **高度图分辨率约定**：高度图与 SplatMap 统一采用 **2 的幂分辨率**（`256 | 512 | 1024 | 2048`），同时满足 Jolt `HeightFieldShape` 块加速最优条件、`BC7` 4×4 块对齐与 GPU 纹理全 Mip 链要求。

---

## 3. RHI 双后端扩展：`FMT_R16_UNORM` 与 `Texture2DArray`

涉及文件：[Texture.h](../../source/engine/Resource/Texture.h)、[Texture.cpp](../../source/engine/Resource/Texture.cpp)、[Renderer.h](../../source/engine/Render/RHI/Renderer.h)、[FormatDX11.cpp](../../source/engine/DX11/FormatDX11.cpp)、[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)、[ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp)、[VulkanInternal.h](../../source/engine/vulkan/VulkanInternal.h)、[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)、[VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp)、[VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp)、[ShaderValue.h](../../source/engine/Shader/ShaderValue.h)、[ShaderAsset.h](../../source/engine/Shader/ShaderAsset.h)、[ShaderProgram.cpp](../../source/engine/Shader/ShaderProgram.cpp)。

### 3.1 `Surface::Format` 与 `Texture::Type` 扩展

1. `Surface::Format` 新增 `FMT_R16_UNORM`：
   - `GetStride = 2`、`GetNumElement = 1`、`IsCompressed = false`、`GetBlockExtent = 1`、`GetBlockBytes = 2`；
   - DX11 映射：`DXGI_FORMAT_R16_UNORM`（原生支持硬件双线性过滤 `SampleLevel`）；
   - Vulkan 映射：`VK_FORMAT_R16_UNORM`（在桌面 Vulkan 物理设备上默认支持 `VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT`；若极端驱动不支持则由 `SupportsTextureFormat` 探测并回退至 `FMT_R16F`）；
   - 同步放开 DX11 与 Vulkan `CreateTexture2D` 对 `FMT_R16_UNORM`（及 DX11 对 `FMT_R32F`）的允许列表。
2. `Texture::Type` 新增 `TP_2D_ARRAY`（复用 `Texture::Desc::nDepth` 表示 `arrayLayers`，无需修改 `Desc` 结构体布局）。

### 3.2 `IRenderDevice` 新增接口与双后端实现

在 [Renderer.h](../../source/engine/Render/RHI/Renderer.h) 增加两个向后兼容的虚接口（带默认安全空实现）：

```cpp
// Uploads an immutable 2D texture array.
// subresources layout: layer-major mip order, index = layer * desc.nMipLevels + mip,
// count = desc.nDepth * desc.nMipLevels. Supports both uncompressed and BC/ASTC compressed formats.
virtual std::unique_ptr<Texture> CreateTexture2DArray(
    const Texture::Desc& desc,
    const Texture::InitialData* subresources,
    size_t subresourceCount) { return {}; }

// Updates mip 0 (or specified mipLevel) of a single-layer 2D texture created with bDynamic == 1.
virtual bool UpdateTexture2D(Texture& texture, uint mipLevel, const Texture::InitialData& data) { return false; }
```

- **DX11 后端（[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)）**：
  - `CreateTexture2DArray`：严格校验 `desc.nDepth >= 1 && desc.nDepth <= D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION`、`subresourceCount == size_t(desc.nDepth) * desc.nMipLevels`、压缩块对齐字节与非压缩 `rowPitch`；构建 `D3D11_SUBRESOURCE_DATA[subresourceCount]`（其索引 `layer * mipLevels + mip` 与 `D3D11CalcSubresource(mip, layer, mipLevels)` 严格一致），以 `D3D11_USAGE_IMMUTABLE`、`ArraySize = desc.nDepth` 创建 `ID3D11Texture2D` 与 `D3D11_SRV_DIMENSION_TEXTURE2DARRAY` 视图，封装为 `SampledTextureDx11(desc, Texture::TP_2D_ARRAY, ...)`；
  - `UpdateTexture2D`：支持 `bDynamic == 1` 的默认 `D3D11_USAGE_DEFAULT` 2D 纹理（如实时雕刻时的 `Heightmap`），调用 `ImmediateContext->UpdateSubresource` 原地更新，避免每笔雕刻重建显存对象。
- **Vulkan 后端（[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)）**：
  - `CreateTexture2DArray`：复用 `AllocateImage({desc.nWidth, desc.nHeight}, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, desc.nDepth, 0, VK_IMAGE_VIEW_TYPE_2D_ARRAY)`，单次 Staging 缓冲拷贝全部 `layer × mip` 子资源后执行 `ImageBarrier` 切至 `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`（Stage 覆盖 `VERTEX_SHADER_BIT | FRAGMENT_SHADER_BIT`）；
  - 在 `RenderDeviceVulkan` 启动时新增 `1×1×1` 的 `fallbackTextureArray_`（白色占位），防止未绑定数组槽时触发 Vulkan 校验错误；
  - `UpdateTexture2D`：通过 Staging Buffer 经 `Upload()` 一次性录制 `SHADER_READ_ONLY -> TRANSFER_DST -> Copy -> SHADER_READ_ONLY` Barrier 完成原地更新。

### 3.3 Shader 反射与 `ShaderProgram` 支持 `Texture2DArray`

1. `ShaderValueType`（[ShaderValue.h](../../source/engine/Shader/ShaderValue.h)）新增 `Texture2DArray`；`ShaderResourceKind`（[ShaderAsset.h](../../source/engine/Shader/ShaderAsset.h)）新增 `Texture2DArray`；
2. DX11 反射（[ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp)）：在 `Reflect()` 中增加 `binding.Type == D3D_SIT_TEXTURE && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY` -> `ShaderResourceKindDX11::Texture2DArray`；
3. Vulkan 反射（[VulkanShaderAssets.cpp](../../source/engine/vulkan/VulkanShaderAssets.cpp)）：
   - 将 `VulkanShaderReflection::Binding` 中的 `bool isCube` 升级为 `Texture::Type textureType`（`TP_2D` / `TP_CUBE` / `TP_2D_ARRAY`）；
   - 允许 `resource.image.dim == SpvDim2D && resource.image.arrayed && !resource.image.ms` 映射为 `Texture::TP_2D_ARRAY` 与 `ShaderResourceKind::Texture2DArray`；
   - [VulkanPipelines.cpp](../../source/engine/vulkan/VulkanPipelines.cpp) 的 `BindDrawDescriptors` 按 `resource.textureType` 匹配校验并选择对应的 `fallbackTexture_` / `fallbackCubeTexture_` / `fallbackTextureArray_`；
4. [ShaderProgram.cpp](../../source/engine/Shader/ShaderProgram.cpp)：`FindShaderResource` 与 `Parameters::SetTexture` 增加 `ShaderValueType::Texture2DArray` ↔ `Texture::TP_2D_ARRAY` 校验分支。

---

## 4. 统一纹理抽象层、程序化地形数据模型与异步 Worker 压缩管线

### 4.1 统一纹理对象抽象层（同时支持外部文件加载与运行时生成）

为避免地形（及后续其他子系统）针对“外部贴图文件 / M0 扫描 `.ktx2` / 运行时程序化生成”写死大量分支，在引擎资源与渲染层之间建立一层**来源无关的统一纹理抽象**：

- 新增文件：`source/engine/Resource/TextureSource.h/.cpp`（纯 CPU 描述、载荷与源适配器）、`source/engine/Render/Textures/ManagedTexture.h/.cpp`（GPU 托管对象与异步生命周期）、`source/engine/Render/Textures/AsyncBlockCompressor.h/.cpp`（后台 Worker 线程池与并行块压缩）。

#### 1. 统一内存载荷与多态源接口（`TextureMipPayload` & `ITextureSource`）

```cpp
enum class TextureSourceKind : std::uint8_t
{
    Constant = 0,     // 常量单色/默认法线/默认粗糙度兜底
    File = 1,         // 外部纹理文件（.ktx2 / .png / .jpg / .tga / .r16 / .raw）
    CatalogAsset = 2, // M0 扫描资产库引用（asset://<surface_id>，按通道展开为 .ktx2）
    Procedural = 3,   // 运行时程序化生成（地形高度/权重算子栈，或 TextureGen 配方/图）
};

struct TextureTargetSpec
{
    uint32 width = 1024;
    uint32 height = 1024;
    Surface::Format targetFormat = Surface::FMT_BC7_SRGB; // 目标 GPU 格式（压缩或 R16_UNORM）
    bool generateMips = true;
    bool isNormalMap = false;     // 法线贴图逐级 Mip 重新归一化，支持 DX/GL Y 约定转换
    bool isSplatWeights = false;  // 四通道权重 Mip 盒滤后保持 R+G+B+A == 255
    bool flipNormalY = false;
};

struct TextureMipPayload
{
    uint32 width = 0;
    uint32 height = 0;
    uint32 mipLevels = 0;
    Surface::Format format = Surface::FMT_NULL; // 可为未压缩 RGBA8/R16_UNORM，或已匹配目标的 BC1/BC4/BC5/BC7
    std::vector<std::vector<uint8_t>> mips;     // 紧致存储，跨线程不可变移交
};

class ITextureSource
{
public:
    virtual ~ITextureSource() = default;
    virtual TextureSourceKind Kind() const = 0;
    virtual std::string CacheKey() const = 0;        // 文件路径+mtime 或 规范化参数哈希，用于 LRU 去重
    virtual bool RequiresMainThreadProduce() const { return false; } // 仅 GPU TextureGen 回读为 true
    virtual bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const = 0;
};
```

内置 4 种 `ITextureSource` 实现，对上层完全透明：

| 源实现 | 适用场景 | Worker 线程处理路径 |
| :--- | :--- | :--- |
| **`FileTextureSource`** | 外部 `.ktx2`、`.png`/`.jpg`/`.tga`（含 16-bit PNG）、`.r16`/`.raw` | `.ktx2` 若格式匹配且分辨率 `>= target` 直接零重压切片取对应 Mip；`.png`/`.jpg`/`.tga` 走 `stb_image`（16-bit 高度图走 `stbi_load_16`）在 Worker 解码、重采样、生成高质量 Mip 链后交由异步压缩器压成目标 BC 格式；`.r16` 直读为 `FMT_R16_UNORM` |
| **`CatalogSurfaceSource`** | M0 扫描地表资产 `asset://<surface_id>` | 解析 [AssetCatalog](../../source/engine/Resource/AssetCatalog.h) 对应通道 `.ktx2` 路径，直接复用 `FileTextureSource`（零重复代码） |
| **`ProceduralTextureSource`** | 地形高度图/权重图配方，或 `TextureGen` 程序化材质配方 | 地形高度/权重配方在 Worker 线程纯 CPU 确定性生成全载荷；`TextureGen` 在主线程执行轻量 GPU Compute 生成基图并回读后，立即转交 Worker 线程生成 Mip 与块压缩 |
| **`ConstantTextureSource`** | 缺省兜底（`fallback_albedo` / 平坦法线 / 常量 ORM） | 直接生成恒定值载荷或预编码常量 BC 块，零 I/O 零延迟 |

#### 2. 托管纹理对象（`ManagedTexture` & `ManagedTextureArray`）

渲染器（如 `TerrainRenderer`）仅持有 `ManagedTexture`（Heightmap / SplatMap / MacroMap）与 `ManagedTextureArray`（Albedo / Normal / ORM / Height 4 切片数组），不再关心任意纹理或任意切片究竟是来自外部文件、扫描库还是程序化生成：

- **统一状态机**：`Empty -> PendingWorker -> Compressing -> Ready`（失败进入 `Failed` 并自动安全回退，同时记录错误供 `render material-status` / `terrain.summary` 诊断）；
- **始终可渲染的 `ActiveTexture()`**：在后台 Worker 尚未完成加载或压缩期间，`ActiveTexture()` 自动返回低清快速占位纹理（或上一代已就绪 GPU 纹理），**绝不返回空指针**；后台压缩完成后在主线程单帧原子切换并立即释放临时占位与 CPU 暂存内存；
- **异构切片无缝合入 `ManagedTextureArray`**：`ManagedTextureArray` 管理 `N` 个独立的 `ITextureSource`（例如 Slice 0 为 M0 扫描 `.ktx2` 草地、Slice 1 为外部磁盘 `.png` 泥土、Slice 2 为 `TextureGen` 程序化碎石、Slice 3 为外部 `.ktx2` 岩壁），后台 Worker 并发完成各切片的解码/生成与统一目标格式（如 `BC7_SRGB` / `BC5_UNORM` / `BC4_UNORM`）块压缩后，主线程统一一次性打包上传至 GPU `CreateTexture2DArray`，彻底消除 DX11/Vulkan 纹理数组对同格式同分辨率的约束障碍；
- **对外两套消费接口**：
  - `bool PollUpload(std::size_t maxUploadsPerFrame = 1)`：主线程每帧轻量调用，消费已完成队列并按配额提交 GPU 上传；
  - `bool WaitReady(std::string& error)`：同步阻塞直至后台 Worker 全部完成并在主线程提交 GPU 上传（专供 Headless / 单元测试 / Agent 单帧确定性使用）。

### 4.2 声明式地形数据模型：`TerrainComponent`

新增 `source/engine/Scene/TerrainComponent.h/.cpp`（接入 `TypeBuilder` 反射与 `SceneSerializer`）。场景 JSON 中默认**不存储像素位图**，仅保存轻量确定性参数或外部纹理引用（典型大小 `1~4 KB`），高度图、权重图与 4 层地表材质均走 `TextureSourceSpec` 抽象：

```json
{
  "Terrain": {
    "enabled": true,
    "world_size_xy": [512.0, 512.0],
    "min_height": -20.0,
    "max_height": 120.0,
    "heightmap_resolution": 512,
    "splatmap_resolution": 512,
    "layer_texture_resolution": 1024,
    "patch_grid_size": 16,
    "lod_distance_scale": 2.0,
    "lod_morph_start": 0.65,
    "cast_shadow": true,
    "receive_shadow": true,
    "collision_enabled": true,
    "seed": 4201,
    "preset": "nordic_hills",
    "height_source": { "kind": "procedural" },
    "splat_source": { "kind": "procedural" },
    "height_ops": [
      { "op": "fbm", "frequency": 0.0045, "octaves": 5, "lacunarity": 2.05, "gain": 0.48, "amplitude": 42.0, "offset": 4.0 },
      { "op": "ridged", "frequency": 0.007, "octaves": 4, "amplitude": 26.0, "sharpness": 1.6, "blend": "add" },
      { "op": "domain_warp", "frequency": 0.003, "strength": 18.0, "octaves": 3 },
      { "op": "thermal_erosion", "iterations": 6, "talus_angle_deg": 38.0, "strength": 0.35 },
      { "op": "flatten_disk", "center_xy": [0.0, 0.0], "radius": 8.0, "falloff": 14.0, "target_height": 0.0 }
    ],
    "layers": [
      {
        "name": "meadow_grass",
        "surface_asset": "asset://surface_nordic_grass_01",
        "fallback_albedo": [0.22, 0.31, 0.16],
        "fallback_roughness": 0.85,
        "tile_size_m": 4.0,
        "height_contrast": 0.16,
        "triplanar": false,
        "splat_rule": { "base_weight": 1.0, "height_range": [-20.0, 65.0], "slope_range_deg": [0.0, 32.0], "noise_scale": 0.04, "noise_strength": 0.25 }
      },
      {
        "name": "forest_soil",
        "textures": {
          "albedo": { "kind": "file", "path": "textures/soil_albedo.png" },
          "normal": { "kind": "file", "path": "textures/soil_normal.png", "flip_y": false },
          "orm": { "kind": "file", "path": "textures/soil_orm.png" },
          "height": { "kind": "file", "path": "textures/soil_height.png" }
        },
        "fallback_albedo": [0.19, 0.15, 0.11],
        "fallback_roughness": 0.90,
        "tile_size_m": 3.5,
        "height_contrast": 0.14,
        "triplanar": false,
        "splat_rule": { "base_weight": 0.0, "height_range": [-20.0, 45.0], "slope_range_deg": [5.0, 36.0], "concavity_bias": 0.55, "noise_scale": 0.06, "noise_strength": 0.35 }
      },
      {
        "name": "scree_gravel",
        "procedural_recipe": "gravel",
        "fallback_albedo": [0.34, 0.33, 0.31],
        "fallback_roughness": 0.86,
        "tile_size_m": 3.0,
        "height_contrast": 0.18,
        "triplanar": false,
        "splat_rule": { "base_weight": 0.0, "height_range": [25.0, 120.0], "slope_range_deg": [18.0, 48.0], "noise_scale": 0.08, "noise_strength": 0.30 }
      },
      {
        "name": "cliff_granite",
        "surface_asset": "asset://surface_nordic_cliff_01",
        "fallback_albedo": [0.27, 0.28, 0.30],
        "fallback_roughness": 0.78,
        "tile_size_m": 6.0,
        "height_contrast": 0.20,
        "triplanar": true,
        "splat_rule": { "base_weight": 0.0, "height_range": [-20.0, 120.0], "slope_range_deg": [30.0, 90.0], "slope_falloff_deg": 8.0, "noise_scale": 0.05, "noise_strength": 0.15 }
      }
    ],
    "splat_ops": [],
    "macro_variation": {
      "near_scale_m": 19.0,
      "far_scale_m": 79.0,
      "tint_strength": 0.22,
      "roughness_strength": 0.12
    }
  }
}
```

- **外部纹理与程序化叠加兼容**：
  - `height_source` 默认 `{"kind": "procedural"}`，也可指定 `{"kind": "file", "path": "terrain/ridge_16bit.png"}`（支持 16-bit PNG / `.r16` / 8-bit 灰度图），且允许在外部基座高度图之上继续叠加非破坏性 `height_ops`（例如导入外部地形后再 `flatten_disk` 压平角色出生点）；
  - `splat_source` 默认 `{"kind": "procedural"}`（由 `splat_rule` 自动推导），也可指定外部 `{"kind": "file", "path": "terrain/splat.png"}` 或 `.ktx2` 并叠加 `splat_ops`；
  - 每个地表层支持三种等价声明（解析后统一构建 4 通道 `ITextureSource`）：M0 扫描资产简写 `surface_asset`、`TextureGen` 程序化简写 `procedural_recipe`、或逐通道外部纹理/混合源 `textures.{albedo, normal, orm, height}`。
- **世界坐标原点约定**：`TerrainComponent` 以所属 `SceneNode` 的世界 XY 位置为中心（默认 `(0, 0, 0)`），覆盖范围 `[origin.x - sizeX * 0.5, origin.x + sizeX * 0.5] × [origin.y - sizeY * 0.5, origin.y + sizeY * 0.5]`，高程基准叠加 `origin.z`。
- **内置零配置预设（`preset`）**：当 `height_source == procedural` 且 `height_ops` 为空时自动展开对应确定性算子栈：`flat`、`nordic_hills`、`alpine_ridge`、`canyon`、`custom`。
- **非破坏性雕刻/涂抹算子**（追加至 `height_ops` / `splat_ops`，支持 `scene.undo/redo`）：
  - 高度算子：`fbm`、`ridged`、`voronoi`、`domain_warp`、`terrace`、`thermal_erosion`、`flatten_disk`、`stamp_hill`、`flatten_path`、`clamp_remap`；
  - 权重算子：`paint_disk`、`paint_path`。

### 4.3 确定性高度场与 4 层自动权重生成

新增 `source/engine/Render/Terrain/TerrainGenerator.h/.cpp`（纯 CPU 确定性实现，可直接在后台 Worker 线程并行执行，也可被 `GaUnitTests` 直接单测）：

1. **高度图生成（`N × N`，`N ∈ {256, 512, 1024, 2048}`）**：
   - 若 `height_source` 为外部文件则先加载/重采样基座高度，否则按 `preset` + `seed` 复用 [Heightfield2D.h](../../source/engine/Render/MeshGen/Heightfield2D.h) 与 [DeterministicRandom.h](../../source/engine/Core/DeterministicRandom.h) 确定性求值，再按序施加 `height_ops`；
   - 归一化生成 `uint16_t heightUnorm16[N * N]`：
     $$\text{unorm16} = \text{round}\left(\text{clamp}\left(\frac{z - z_{\min}}{z_{\max} - z_{\min}}, 0, 1\right) \cdot 65535\right)$$
   - CPU 侧保留由 `unorm16` 反算出的精确量化高度 `z_quantized`，确保 **GPU 渲染采样高度与 Jolt `HeightFieldShape` 碰撞高度 0.000 mm 绝对一致**。
2. **4 层自动权重图生成（`S × S`，`S ∈ {256, 512, 1024, 2048}`）**：
   - 若 `splat_source` 为外部 `.ktx2`/`.png` 则先经 `FileTextureSource` 加载基座权重；否则基于量化后高度图通过中央差分计算每像素精确法线、坡度角 $\theta = \arccos(N_z)$ 与 `3×3` 拉普拉斯局部凹凸曲率，按 `layers[0..3].splat_rule` 计算权重；
   - 叠加 `splat_ops` 后做归一化并量化为 `RGBA8`（保证 $r + g + b + a = 255$），并生成权重守恒全 Mip 链，随即交由后台 Worker 线程池压为 `BC7_UNORM`。

### 4.4 后台异步 Worker 线程块压缩与主线程分帧上传（`AsyncBlockCompressor`）

新增 `source/engine/Render/Textures/AsyncBlockCompressor.h/.cpp`，将 M0 已有轻量纯 C++ 编码库 `ga_bc7enc`（[source/ThirdParty/bc7enc_rdo/](../../source/ThirdParty/bc7enc_rdo/) 中的 `bc7enc.cpp` + `rgbcx.cpp`，采用 `rgbcx_table4_small.h` 小查表，Release `/O1 /LTCG` 增量仅 `~80~150 KB`）封装为**后台异步 Worker 线程池服务**：

```mermaid
flowchart LR
    Main1["主线程：提交 TextureSourceSpec\n(立即绑定低清占位或旧版纹理)"] --> Pool["后台 Worker 线程池\n(1~4 独立工作线程)"]
    subgraph Worker ["后台异步 Worker 线程 (主线程 0 ms 阻塞)"]
        direction TB
        W1["1. ITextureSource::ProducePayload\n(文件 I/O 解码 或 程序化高度/权重生成)"]
        W2["2. 尺寸对齐与 Mip 链生成\n(颜色线性滤 / 法线重归一 / 权重守恒)"]
        W3["3. Band 级并行块压缩\n(按 64 行带切分 -> bc7enc / rgbcx 并行编码)"]
        W1 --> W2 --> W3
    end
    Pool --> W1
    W3 --> Q["已完成压缩结果队列\n(不可变 TextureMipPayload)"]
    Q --> Main2["主线程帧循环：PollUpload(maxUploads=1..2)\n分帧提交 GPU 上传并原子替换 ActiveTexture"]
    Main2 --> Ready["Ready (释放临时占位与 CPU 缓冲)"]
```

- **线程职责严格隔离（零数据竞争、零 RHI 跨线程风险）**：
  - **后台 Worker 线程池**：默认线程数 `clamp(hw_concurrency / 2, 1, 4)`（支持 CVar `r.Texture.AsyncWorkerThreads` 配置），承担全部重 CPU 工作——外部文件磁盘读取/解码、程序化高度/权重生成、Mip 链构建以及 **`BC1` / `BC4` / `BC5` / `BC7` 硬件块压缩**；
  - **Band 级多线程并行与比特级确定性**：大尺寸 Mip 按 **64 行带（Band）** 切分为独立子任务派发给多个 Worker 线程并发编码；因每个 4×4 压缩块的计算完全独立、无跨块状态依赖，**多线程后台压缩与单线程同步压缩产出 100% 逐比特一致**；
  - **主线程分帧限额上传**：DX11 `ImmediateContext` 与 Vulkan 命令录制严格限制在主线程执行。主线程每帧仅调用 `PollUpload(maxUploadsPerFrame)`（默认每帧最多提交 `1~2` 个已压缩完成的纹理或 `Texture2DArray` 至 GPU），避免单帧集中上传造成渲染突刺，**主线程 CPU 耗时 `< 0.5 ms`**；
  - **为什么不用纯 GPU Compute 压 BC7？** DX11（非 DX12）`CopySubresourceRegion` 禁止将 Compute 输出 `R32G32B32A32_UINT` 直接拷入 `BC7_UNORM`（非同族 Typeless），仍需回读再上传；而后台 Worker 线程 `bc7enc`（`max_partitions = 16, uber_level = 0`）+ `rgbcx` 兼得更高 4 通道 SplatMap 精度、主线程零阻塞与 DX11/Vulkan 全端比特一致；
- **请求取消、缓存去重与安全退出**：
  - 每个托管纹理维护 `uint64_t generation` 与共享 `std::shared_ptr<std::atomic<bool>> cancelFlag`；连续编辑参数或更换贴图文件时立即取消旧在途任务，Worker 在下一个 64 行 Band 边界立即退出并释放临时缓冲，绝不用过时结果覆盖新请求；
  - 按 `(source->CacheKey(), targetWidth, targetHeight, targetFormat)` 在压缩服务内维护轻量 LRU 内存缓存，避免重复解码或重复压缩同一外部纹理/程序化层；
  - 引擎 `Shutdown()` 时停止入队、广播取消并 `join()` 全部 Worker 线程，杜绝析构悬挂引用；
- **双执行模式保障**：
  - **实时交互模式（默认）**：完全异步后台压缩 + 主线程每帧 `PollUpload()` 渐进替换，过渡期显示快速占位纹理或上一版本纹理；
  - **同步确定模式（`WaitReady()` / `terrain.flush` / Headless / `smoke` / Agent `sync: true`）**：阻塞等待全部在途 Worker 任务完成（主线程可协助消费队列避免空等）并立即完成 GPU 上传与 Jolt `HeightFieldShape` 更新，严格遵守路线图“单帧渲染诊断 100% 确定性”准则。

- **各纹理目标格式与压缩显存收益（以 `1024²` 为例）**：

| 纹理资源 | 目标 GPU 格式 | 支持的来源 | 后台异步处理策略 | `1024²` 含 Mip 显存 |
| :--- | :--- | :--- | :--- | :--- |
| **Terrain Heightmap** | `FMT_R16_UNORM` | 程序化配方 / 外部 16-bit PNG / `.r16` | **不块压缩**（保持 16-bit 线性精度与 Jolt 逐点对齐），Worker 生成/读取后上传 | `2.0 MB`（`512²` 为 `0.5 MB`） |
| **Terrain SplatMap** | `FMT_BC7_UNORM` | 程序化 `splat_rule` / 外部 `.png` / `.ktx2` | 外部 `.ktx2` 直用；程序化或 `.png` 由 Worker 生成 Mip 并并行压为 `BC7_UNORM` | `1.33 MB`（省 75%） |
| **Layer Albedo Array `[4]`** | `FMT_BC7_SRGB` | M0 扫描 `.ktx2` / 外部 `.png`/`.jpg` / `TextureGen` / 常量 | 扫描/外部 `.ktx2` 同格式零重压直拷块；其余来源由 Worker 并行压为 `BC7_SRGB` 统一装入 Array | `5.33 MB`（4 层合计） |
| **Layer Normal Array `[4]`** | `FMT_BC5_UNORM` | M0 扫描 `.ktx2` / 外部 `.png` / `TextureGen` / 常量 | 扫描/外部 `.ktx2` 零重压直拷块；其余来源由 Worker 重归一 Mip 并经 `rgbcx::encode_bc5` 并行压 | `5.33 MB`（4 层合计） |
| **Layer ORM Array `[4]`** | `FMT_BC7_UNORM` | M0 扫描 `.ktx2` / 外部 `.png` / `TextureGen` / 常量 | 扫描/外部 `.ktx2` 零重压直拷块；其余来源由 Worker 打包 ORM 并并行压为 `BC7_UNORM` | `5.33 MB`（4 层合计） |
| **Layer Height Array `[4]`** | `FMT_BC4_UNORM` | M0 扫描 `.ktx2` / 外部 `.png` / `TextureGen` / 常量 | 扫描/外部 `.ktx2` 零重压直拷块；其余来源由 Worker 经 `rgbcx::encode_bc4` 并行压 | `2.67 MB`（4 层合计） |
| **Macro Variation Map** | `FMT_BC4_UNORM` | 程序化噪声 / 外部灰度图 | Worker 生成或加载 `256²` 可平铺多频噪声并压为 `BC4_UNORM` | `0.04 MB` |

---

## 5. 四叉树 CDLOD 地形渲染管线

新增 `source/engine/Render/Terrain/TerrainRenderer.h/.cpp` 及对应 Shader 资产（放入 `dev/data/shader/dx11/`，自动被 DX11 `ShaderPackDX11` 与 Vulkan `FbxViewerVulkanShaders.cmake` 双端打包）。

### 5.1 共享 Patch 几何、实例化缓冲与连续顶点 Morph

- **共享单位网格 Patch**（全地形共用一份静态 VB + IB，仅上传一次）：
  - 默认 `G = patchGridSize = 16`（可选 `16 | 32`），共 `(G + 1)^2 = 289` 顶点、`G × G × 2 = 512` 三角形；
  - 顶点格式（`8 B`）：`float2 gridUv : TEXCOORD0`（范围 `[0, 1]`，严格对应整数格点 `0..G`）；总 VB `2.3 KB`、IB `3.1 KB`。
- **每 Patch 实例数据**（Vertex Slot 1，`32 B`，复用已有双流实例化 `CVertexFactory`）：
  ```cpp
  struct alignas(16) GpuTerrainPatchInstance
  {
      float originAndSize[4]; // xy = patch左下角世界XY(m), z = patch边长(m), w = lodLevel
      float morphParams[4];   // x = morphStart(m), y = morphEnd(m), z = invTerrainSizeX, w = invTerrainSizeY
  };
  static_assert(sizeof(GpuTerrainPatchInstance) == 32);
  ```
- **连续顶点 Morph（Vertex Shader 核心，零 T-Junction 裂缝）**：
  ```hlsl
  float2 gridCoord = input.gridUv * TerrainPatchGridSize;       // 0..G
  float2 baseWorldXY = instOriginSize.xy + input.gridUv * instOriginSize.z;
  // 先在未 morph 位置粗采样高度估算精确 3D 距离，再计算 morphFactor
  float baseH = SampleTerrainHeight(baseWorldXY);
  float distToCam = length(CameraPosition - float3(baseWorldXY, baseH));
  float morphFactor = saturate((distToCam - instMorph.x) / max(instMorph.y - instMorph.x, 1e-4));

  // 偶数格点 fracPart == 0 不动，奇数格点向偶数父级格点平滑收敛
  float2 fracPart = frac(gridCoord * 0.5) * 2.0;
  float2 morphedGrid = gridCoord - fracPart * morphFactor;
  float2 finalWorldXY = instOriginSize.xy + (morphedGrid / TerrainPatchGridSize) * instOriginSize.z;
  float finalZ = SampleTerrainHeight(finalWorldXY);
  ```
  - **严格零裂缝保证**：当子 Patch 边界到达 `morphEnd` 距离时，边界所有奇数顶点已精确重合至相邻粗级 Patch 的偶数顶点坐标，并在完全相同的 `finalWorldXY` 处采样 `TerrainHeightmap`（`uv = (normXY * (N - 1) + 0.5) / N`），得到完全相同的世界坐标 `(x, y, z)`，无需任何 Skirt 边裙几何。

### 5.2 四叉树剔除、LOD 选择与阴影通道复用

- **静态完整四叉树**：
  - 叶节点数 $(N / G) \times (N / G)$（例如 `N = 1024, G = 16` -> `64×64 = 4096` 叶节点，总节点 `5461` 个，内存 `< 180 KB`）；
  - 每个节点存储精确 `[minZ, maxZ]`，由高度图自底向上规约计算；局部雕刻仅更新受影响叶节点至根路径；
- **主相机每帧选择（典型耗时 `< 0.1 ms`）**：
  1. 从 `extracted.camera.viewProj` 提取 6 个世界空间视锥平面（Gribb-Hartmann）；
  2. 自顶向下遍历四叉树：节点 3D AABB `[minX..maxX, minY..maxY, minZ..maxZ]` 在视锥外则整子树剪枝；
  3. 对当前节点按 `lodRange[level]` 执行球-AABB 距离判定：若不需要更细分支则发射本节点实例；若需细分则递归 4 子节点，若某子节点完全落出视锥则跳过，若部分子节点距离超出当前级范围则发射单子块实例，保证相邻叶节点 LOD 级差 `<= 1`；
  4. 将全部可见 `GpuTerrainPatchInstance`（通常 `60 ~ 240` 个，`2 ~ 8 KB`）一次性更新至动态 `GPUBuffer`，**单次 `DrawIndexedInstanced`** 提交整片地形！
- **定向阴影通道复用（`terrain-shadow-caster.shader`）**：
  - 使用定向光正交阴影包围盒裁剪同一棵四叉树，设定最小 `minShadowLod = 1`（降低阴影顶点数且无明显锯齿），单次 `DrawIndexedInstanced` 写入 `DirectionalShadowPass` 深度图，使山脊能够在山谷与角色身上正确投射地形自阴影。

### 5.3 着色器寄存器与命名契约（严格零冲突）

严格遵循 [ShaderAssetsDX11.cpp](../../source/engine/DX11/ShaderAssetsDX11.cpp) `BufferScope()` 命名规则与引擎已有 7 个 `.hlsli` 的寄存器占用：

| 类型 | 槽位 | 命名 / 来源 | 用途 |
| :--- | :--- | :--- | :--- |
| **CBV** | `b0` | `ViewParams`（[view.hlsli](../../dev/data/shader/dx11/view.hlsli)） | `ViewProjection`、主光方向/强度/颜色、`CameraPosition` |
| **CBV** | `b1` | `DrawParams`（Terrain 专属） | `TerrainOriginSize`、`TerrainHeightMinMax`、`TerrainTexelInfo`、`TerrainPatchGridSize` |
| **CBV** | `b2` | `MaterialParams`（Terrain 专属） | 4 层 `TileScale`、`HeightContrast`、`TriplanarParams`、`MacroParams`、`DisableShadowReceive` |
| **CBV** | `b3..b9` | 公共 `.hlsli` | `b3` 阴影、`b4` IBL SH、`b5` 雾、`b6` RTAO、`b7` 可视化、`b8` RTShadow、`b9` 多光源 |
| **SRV** | `t0` | `TerrainHeightmap`（VS & PS 共用） | `Texture2D<float>`（`R16_UNORM`） |
| **SRV** | `t1` | `TerrainSplatMap`（PS） | `Texture2D`（`BC7_UNORM`，RGBA 4 层权重） |
| **SRV** | `t2` | `LayerAlbedoArray`（PS） | `Texture2DArray`（`BC7_SRGB`，4 切片） |
| **SRV** | `t3` | `LayerNormalArray`（PS） | `Texture2DArray`（`BC5_UNORM`，4 切片） |
| **SRV** | `t5` | `LayerOrmArray`（PS） | `Texture2DArray`（`BC7_UNORM`，4 切片） |
| **SRV** | `t7` | `LayerHeightArray`（PS） | `Texture2DArray`（`BC4_UNORM`，4 切片） |
| **SRV** | `t8` | `MacroVariationMap`（PS） | `Texture2D`（`BC4_UNORM`，低频噪声） |
| **SRV** | `t4,t6,t9,t10` | 公共 `.hlsli` 占用 | `t4` 阴影图、`t6` IBL Cube、`t9` ScreenAo、`t10` ScreenShadow |
| **Sampler** | `s0` | `TerrainClampSampler`（VS & PS） | Linear + Clamp（采样 Heightmap / SplatMap，杜绝边缘回绕） |
| **Sampler** | `s1` | `EnvironmentSampler`（[environment.hlsli](../../dev/data/shader/dx11/environment.hlsli)） | IBL 采样器 |
| **Sampler** | `s2` | `TerrainWrapSampler`（PS） | Anisotropic / Trilinear + Wrap（采样 4 层平铺地表数组与 Macro 噪声） |

新增 Shader 清单（`dev/data/shader/dx11/`）：
- `terrain-cdlod.shader`（`terrain-cdlod.vs.hlsl` + `terrain-cdlod.ps.hlsl`，`ForwardHDR`）
- `terrain-shadow-caster.shader`（`terrain-shadow-caster.vs.hlsl`，`ShadowCaster`）
- `rtao-gbuffer-terrain.shader`（放于 `dev/data/shader/vulkan_rt/`，供 Vulkan RTAO / RTShadow G-Buffer 通道写入地形深度与法线）

### 5.4 多层 PBR 像素着色细节

1. **像素级宏法线重建**：在 PS 中对 `TerrainHeightmap` 做 4-tap 中央差分（步长 1 纹素）重建平滑世界法线 $N_{\text{macro}}$ 与切线帧 $(T, B, N_{\text{macro}})$，避免顶点法线在 CDLOD Morph 时产生高光呼吸与闪烁；
2. **Height-Based Splat Blending**：
   - 先采样 `float4 rawW = TerrainSplatMap.Sample(TerrainClampSampler, terrainUv)`；
   - 仅对 `rawW[i] > 0.005` 的激活层采样 `LayerHeightArray`（典型每像素仅 1~2 层激活，节省大量纹理带宽）；
   - 按高度调制得分 `score[i] = rawW[i] + height[i] * heightWeight` 相对 `maxScore - contrast` 截断并重新归一，呈现草地、泥土、碎石与基岩的自然凹凸穿插边界；
3. **陡坡 Triplanar 三平面投影**：
   - 计算坡度混合因子 `triFactor = smoothstep(cos(triMinDeg), cos(triMaxDeg), N_macro.z)` 的补数；
   - 对开启 `triplanar` 的层（如悬崖基岩层）按世界坐标 `XY / XZ / YZ` 三平面采样（权重 `pow(abs(N_macro), 4.0)` 归一化）并执行 Whiteout 世界空间法线混合，消除陡崖 UV 拉伸；
4. **双尺度 Macro Variation**：
   - 在 `worldXY / macroNearScale` 与 `worldXY / macroFarScale` 两个互质世界尺度采样 `MacroVariationMap`，轻微调制综合 Albedo 明度与 Roughness，百米远景彻底消除平铺纹理网格重复感；
5. **全量管线接入**：完整调用 `EvaluatePbrDirect` / `SampleDiffuseEnvironment` / `SampleSpecularEnvironment` / `DirectionalShadowVisibility` / `SampleScreenAo` / `SampleScreenShadow` / `ApplyAtmosphereFog` / `SelectVisualizationColor`。

### 5.5 与 `InfiniteGround`、Vulkan 光追及诊断系统的协同

- **与 `InfiniteGround` 互斥策略**：当场景存在启用中的 `TerrainComponent` 时，`CharacterSample` 渲染主循环自动跳过 `InfiniteGroundPass`（除非显式强制），避免 `z = 0` 无限平面与山谷负海拔地形穿插；
- **Vulkan RTAO / RTShadow 兼容**：
  - `TerrainRenderer` 提供 `DrawGBuffer(...)` 写入 `rtaoPass_` 深度/法线目标，确保地形正确接收屏幕空间 RTAO 与 RT 阴影；
  - 可选为地形生成一份低精静态代理网格（如 `128×128` 顶点，`32K` 三角形）上传为 `RayTracingBLAS` 替换 `groundBlas_` 挂入 `sceneTlas_`，使角色与地形在 Vulkan 光追模式下互投精确 RT 阴影与环境遮蔽（无光追或非 Vulkan 路径零额外开销）；
- **诊断统计回接（[SceneDiagnostics.h](../../source/engine/Render/Diagnostics/SceneDiagnostics.h)）**：
  - `render stats` 新增地形指标：`terrain_visible_patches`、`terrain_triangles`、`terrain_vram_bytes`、`terrain_uncompressed_equivalent_bytes`、`terrain_build_state`、`terrain_build_progress`；
  - [RenderVisualization.h](../../source/engine/Render/Diagnostics/RenderVisualization.h) 扩展两个室外专用诊断模式：`WalkableSlope`（绿色 `<= maxSlope`、黄色临界过渡、红色不可通行陡坡）与 `TerrainLod`（按 CDLOD 级别着色，直观核查四叉树细分与剔除效果）。

---

## 6. 物理碰撞底座：裁剪版 Jolt Physics 集成

### 6.1 三层裁剪方案（严控 Windows / Android / HarmonyOS 三端体积）

新增第三方源码目录 `source/ThirdParty/Jolt/`（固定选用经过验证的 Jolt Physics v5.x 稳定发布版）与独立 CMake 配置 `source/cmake/JoltPhysics.cmake`（供 Windows [CMakeLists.txt](../../source/CMakeLists.txt)、Android 与 HarmonyOS 共享）：

1. **第一层：全局编译宏裁剪（作为 `ga_jolt` 的 `PUBLIC` 宏确保 ABI 100% 一致）**：
   - **关闭**：`JPH_OBJECT_STREAM`（不定义，整块去除 `ObjectStream/` RTTI 流式序列化元数据）、`JPH_DEBUG_RENDERER`（不定义，调试线框走引擎现有 `GizmoDraw`）、`JPH_PROFILE_ENABLED`、`JPH_EXTERNAL_PROFILE`、`JPH_DOUBLE_PRECISION`；
   - **开启**：`JPH_OBJECT_LAYER_BITS=16`、Release 关闭 `JPH_ENABLE_ASSERTS`（仅 Debug 启用）、关闭 C++ RTTI/异常依赖（遵循 Jolt 默认无异常风格）。
2. **第二层：CMake 源码目录白名单 + 最小类型注册 `RegisterAuroraPhysicsTypes()`**：
   - `source/cmake/JoltPhysics.cmake` **仅编译必需目录，物理剔除未使用子系统**：
     - **显式剔除**：`ObjectStream/`、`Physics/Vehicle/`、`Physics/SoftBody/`、`Physics/Ragdoll/`、`Skeleton/`、`Renderer/`，以及暂不使用的复杂机械约束（`GearConstraint`、`PulleyConstraint`、`RackAndPinionConstraint`、`PathConstraint`、`SixDOFConstraint`、`SwingTwistConstraint`、`SliderConstraint`、`ConeConstraint`、`HingeConstraint`、`DistanceConstraint`、`FixedConstraint`、`PointConstraint`）；
     - **核心保留**：`Core/`、`Geometry/`、`Math/`、`Physics/Body/`、`Physics/Collision/`（BroadPhase + NarrowPhase + 核心形状：`Box`、`Sphere`、`Capsule`、`ConvexHull`、`HeightField`、`Mesh`、`StaticCompound`、`Scaled`、`RotatedTranslated`、`Empty`）、`Physics/Character/`（`CharacterBase` + `CharacterVirtual`）、`Physics/Constraints/ContactConstraintManager.cpp`、`Physics/IslandBuilder.cpp`、`Physics/LargeIslandSplitter.cpp`、`Physics/PhysicsSystem.cpp`、`Physics/PhysicsUpdateContext.cpp`；
   - **关键防拉入措施**：在 `source/engine/Physics/JoltTypeRegistry.cpp` 中编写精简初始化函数 `RegisterAuroraPhysicsTypes()`，**不调用** Jolt 全量 `JPH::RegisterTypes()`（官方全量函数会硬引用 `Vehicle`/`SoftBody`/`Ragdoll` 导致链接器无法剥离），仅执行：
     - `JPH::RegisterDefaultAllocator()` + `JPH::Factory::sInstance = new JPH::Factory()`；
     - `JPH::CollisionDispatch::sInit()`；
     - 仅注册启用的 10 类基础/复合/高度场形状（`ShapeFunctions::sRegister()` 对应各形状 `sRegister()`）；
     - `JPH::PhysicsMaterial::sDefault = new JPH::PhysicsMaterial()`。
3. **第三层：链接期死代码消除**：
   - Windows Release 沿用现有 `/O1 /GL /LTCG` 并对 `ga_jolt` 补充 `/Gy`（函数级链接），链接目标启用 `/OPT:REF /OPT:ICF`；
   - Android / HarmonyOS 对 `ga_jolt` 启用 `-ffunction-sections -fdata-sections` 与 `-Wl,--gc-sections`。
   - **体积目标**：裁剪后 `ga_jolt` 对最终 Release 可执行文件的体积增量控制在 **`<= 1.2 MB`**（显著低于完整 Jolt 静态库）。

### 6.2 严格右手系坐标系映射（Aurora `Z-up` ↔ Jolt `Y-up`）

Jolt Physics 的 `HeightFieldShape`、`CapsuleShape` 与 `CharacterVirtual` 均以**右手系 `Y-up`** 为原生约定；AuroraEngine 采用**右手系 `Z-up`**。为避免给每个高度场和树干胶囊体套装饰 `RotatedTranslatedShape` 带来的额外开销，在 `source/engine/Physics/PhysicsTypes.h` 边界执行零分支、正交等距、严格保右手系（$\det = +1$）的绕 X 轴旋转变换 $R_x(-90^\circ)$：

- **位置 / 方向 / 法线映射**：
  $$\text{ToJolt}(x, y, z) = (x,\ z,\ -y), \qquad \text{FromJolt}(j_x, j_y, j_z) = (j_x,\ -j_z,\ j_y)$$
  验证：$\text{ToJolt}(\hat{e}_x) \times \text{ToJolt}(\hat{e}_y) = (1,0,0) \times (0,0,-1) = (0,1,0) = \text{ToJolt}(\hat{e}_z)$，**三角形绕序与法线朝向 100% 保持不变**。
- **旋转四元数映射**：
  令常量四元数 $q_M = \text{RotX}(-\frac{\pi}{2}) = (-\frac{\sqrt{2}}{2}, 0, 0, \frac{\sqrt{2}}{2})$，则：
  $$q_J = q_M \cdot q_A \cdot q_M^{-1}, \qquad q_A = q_M^{-1} \cdot q_J \cdot q_M$$
- **非均匀缩放映射**：
  节点局部缩放 $(s_x, s_y, s_z)$ 对应 Jolt 局部轴缩放 $(s_x, s_z, s_y)$（应用在已做 `ToJolt` 转换的局部凸包/盒体上）。
- **`HeightFieldShape` 逐采样点精确对齐**：
  - Aurora 地形采样点 $(i_x, i_y) \in [0, N-1]^2$ 对应世界坐标：
    $$x = x_{\min} + i_x \cdot \Delta x, \quad y = y_{\min} + i_y \cdot \Delta y, \quad z = h[i_y \cdot N + i_x]$$
  - 填入 Jolt `HeightFieldShapeSettings` 时：
    - `mSampleCount = N`（2 的幂），`mBlockSize = 2`（小地形）或 `4`（`>= 1024`），`mBitsPerSample = 8`（Jolt v5.3.0 合法上限，相对局部 `mBlockSize` 块极差量化，平地误差 `< 1 mm`、陡坡误差 `< 3 mm`）；
    - `mOffset = Vec3(x_min, 0.0f, -y_max)`，`mScale = Vec3(dx, 1.0f, dy)`；
    - 样本按 Z 倒序写入：`joltSamples[i_z * N + i_x] = h[(N - 1 - i_z) * N + i_x]`；
    - 校验：`j_z = -y_max + i_z * dy = -(y_min + (N - 1 - i_z) * dy) = -y`，与 `ToJolt(x, y, z)` 精确零误差重合！

### 6.3 `PhysicsWorld`、`ColliderComponent` 与场景增量同步

新增引擎级物理模块 `source/engine/Physics/`（纳入 `GA_CORE_COMMON_SOURCES`）：

- **碰撞层划分（`ObjectLayer` / `BroadPhaseLayer`）**：
  - `Layer::Terrain (0)`：地形静态高度场（BroadPhase `NonMoving`）；
  - `Layer::StaticProp (1)`：静态扫描岩石、建筑、树干与静态实例（BroadPhase `NonMoving`）；
  - `Layer::Character (2)`：角色胶囊体（BroadPhase `Moving`，与 `Terrain | StaticProp` 碰撞）；
  - `Layer::CameraQuery (3)`：相机防穿模探测（仅查询，与 `Terrain | StaticProp` 命中）。
- **新增 `ColliderComponent`（`source/engine/Scene/ColliderComponent.h/.cpp`）**：
  - 反射字段：`enabled`（默认 `true`）、`mode`（`Auto | None | Box | Capsule | ConvexHull | Mesh`）、`includeInstances`（默认 `true`）、`layer`（`StaticProp`）、`boxHalfExtents` / `capsuleRadius` / `capsuleHeight`（手动模式覆盖）；
  - **自动碰撞体解析策略（`Auto` 或未挂载时的扫描资产默认规则）**：
    1. `ModelSource::CatalogAsset`：自动读取 M0 资产目录下的 **`collider.json`**（`convex_hull` -> Jolt `ConvexHullShape`、`capsule` -> Jolt `CapsuleShape`、`box` -> Jolt `BoxShape`），按 `asset_id` 缓存共享 `JPH::ShapeRefC`；当 `scaleClass == "micro_scatter"`（小碎石/落叶/草丛）时默认不生成物理体，避免干扰行走；
    2. `ModelSource::Primitive`：`Box` / `Sphere` / `Cylinder` / `Plane` 自动映射为对应原生解析 Shape；
    3. `ModelSource::Procedural` / `GltfStatic`：显式挂 `ColliderComponent` 时支持 `ConvexHull` / `Box` / `Mesh`（`MeshShape` 用于复杂静态结构）。
- **`InstanceComponent` 高效同步**：
  - 对启用碰撞的实例化节点（如散布的 32~1000 块扫描巨石或树干），将多实例按空间块聚合为 `JPH::StaticCompoundShape`（支持单次变换 + 非均匀 `ScaledShape` 复用共享资产 `ShapeRefC`），或通过 `AddBodiesPrepare` / `AddBodiesFinalize` 批量入库并调用 `OptimizeBroadPhase()`，确保千级静态碰撞体同步 `< 2 ms` 且 BroadPhase 查询在微秒级。
- **确定性线程模式**：
  - 默认使用受控工作线程数（`1~4` 线程）的 `JPH::JobSystemThreadPool`；
  - 在单元测试、Headless 与需要严格步进复现的场景支持 `PhysicsWorldConfig::deterministicSingleThread = true`（`JobSystemSingleThreaded`），保证零调度抖动。

### 6.4 升级 `CharacterController` 与 Checkpoint 确定性恢复

新增 `source/engine/Physics/CharacterPhysics.h/.cpp` 并升级 [CharacterController.h](../../source/sample/CharacterSample/CharacterController.h) / [.cpp](../../source/sample/CharacterSample/CharacterController.cpp)：

- **核心驱动：Jolt `CharacterVirtual`**
  - 配置参数暴露至 `CharacterControllerComponent` 反射字段：
    - `capsule_radius`（默认 `0.32 m`）、`capsule_height`（默认 `1.75 m`）；
    - `max_slope_deg`（默认 `45.0°`，超过该角度判定为陡坡并触发重力滑落）；
    - `max_step_height`（默认 `0.40 m`，允许自动跨越小石阶/树根/地形小坎）；
    - `stick_to_floor_step_down`（默认 `0.50 m`，快速下坡时紧贴坡面不浮空弹跳）。
  - 每固定步（`FixedDt = 1/60 s`）运动学更新流程：
    1. 保持既有平滑加速/减速、Coyote Time、Jump Buffer、Sprint 与朝向转向逻辑；
    2. 若处于 `OnSteepGround`（当前支撑面坡度 `> max_slope_deg`）：抑制向坡上的水平推进分量，并叠加沿坡面切向的重力滑落加速度（`sliding_ = true`）；
    3. 调用 `CharacterVirtual::ExtendedUpdate(dt, gravity, updateSettings, broadPhaseFilter, objectLayerFilter, bodyFilter, shapeFilter, tempAllocator)` 一次性执行 **Sweep 移动 + Collide-and-Slide 绕障 + WalkStairs 自动上台阶 + StickToFloor 贴地**；
    4. 同步回写 `position_`、`velocity_`、`grounded_`、`groundNormal_`、`slopeAngleDeg_`、`sliding_` 及 `justLanded_`（兼容已有 `CharacterLocomotion` 状态机与全部 `smoke` 断言；当场景无 `TerrainComponent` 且 `infiniteGroundEnabled_ == true` 时，物理世界自动放置一个 `z = 0` 静态地平面，保证原有平地回归 100% 兼容！）。
- **Checkpoint 100% 确定性存档与恢复**：
  - `CharacterControllerState` 新增序列化字段：`groundNormal`、`slopeAngleDeg`、`sliding`；
  - 在 `CharacterSample` 的 `onSceneRestored` 钩子中：
    1. 先执行 `physicsWorld_.SyncFromScene(scene_)`（确保地形与静态碰撞体先恢复至 Checkpoint 对应状态）；
    2. 调用 `characterPhysics_.RestoreState(pos, vel)` 同步重置 `CharacterVirtual::SetPosition`、`SetLinearVelocity` 并执行一次 `UpdateGroundVelocity()` 刷新支撑状态；
    3. 实测验收口径：同一初始状态在山坡与巨石间跑 120 步 -> 恢复 Checkpoint 再跑同样输入 120 步，位置偏差 `< 1e-4 m`。

### 6.5 相机 SpringArm 防穿地 / 防穿墙约束

在 `source/engine/Physics/CameraCollision.h/.cpp` 实现相机防穿模求解器，并接入 [SceneComponents.h](../../source/engine/Scene/SceneComponents.h) `CameraComponent` 与 [CharacterSample.cpp](../../source/sample/CharacterSample/CharacterSample.cpp)：

- `CameraComponent` 新增反射配置字段：
  - `collisionEnabled_`（默认 `true`，仅在 `Follow` / `Orbit` 模式下生效）；
  - `collisionProbeRadius_`（默认 `0.22 m`）；
  - `collisionMinDistance_`（默认 `0.65 m`）；
  - `collisionRecoverRate_`（默认 `10.0` / s）；
  - `terrainClearance_`（默认 `0.25 m`，相机眼位距地形表面最低净空）；
  - 只读状态：`resolvedOrbitDistance_`（供 `inspect` 与 Agent 核查当前是否触发了防穿模拉近）。
- **每帧求解算法**：
  1. 以 `orbitTarget_`（角色锚点）为起点、`desiredEye` 为终点，调用 `PhysicsWorld::SweepSphere(origin, desiredEye, probeRadius, Terrain | StaticProp)`；
  2. 若命中障碍物（地形山坡或扫描巨石），计算安全距离 $d_{\text{safe}} = \max(d_{\text{min}}, d_{\text{hit}} \cdot \text{len} - 0.05)$；
  3. **快缩慢放（防抖动穿模）**：当 $d_{\text{safe}} < d_{\text{current}}$ 时**立即拉近**（保证零穿模帧）；当遮挡解除 $d_{\text{safe}} > d_{\text{current}}$ 时按 `1 - exp(-collisionRecoverRate_ * dt)` 平滑拉回至 `orbitDistance_`；
  4. 最终对算出的 `eye` 再执行一次地形高度净空保护：`eye.z = max(eye.z, terrainZ(eye.x, eye.y) + terrainClearance_)`。

---

## 7. 面向 AI Agent 的 `terrain.*` 与 `physics.*` 控制平面协议

在 [SceneAgentBridge.cpp](../../source/engine/Scene/Agent/SceneAgentBridge.cpp) 新增 `RegisterTerrainAndPhysicsCommands(AgentServer&)`，严格遵守 `ReadOnly` / `Dev` 权限隔离、上下文摘要分页与 `--expected-revision` 乐观并发保护。

### 7.1 新增 Agent 命令清单

| 命令 | 权限 | 主要参数 | 返回要点（默认 `detail="summary"`） |
| :--- | :--- | :--- | :--- |
| `terrain.summary` | `ReadOnly` | 可选 `node` | 所有地形节点摘要：世界尺寸、分辨率、高度范围、`preset`、高度/权重/4 层纹理来源类型（`file`/`catalog`/`procedural`/`constant`）、异步构建状态与进度、显存占用（含未压缩等效对比） |
| `terrain.sample` | `ReadOnly` | `points: [[x,y], ...]`（单次上限 4096）、可选 `node` | 批量返回每个点的世界高度 `z`、单位法线 `normal`、坡度角 `slope_deg`、4 层混合权重 `splat_weights` 与主导层索引 `dominant_layer` |
| `terrain.set_recipe` | `Dev` | `node`、`preset` / `seed` / `world_size_xy` / `height_source` / `splat_source` / `height_ops` / `layers` / `splat_ops`、`sync`（默认 `true`）、`expected_revision` | 原子更新程序化参数或外部纹理源绑定并压入 Undo 栈；同步或后台 Worker 异步触发重建，返回新 `revision`、实际高程 `[min_z, max_z]` 与生成/压缩耗时 |
| `terrain.sculpt` | `Dev` | `node`、`op`（`flatten_disk`/`stamp_hill`/`flatten_path`/`paint_disk`/`paint_path`）、算子参数、`sync`（默认 `true`）、`expected_revision` | 向非破坏性程序化算子栈追加一条雕刻/涂抹算子（可 `scene.undo` 撤销），触发地形与 Jolt 高度场同步刷新 |
| `terrain.flush` | `Dev` | 可选 `node` | 阻塞等待后台 Worker 线程在途加载/生成/压缩任务全部完成并提交主线程 GPU 上传，返回最终 `build_state: "ready"` 与显存统计 |
| `physics.status` | `ReadOnly` | 无 | Jolt 物理世界摘要：静态刚体数、地形碰撞体就绪态与采样分辨率、扫描资产共享形状数、实例化碰撞体数、角色状态（`grounded`/`slope_deg`/`sliding`）与同步耗时 |
| `physics.raycast` | `ReadOnly` | `origin`、`direction`、`max_distance`、`layers`（默认 `["terrain","static"]`）、或批量 `rays[]`（上限 1024） | 返回 `hit`、`point`、`normal`、`distance`、`node_id`、`node_path`、`layer`、`slope_deg` |
| `physics.sweep` | `ReadOnly` | `shape`（`sphere`/`capsule`/`box`）、尺寸、`from`、`to`、`layers` | 形状扫掠测试（检查道路宽度、坡度、相机防穿模视线），返回 `hit`、`fraction`、`point`、`normal`、`node_id` |
| `physics.drop_to_ground` | `ReadOnly`（`apply: true` 时需 `Dev`） | `node`（或 `points[]` + `footprint_radius_m`）、`sink_m`（默认读取资产 `recommended_sink_m` 中值）、`align_to_normal`、`max_slope_deg`、`apply`、`expected_revision` | 对底面中心及周边多点执行向下射线贴地计算，返回推荐的世界 `position`、`rotation` 与最小支撑坡度；`apply: true` 时直接写回节点并入 Undo 栈 |

### 7.2 Python CLI / SDK 扩展范例

同步扩展 [aurora_client.py](../../tools/agent/aurora_client.py)、[aurora_cli.py](../../tools/agent/aurora_cli.py) 与 [scene_templates.py](../../tools/agent/scene_templates.py)：

```powershell
# 查看地形与物理世界状态
python .\tools\agent\aurora_cli.py terrain summary --session outdoor
python .\tools\agent\aurora_cli.py physics status --session outdoor

# 以纯程序化参数生成北欧丘陵并压平角色出生平地
python .\tools\agent\aurora_cli.py terrain set-recipe --session outdoor --node /Terrain --file .\tools\agent\examples\nordic_terrain.json --sync
python .\tools\agent\aurora_cli.py terrain sculpt --session outdoor --node /Terrain --op flatten_disk --center 0,0 --radius 8 --falloff 12 --target-height 0 --sync

# 批量采样地形高度与坡度，或执行射线/扫掠/贴地落位
python .\tools\agent\aurora_cli.py terrain sample --session outdoor --points "0,0;15,20;-30,45"
python .\tools\agent\aurora_cli.py physics raycast --session outdoor --origin 0,0,100 --dir 0,0,-1 --max-dist 200
python .\tools\agent\aurora_cli.py physics drop-to-ground --session outdoor --node /Boulder01 --align-normal --apply
```

---

## 8. 子阶段拆解（M1.1 ~ M1.6）与分层验收标准

| 子阶段 | 核心工程内容 | 验收标准（分层验证） |
| :--- | :--- | :--- |
| **M1.1** | RHI 补齐 `Surface::FMT_R16_UNORM`、`Texture::TP_2D_ARRAY`、`CreateTexture2DArray`、`UpdateTexture2D`；扩展 DX11 / Vulkan Shader 反射与 `ShaderProgram` 支持 `Texture2DArray`；实现统一纹理抽象层（`TextureSourceSpec`、`ITextureSource` 4 种源、`ManagedTexture`、`ManagedTextureArray`）与后台异步 Worker 压缩池 `AsyncBlockCompressor`（复用 `ga_bc7enc` + 小查表，Band 级并行、取消令牌与同步 `WaitReady`） | `GaUnitTests` CPU 单测覆盖 `FMT_R16_UNORM` 步长、外部文件源（`.png`/`.ktx2`/`.r16`）与程序化源统一抽象、异步多线程 Worker 压缩与单线程同步结果逐比特一致、过时请求取消无数据竞争；DX11 & Vulkan 双后端 `Texture2DArray` 异构源混搭采样通过且 Vulkan 零 Validation Error |
| **M1.2** | 实现 `TerrainComponent` 反射与声明式序列化、`TerrainGenerator`（确定性高度算子栈 + 坡度/海拔/曲率 4 层自动 SplatMap 生成，兼容外部基座高度/权重文件叠加）、`TerrainRenderer`（消费 `ManagedTexture` / `ManagedTextureArray` 异步上传、四叉树 CDLOD + 硬件实例化 Patch + 连续顶点 Morph + Height-Based Splatting + 陡坡 Triplanar + 双尺度 Macro Variation + 地形阴影投射 + `WalkableSlope`/`TerrainLod` 诊断视图） | CPU 单测覆盖程序化与外部基座高度场确定性、四叉树视锥剔除与 LOD 级差 `<= 1`；DX11 & Vulkan 双后端渲染起伏山坡，实测 M0 扫描 `.ktx2` + 外部 `.png` + `TextureGen` 三类源混搭 4 层地表与地形自阴影画面一致；压缩后显存下降 `>= 70%` 且后台压缩不阻塞主线程 |
| **M1.3** | 引入裁剪版 `Jolt Physics`（`source/ThirdParty/Jolt` + `source/cmake/JoltPhysics.cmake` 三层裁剪与 `RegisterAuroraPhysicsTypes()`）；实现 `PhysicsTypes`（Z-up ↔ Y-up 精确映射）、`ColliderLoader`（解析 M0 `collider.json`）、`ColliderComponent` 与 `PhysicsWorld`（地形 `HeightFieldShape`、静态模型与 `InstanceComponent` 同步、`Raycast`/`Sweep` 查询） | Windows DX11 / Vulkan Release 构建通过且 Jolt 体积增量 `<= 1.2 MB`；`GaUnitTests` 覆盖坐标系双向映射精度、地形采样高度与 Jolt `HeightFieldShape` 射线命中高度误差 `< 1 mm`、`collider.json` 凸包/胶囊/实例碰撞查询 |
| **M1.4** | 基于 Jolt `CharacterVirtual` 升级 `CharacterController`（贴地、最大爬坡角滑坡、Step-up 台阶、绕行扫描巨石与树干）；实现 `CameraCollision` SpringArm 防穿地/穿墙约束；接入 `CharacterSample` 主循环、Vulkan RTAO/RTShadow G-Buffer 与 `CheckpointRegistry` 确定性恢复 | 原有平地 `smoke` 全部保持通过；在百米起伏山地 + 扫描巨石场景中实测：平缓坡稳定行走、陡坡 `> 45°` 自然滑落、小石坎 Step-up、跳跃精准落于起伏地形表面、镜头贴山坡自动拉近无穿地帧、Checkpoint 恢复后同输入 120 步轨迹偏差 `< 1e-4 m` |
| **M1.5** | 在 `SceneAgentBridge` 注册 `terrain.summary` / `sample` / `set_recipe` / `sculpt` / `flush` 与 `physics.status` / `raycast` / `sweep` / `drop_to_ground`；扩展 `SceneDiagnostics` 上报地形指标；同步扩展 `aurora_client.py`、`aurora_cli.py`、`scene_templates.py` | 权限校验：`readonly` 拒绝 `terrain.set_recipe` / `sculpt` / `drop_to_ground --apply`；`expected_revision` 防过期与 `scene.undo/redo` 正确回滚雕刻算子 |
| **M1.6** | 新增 Python 回归测试 `tools/agent/tests/test_terrain_physics.py`、程序化室外地形范例 `tools/agent/examples/nordic_terrain.json` 与技能指南 `docs/agent/skills/terrain-and-physics.md`；跑通全量双后端端到端验收 | 全量回归通过：`ctest -L cpu` 零新增失败、Python unittest 全通过、`CharacterSample` DX11 & Vulkan 双后端 `playthrough` + 地形山地漫游截帧验收通过、Vulkan `logs.query(min_severity="error") == 0` 且无 Validation Error |
