# 阶段 M0 详细设计：扫描资源标准化管线与 AI Agent 资源发现系统

> [!IMPORTANT]
> **文档定位**：本文档为 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md) 中 **阶段 M0** 的独立详细设计，覆盖已拍板的技术决策、代码级重构边界、资产包规范、离线摄入流水线、Agent `asset.*` 协议与验收标准。实施与实测过程中如发现新约束，可直接修订本文档并将结论反向同步回整体路线图。

---

## 1. 目标、定位与已拍板的设计决策

M0 的核心目标是让 `AuroraEngine` **高效地加载、存储与渲染高规格室外扫描资产**，并让 **AI Agent 能够按语义、尺寸与视觉预览自主检索并选用美术资源**，为后续 M1（地形与碰撞）、M2（GPU Driven 剔除）、M4（双轨植被与接触融合）奠定统一的数据底座。

| 决策项 | 已定案方案 | 关键理由与边界 |
| :--- | :--- | :--- |
| **离线工具依赖** | 在 `source/ThirdParty/` 下仅面向离线工具 `AssetIngest` 引入轻量纯 C++ 源码 **`meshoptimizer`** 与 **`bc7enc_rdo`（`rgbcx` + `bc7enc`）** | 开箱即用、零外部工具安装依赖、不膨胀运行期 `engine.lib`；同时预留 `--encoder external` 钩子可选调用 `texconv`/`toktx` |
| **目标源资产格式** | 一等公民支持 **标准 `.glb`/`.gltf` 包** 与 **`.fbx` + 贴图文件**，同时支持**纯扫描地表材质贴图目录** | 不强耦合特定第三方商店私有格式（如私有目录布局），仅可选读取同目录旁路 JSON 标签作为补充元数据 |
| **运行期纹理格式与显存策略** | 主运行期格式采用**无超压缩硬件块 `KTX2`（`BC1`/`BC4`/`BC5`/`BC7`，全 Mip 链）**；**暂不考虑纹理 Streaming** | 现有 [Ktx2Loader.cpp](../../source/engine/Resource/Ktx2Loader.cpp) 纯 C++ 零依赖且跨平台；通过离线分辨率上限（`--max-tex`）+ `GpuTextureCache` 路径去重控显存，保持加载路径简洁确定 |
| **资产包文件命名** | `asset.json` + **`model.mesh`**（`.mesh` 二进制多 LOD 几何）+ `collider.json` + `textures/*.ktx2` + `preview_sheet.png` | 去掉多余前缀，命名直白清晰 |
| **PBR 材质规范策略** | **不做旧格式向后兼容**，直接将全引擎重构为统一现代 4 槽 PBR（`Base` + `Normal` UNORM XY/`BC5` + `ORM` + `Emissive`） | 消除双轨维护成本、冗余纹理拷贝和额外 Shader 采样开销，直接一步到位 |

---

## 2. 代码基线核查发现与反向架构修正

### 2.1 现有源码核查发现

1. **DX11 后端缺失多级 Mip 与压缩格式支持接口**：
   - Vulkan 后端（[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)）已实现 `SupportsTextureFormat` 与 `CreateTexture2DMips`（含 `BC7` / `ASTC`）；
   - DX11 后端（[TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp)）尚未 override 这两个虚函数（走基类默认失败路径），尽管 [FormatDX11.cpp](../../source/engine/DX11/FormatDX11.cpp) 已有 `BC7` 映射；
   - [Texture.cpp](../../source/engine/Resource/Texture.cpp) 中 `Surface::GetBlockBytes` 当前写死 `IsCompressed(fmt) ? 16u : GetStride(fmt)`，未区分 `BC1`/`BC4`（8 字节/块）与 `BC5`/`BC7`/`ASTC`（16 字节/块）。
2. **当前 PBR 加载与 Shader 显存放大达 6~9 倍**：
   - [SceneDynamicRenderer.cpp](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp) 当前加载 glTF 时：
     - 将切线法线在 CPU 上展开为有符号 **`RGBA16F`（8 B/px）**，[pbr-pixel-common.hlsli](../../dev/data/shader/dx11/pbr-pixel-common.hlsli) 直接读取 `.xyz`（未走 `[0,1]` 解码与 Z 重建）；
     - 将 `metallicRoughnessImage` 拆成**两张独立的 4 通道 `RGBA8`**（共 8 B/px）；
     - `alphaMode == Mask` 时再额外复制一张 `RGBA8` `OpacityMap`；
     - 所有 glTF 贴图均为 `nMipLevels = 1`（无 Mipmap），且忽略了 `doubleSided` 剔除状态。
   - **4K 单个材质显存对比账单**：
     - 改造前（无 Mip）：`RGBA16F` 法线 `128 MB` + 拆分 `Metallic`/`Roughness` `128 MB` + `Albedo` `64 MB` + `AO` `64 MB` + `Opacity` `64 MB` ≈ **`384 ~ 448 MB`**；
     - 改造后（含完整 13 级 Mip 链）：`BC7_SRGB` Albedo `~21.3 MB` + `BC5_UNORM` Normal `~21.3 MB` + `BC7_UNORM` ORM `~21.3 MB` ≈ **`64 MB`**；采用 `BC1` 档位（无平滑 Alpha）时进一步降至 **`~43 MB`**（降幅 **85% ~ 90%**）。
3. **零二次重烘（Zero Re-bake）预埋设计**：
   - M0 的资产包格式预先为后续阶段落盘所需数据，避免进入 M1/M2/M4 时重烘已有扫描库：
     - **M1**：预生成 `collider.json`（凸包/胶囊体/包围盒）；
     - **M2**：`model.mesh` 内置多 LOD 连续缓冲区、包围球与 `screenSizeThreshold`；
     - **M4**：`asset.json` 记录 `shading_model`、`double_sided`、`average_albedo_linear`、`recommended_sink_m`，植被贴图在离线生成 Mip 时执行 **Alpha Coverage Preserving**。

### 2.2 反向同步回整体路线图的调整

以下结论已同步回写至 [outdoor-agent-roadmap.md](outdoor-agent-roadmap.md)：

- 运行期主纹理格式定型为无超压缩硬件块 **`KTX2`**（不以 `DDS` 作为主格式）；
- **暂不考虑纹理 Streaming**，以离线分辨率上限 + `GpuTextureCache` 去重控显存；
- 明确 M0 前置补齐 DX11 `SupportsTextureFormat` / `CreateTexture2DMips` 及双后端 `BC1`/`BC4`/`BC5`；
- 全引擎直接统一重构为 4 槽现代 PBR 规范，不背负旧格式向后兼容包袱；
- 离线摄入源资产聚焦标准 `.glb`/`.gltf` 包、`.fbx` + 贴图文件与纯扫描地表材质贴图目录。

---

## 3. RHI 双后端压缩纹理与统一 PBR 材质重构

### 3.1 扩展 `Surface::Format` 与 `Ktx2Loader`

涉及修改文件：[Texture.h](../../source/engine/Resource/Texture.h)、[Texture.cpp](../../source/engine/Resource/Texture.cpp)、[FormatDX11.cpp](../../source/engine/DX11/FormatDX11.cpp)、[VulkanInternal.h](../../source/engine/vulkan/VulkanInternal.h)、[VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp)、[Ktx2Loader.h](../../source/engine/Resource/Ktx2Loader.h)、[Ktx2Loader.cpp](../../source/engine/Resource/Ktx2Loader.cpp)。

新增桌面端 4 种核心块压缩格式（保留已有 `FMT_BC7_UNORM` / `FMT_BC7_SRGB` 与移动端 `ASTC`）：

| `Surface::Format` | `DXGI_FORMAT` | `VkFormat` | 4×4 块字节数 | 典型用途 |
| :--- | :--- | :--- | :--- | :--- |
| `FMT_BC1_UNORM` | `DXGI_FORMAT_BC1_UNORM` | `VK_FORMAT_BC1_RGBA_UNORM_BLOCK` (133) | `8 B` | 低显存档 ORM 贴图 |
| `FMT_BC1_SRGB` | `DXGI_FORMAT_BC1_UNORM_SRGB` | `VK_FORMAT_BC1_RGBA_SRGB_BLOCK` (134) | `8 B` | 无平滑 Alpha / Mask 的不透明 Albedo |
| `FMT_BC4_UNORM` | `DXGI_FORMAT_BC4_UNORM` | `VK_FORMAT_BC4_UNORM_BLOCK` (139) | `8 B` | 单通道 Height / Displacement / Mask |
| `FMT_BC5_UNORM` | `DXGI_FORMAT_BC5_UNORM` | `VK_FORMAT_BC5_UNORM_BLOCK` (141) | `16 B` | 切线空间法线贴图（`UNORM` RG 双通道，Shader 重建 Z） |
| `FMT_BC7_UNORM` / `SRGB` | 已有 | 已有 | `16 B` | 高品质 Albedo（含 Mask Alpha）、高品质 ORM |

**关键实现项**：
- 修正 `Surface::GetBlockBytes(Format fmt)` 准确返回 `8u`（`BC1`/`BC4`）或 `16u`（`BC5`/`BC7`/`ASTC`）。
- 在 [TextureDX11.cpp](../../source/engine/DX11/TextureDX11.cpp) 补齐：
  - `SupportsTextureFormat(format)`：调用 `ID3D11Device::CheckFormatSupport` 校验 `D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE`；
  - `CreateTexture2DMips(desc, mips, mipCount, generateMips)`：
    - 预烘焙多级 Mip（含全部 BC 压缩格式）：构建 `D3D11_SUBRESOURCE_DATA[mipCount]`，按 `D3D11_USAGE_IMMUTABLE` 创建 `ID3D11Texture2D` 与 `SRV`；
    - 未压缩且 `generateMips == true`：使用 `D3D11_USAGE_DEFAULT` + `D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET` + `D3D11_RESOURCE_MISC_GENERATE_MIPS`，上传 Mip 0 后调用 `ImmediateContext->GenerateMips(srv)`。
- 在 [VulkanResources.cpp](../../source/engine/vulkan/VulkanResources.cpp) 将 `supportsBc_` 检查覆盖到 `BC1`/`BC4`/`BC5`/`BC7` 全系列。
- [Ktx2Loader.cpp](../../source/engine/Resource/Ktx2Loader.cpp) 增加 `BC1`/`BC4`/`BC5` `VkFormat` 映射，一次性完整解析并上传全部 Mip 级（无超压缩 `supercompressionScheme == 0`）。

### 3.2 全引擎统一 4 槽 PBR 材质规范（不做旧兼容）

涉及修改文件：[routed-opacity.hlsli](../../dev/data/shader/dx11/routed-opacity.hlsli)、[pbr-pixel-common.hlsli](../../dev/data/shader/dx11/pbr-pixel-common.hlsli) 及关联 ShaderPack 与上游调用方。

#### 1. 统一 4 槽贴图绑定

| 贴图槽位 | 内容与通道约定 | 默认回退贴图 | 推荐格式 |
| :--- | :--- | :--- | :--- |
| `BaseTexture` | `RGB` = 线性化 Albedo（sRGB 贴图采样），`A` = Opacity | `1×1` `(255,255,255,255)` sRGB | `BC7_SRGB`（含 Alpha）或 `BC1_SRGB` |
| `NormalMap` | 标准 **`[0, 1]` UNORM** 切线空间法线 XY | `1×1` `(128,128,255,255)` Linear | `BC5_UNORM` |
| `OrmMap` | **`R` = AO，`G` = Roughness，`B` = Metallic** | `1×1` `(255,255,255,255)` Linear | `BC7_UNORM` 或 `BC1_UNORM` |
| `EmissiveMap` | `RGB` = 自发光色（可选） | `1×1` 白色（有发光因子）或黑色 | `BC7_SRGB` / `BC1_SRGB` |

> **移除的旧槽位**：直接移除分离的 `MetallicMap`、`RoughnessMap`、`AmbientOcclusionMap` 与 `OpacityMap`；注册前核对实际寄存器编号，确保不与阴影、IBL、RTAO/RTShadow 贴图槽冲突。

#### 2. 常量缓冲与像素着色逻辑

复用 [routed-opacity.hlsli](../../dev/data/shader/dx11/routed-opacity.hlsli) 中 `cbuffer MaterialParams : register(b2)` 原有 `float3 MaterialParamsPad`（无额外显存对齐膨胀，也不需要旧格式兼容位掩码）：

```hlsl
cbuffer MaterialParams : register(b2)
{
    float AlphaCutoff;
    float UseMaterialFactors;
    float MetallicFactor;
    float RoughnessFactor;
    float4 BaseColorFactor;
    float4 EmissiveFactor;
    float DisableShadowReceive;
    float NormalScale;
    float OcclusionStrength;
    float MaterialParamsPad;
};
```

- **Alpha Mask 裁剪**：直接采样 `BaseTexture.Sample(BaseSampler, uv).a * BaseColorFactor.a` 与 `AlphaCutoff` 执行 `clip(...)`；
- **ORM 解包**：单次采样 `float3 orm = OrmMap.Sample(BaseSampler, uv).rgb;`，分别映射 `ao = lerp(1.0, orm.r, OcclusionStrength)`、`roughness = orm.g`、`metallic = orm.b`；
- **UNORM XY 法线解码与双面翻转**：
  ```hlsl
  float2 nxy = (NormalMap.Sample(BaseSampler, uv).xy * 2.0 - 1.0) * NormalScale;
  float nz = sqrt(saturate(1.0 - dot(nxy, nxy)));
  float3 mapped = float3(nxy, nz);
  float3 baseNormal = NormalizeOrZero(input.normal) * (isFrontFace ? 1.0 : -1.0);
  ```
- **双面光栅化**：`GpuMaterial` 增加 `bool doubleSided`，当为 `true`（如树叶、蕨类）时渲染状态切换 `CullMode::None`。

#### 3. 同步迁移的上游模块（一次性切换）

1. **`SceneDynamicRenderer`**（[SceneDynamicRenderer.h](../../source/engine/Render/Pipeline/SceneDynamicRenderer.h) / [.cpp](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp)）：
   - 删除 `UploadNormalHalf` 与 glTF `metallicRoughnessImage` 拆两张 `RGBA8`、复制 `OpacityMap` 的旧逻辑；
   - 裸 `.glb`/`.gltf` 加载也统一打包为 `OrmMap`（`R=AO, G=Roughness, B=Metallic`）、保持 `[0,1]` UNORM 法线并调用 GPU 自动 Mipmap 生成（`CreateTexture2DMips(..., generateMips = true)`）；
   - `.ktx2` 直接零拷贝上传全部预烘焙 Mip 链。
2. **`TextureGen`**（[TextureGraph.h](../../source/engine/Render/TextureGen/TextureGraph.h)）：
   - `NormalFromHeight` 直接输出 `[0, 1]` `RGBA8` UNORM 切线法线，去掉原有的 `RGBA16F` 有符号法线特殊分支与相关回读转换逻辑；
   - 若程序化材质同时配置 `ao`/`roughness`/`metallic`，在材质组装阶段打包为统一 `OrmMap`。
3. **`FBXViewer`**：同步切换材质绑定至 4 槽 `BaseTexture` / `NormalMap` / `OrmMap` / `EmissiveMap` 并重建 DX11/Vulkan ShaderPack。
4. **单元测试**：同步更新 `GaUnitTests`、`FBXViewerSwitchTest`、`TextureGenTest` 中的法线/贴图断言。

### 3.3 `GpuTextureCache` 贴图去重与显存统计

在引擎渲染资源层新增 `GpuTextureCache`：
- 按规范化文件路径 + 色彩空间（sRGB / Linear）缓存 `std::shared_ptr<Texture>`，多资产或变体引用同一 `.ktx2` 时只上传一次 GPU；
- 提供 `EstimateTextureBytes(const Texture::Desc&)`，按各级 Mip 实际块大小精确累计显存；
- 在 [SceneDiagnostics.h](../../source/engine/Render/Diagnostics/SceneDiagnostics.h) 的 `render stats` 与 `render material-status` 中上报 `texture_vram_bytes` 与 `compressed_texture_count`，方便 Agent 验证压缩效果与显存预算。

---

## 4. Cooked 资产包规范与 `.mesh` 二进制格式

### 4.1 目录结构

每个烘焙后的扫描资产存放在 `<library_root>/assets/<asset_id>/`：

```text
<library_root>/
  catalog.json
  assets/
    <asset_id>/
      asset.json
      model.mesh
      collider.json
      textures/
        <slot>_albedo.ktx2
        <slot>_normal.ktx2
        <slot>_orm.ktx2
        <slot>_emissive.ktx2      # 可选
      preview_sheet.png
```

### 4.2 紧凑二进制几何文件 `model.mesh`（v1）

采用小端序固定字节头 + 连续分段数组，便于单次 I/O 直读上传 GPU，也为后续 M2 GPU Driven 合并 MegaBuffer 做好布局准备：

```cpp
struct AuroraMeshHeaderV1
{
    char     magic[8];          // "AURM0001"
    uint32_t version;           // 1
    uint32_t flags;             // bit0: hasTangent
    float    boundsMin[3];      // Aurora 右手系 Z-up，米制
    float    boundsMax[3];
    float    boundingSphere[4]; // center.xyz, radius
    uint32_t lodCount;          // 1..4
    uint32_t subMeshCount;      // 所有 LOD 子网格总数
    uint32_t materialSlotCount;
    uint32_t totalVertexCount;  // 所有 LOD 顶点连续拼接
    uint32_t totalIndexCount;   // 所有 LOD 索引连续拼接
};

struct AuroraMeshLodRecord
{
    uint32_t firstSubMesh;
    uint32_t subMeshCount;
    uint32_t vertexOffset;
    uint32_t vertexCount;
    uint32_t indexOffset;
    uint32_t indexCount;
    float    screenSizeThreshold; // 推荐切换屏幕高度占比，如 1.0 / 0.25 / 0.10 / 0.03
    float    geometricError;      // meshoptimizer 简化误差
};

struct AuroraMeshSubMeshRecord
{
    uint32_t firstIndex;        // 相对本 LOD indexOffset
    uint32_t indexCount;
    uint32_t materialSlot;
    float    boundsMin[3];
    float    boundsMax[3];
};
```

文件顺序：`Header` -> `LodRecord[lodCount]` -> `SubMeshRecord[subMeshCount]` -> `Vertex[totalVertexCount]`（复用 48 字节 `GltfStaticVertex`：`float3 position, float3 normal, float4 tangent, float2 uv0`）-> `uint32_t indices[totalIndexCount]`。

### 4.3 碰撞代理文件 `collider.json`（为 M1 预埋）

```json
{
  "schema_version": 1,
  "kind": "convex_hull",
  "hull_vertices": [[0.0, 0.0, 0.0], [1.1, 0.2, 0.0]],
  "hull_indices": [0, 1, 2]
}
```
支持三种代理：`convex_hull`（对低级 LOD 执行纯 C++ 3D QuickHull 生成水密凸包，上限 64 顶点）、`capsule`（树木主干按底部 `0 ~ 3m` 点云拟合半径与高度）与 `box`（兜底轴对齐包围盒）。

### 4.4 资产清单 `asset.json`

```json
{
  "schema_version": 1,
  "id": "rock_nordic_granite_01",
  "display_name": "Nordic Granite Boulder 01",
  "source_kind": "glb",
  "source_hash": "sha256:...",
  "category": "rock",
  "subcategory": "boulder",
  "biome_tags": ["nordic", "alpine", "temperate_forest"],
  "tags": ["granite", "mossy", "weathered"],
  "scale_class": "medium_prop",
  "metrics": {
    "dimensions_m": [2.45, 1.82, 1.38],
    "footprint_radius_m": 1.18,
    "bottom_open_ratio": 0.42,
    "recommended_sink_m": [0.08, 0.22],
    "max_slope_deg": 40.0,
    "align_to_normal": true,
    "average_albedo_linear": [0.16, 0.17, 0.15],
    "average_roughness": 0.78
  },
  "mesh": {
    "file": "model.mesh",
    "lods": [
      {"level": 0, "triangles": 18420, "screen_size": 1.0},
      {"level": 1, "triangles": 7210,  "screen_size": 0.25},
      {"level": 2, "triangles": 2480,  "screen_size": 0.10},
      {"level": 3, "triangles": 680,   "screen_size": 0.03}
    ]
  },
  "collider": {
    "file": "collider.json",
    "kind": "convex_hull",
    "vertex_count": 48
  },
  "materials": [
    {
      "slot": "granite_main",
      "shading_model": "standard_pbr",
      "alpha_mode": "opaque",
      "alpha_cutoff": 0.5,
      "double_sided": false,
      "normal_scale": 1.0,
      "occlusion_strength": 1.0,
      "textures": {
        "albedo": "textures/granite_main_albedo.ktx2",
        "normal": "textures/granite_main_normal.ktx2",
        "orm": "textures/granite_main_orm.ktx2"
      },
      "estimated_vram_bytes": 16777216
    }
  ],
  "preview": {
    "contact_sheet": "preview_sheet.png",
    "views": ["front", "side", "top", "iso45"]
  }
}
```

**纯扫描地表材质变体**：当资产仅用于地形多层 Splatting（无网格）时，`"category": "surface_material"`，省略 `mesh` 与 `collider`，并在 `materials[0].textures` 中额外提供 `height`（`BC4_UNORM`）及 `physical_tile_size_m`（如 `[2.0, 2.0]` 米）。

---

## 5. 离线资产摄入工具（`AssetIngest`）与缩略图烘焙

在 `source/tools/AssetIngest/` 新增独立 CMake 可执行目标 `AssetIngest`，**不链接进运行期 `engine.lib`**。第三方源码 `meshoptimizer` 与 `bc7enc_rdo`（`rgbcx` + `bc7enc`）放置于 `source/ThirdParty/` 下并仅链接至该工具。

```mermaid
flowchart LR
    S["源资产\n(.glb/.gltf | .fbx+贴图 | 纯材质贴图目录)"] --> P1["1. 解析与贴图通道匹配"]
    P1 --> P2["2. Z-up 米制与 Pivot 归一化"]
    P2 --> P3["3. meshoptimizer LOD 生成与优化"]
    P3 --> P4["4. 物理度量、凸包与防露底分析"]
    P4 --> P5["5. Mip 生成与 KTX2 块压缩"]
    P5 --> P6["6. 4 视角缩略图与 catalog.json 刷新"]
```

### 6 步流水线详情

1. **源资产解析与贴图匹配**：
   - **标准 `.glb`/`.gltf`**：复用 [GltfStaticScene.cpp](../../source/engine/Resource/GltfStaticScene.cpp) 解析网格、材质与嵌入式/外链贴图；
   - **`.fbx` + 贴图文件**：复用 [FbxScene.h](../../source/sample/FBXViewer/FbxScene.h) 的 `ufbx` 解析链路；按确定性文件名后缀/正则自动识别并配对贴图通道：
     - Albedo：`_Albedo`、`_BaseColor`、`_Diffuse`、`_Color`、`_Col`
     - Normal：`_Normal`、`_NormalGL`、`_NormalDX`、`_Nrm`（支持 `--normal-convention auto|gl|dx`，为 `dx` 时自动翻转绿通道 Y）
     - Roughness：`_Roughness`、`_Rough`；Metallic：`_Metallic`、`_Metal`；AO：`_AO`、`_Occlusion`、`_AmbientOcclusion`
     - Opacity：`_Opacity`、`_Alpha`、`_Mask`（合并写入 `Albedo.a`）；Height：`_Height`、`_Displacement`、`_Disp`
     - 可选读取同目录旁路 `<name>.meta.json` 补充 `biome_tags`、`tags`、`category`、`double_sided` 等人工语义标签；
   - **纯扫描地表材质目录**：无模型文件但命中多张 PBR 通道贴图时，自动按 `surface_material` 产出。
2. **坐标、单位与 Pivot 归一化**：
   - 统一转换至 Aurora 右手系 `Z-up` 米制单位（自动处理 FBX `cm -> m` 缩放）；
   - 支持 `--pivot bottom_center|center|preserve`（默认 `bottom_center`，底面 XY 中心对齐 `(0, 0, 0)`）；
   - 缺失法线或切线时自动计算正交切线帧。
3. **多级 LOD 简化与优化**：
   - 若输入包含预制多级 LOD 命名（如 `*_LOD0`, `*_LOD1`, ...），优先直接复用；
   - 否则调用 `meshoptimizer`（`meshopt_simplify` 开启属性加权保护 UV 接缝与法线）按可配置比例（默认 `100% / 40% / 15% / 4%`）生成 `LOD0 ~ LOD3`，随后执行顶点缓存与 Overdraw/Fetch 重排优化。
4. **物理度量、凸包与防露底分析**：
   - 计算精确 `dimensions_m`、`footprint_radius_m`、包围球与 3D QuickHull 简化凸包（写入 `collider.json`）；
   - **底面开放度检测（`bottom_open_ratio`）**：统计底部 `z ∈ [0, 0.15 * height]` 区间内的开放裸边占比，结合占地半径给出 `recommended_sink_m` 区间（如 `[0.08, 0.22]`），预防扫描岩石底部未封口悬空；
   - 采样 Albedo 与 Roughness 计算线性均值 `average_albedo_linear` 与 `average_roughness`。
5. **纹理预处理、保真 Mipmap 与 KTX2 压缩**：
   - 按 `--max-tex`（默认 `2048`，支持 `1024 / 2048 / 4096`）统一限制分辨率上限；
   - 将 `AO -> R`、`Roughness -> G`、`Metallic -> B` 打包为 `ORM`，`Opacity` 合并至 `Albedo.a`；
   - **Mipmap 生成**：颜色贴图在线性空间下采样后转回 sRGB（避免远景变暗）；法线贴图逐级重新归一化；当 `alpha_mode == mask`（植被叶片）时，逐级执行 **Alpha Coverage Preserving**（调整 Mip Alpha 缩放以保持 `>= alphaCutoff` 像素占比与 Mip 0 一致）；
   - 调用内置 `bc7enc` / `rgbcx`（或 `--encoder external` 调用外部 `toktx`/`texconv`）输出无超压缩 `KTX2`：Albedo（`BC7_SRGB` 或无 Alpha 可选 `BC1_SRGB`）、Normal（`BC5_UNORM`）、ORM（`BC7_UNORM` 或 `BC1_UNORM`）、Height（`BC4_UNORM`）。
6. **缩略图烘焙（`preview_sheet.png`）与增量目录更新**：
   - 生成 `512×512` 的 4 宫格缩略图（前 / 侧 / 顶 / 45° 等轴测，左下角附 `1.0m` 比例尺与尺寸标注）；
   - 优先使用引擎 Headless PBR 离屏渲染输出真实带贴图缩略图；无 GPU/CI 环境自动回退 CPU 软渲染预览（复用 [ProceduralPreview.cpp](../../source/engine/Scene/Procedural/ProceduralPreview.cpp) 的正交光栅思路），确保离线流水线始终可验证；
   - 原子写入 `<library_root>/catalog.json`，基于 `source_hash` 自动跳过未变更资产。

---

## 6. 运行时集成与 AI Agent 发现协议（`asset.*`）

### 6.1 运行时 `AssetCatalog` 与 `ModelComponent` 扩展

- **新增 `AssetCatalog`（`source/engine/Resource/AssetCatalog.h/.cpp`）**：
  - 支持挂载一个或多个资产库根目录（启动参数 `--asset-library <dir>` 或环境变量 `AURORA_ASSET_LIBRARY`）；
  - 启动时仅加载轻量 `catalog.json` 元数据（千级资产约 `1~2 MB`，解析 `< 15 ms`），不预加载网格或贴图；
  - 提供确定性的 ID 解析、多维筛选与 CIE Lab 色差推荐实现（可直接通过 CPU 单测覆盖）。
- **扩展 [SceneComponents.h](../../source/engine/Scene/SceneComponents.h)**：
  - `ModelSource` 新增 `CatalogAsset = 6`；
  - `assetPath_` 存储标准化 URI `asset://<asset_id>`；`scene batch` 与模板展开（[scene_templates.py](../../tools/agent/scene_templates.py)）支持简写 `"asset": "<asset_id>"`；
  - 新增 `int forcedLod_ = -1`（`-1` 按屏幕高度占比自动切换，`0..3` 锁定指定 LOD 供诊断）与只读 `std::uint32_t activeLod_ = 0`（回报至 `render node-status`）；
  - `InstanceComponent` 与 `mesh scatter-instances` 原生兼容 `CatalogAsset` 节点原型。

### 6.2 Agent `asset.*` 命令族

在 [AgentServer.cpp](../../source/engine/Core/AgentServer.cpp) 延续已有 `asset.validate` / `asset.patch` / `asset.rollback` 扩展 5 个命令：

| 命令 | 权限 | 主要参数 | 返回要点（默认 `detail="summary"`） |
| :--- | :--- | :--- | :--- |
| `asset.summary` | `ReadOnly` | 可选 `biome` | `total_assets`、按 `category` / `biome` / `scale_class` 计数、`mounted_libraries`、当前 GPU 压缩格式支持列表 |
| `asset.search` | `ReadOnly` | `query`、`category`、`subcategory`、`biome`、`tags`、`min_size_m` / `max_size_m`、`scale_class`、`max_lod0_tris`、`shading_model`、`offset`、`limit`（默认 16，上限 64） | 精简资产卡片（`id`, `category`, `dimensions_m`, `scale_class`, `lod0_tris`, `recommended_sink_m`, `tags`, `vram_mb`）+ `truncated` / `next_offset` |
| `asset.inspect` | `ReadOnly` | `id`（或 `ids` 数组） | 完整 `metrics`、`lods`、`materials` 槽位与显存估算、`collider` 概要、`preview_sheet_path`（绝对路径，供多模态 Agent 直接查看） |
| `asset.recommend_palette` | `ReadOnly` | `biome` / `theme`、`mood`、`target_albedo_range`、各类数量配额 | 基于标签匹配 + **CIE Lab 色差距离**确定性推荐一套色调统一的 `terrain_surfaces`、`hero_trees`、`shrubs`、`large_rocks`、`medium_rocks`、`small_debris` |
| `asset.reload_catalog` | `Dev` | 无 | 热重载磁盘上新摄入的 `catalog.json`，返回新增/更新/移除计数 |

### 6.3 Python CLI / SDK 调用范例

同步扩展 [aurora_cli.py](../../tools/agent/aurora_cli.py)、[aurora_client.py](../../tools/agent/aurora_client.py) 与 [scene_templates.py](../../tools/agent/scene_templates.py)：

```powershell
python .\tools\agent\aurora_cli.py asset ingest --src <扫描资产目录> --library <资产库目录> --max-tex 2048
python .\tools\agent\aurora_cli.py asset summary --session outdoor
python .\tools\agent\aurora_cli.py asset search --session outdoor --category rock --biome nordic --min-size 1.5 --max-size 5.0
python .\tools\agent\aurora_cli.py asset inspect --session outdoor --id rock_nordic_granite_01
python .\tools\agent\aurora_cli.py asset recommend --session outdoor --biome nordic --mood overcast
python .\tools\agent\aurora_cli.py asset reload --session outdoor
```

---

## 7. 子阶段拆解（M0.1 ~ M0.5）与分层验收标准

| 子阶段 | 核心工程内容 | 验收标准（分层验证） |
| :--- | :--- | :--- |
| **M0.1** | 补齐 `BC1`/`BC4`/`BC5` 格式枚举与映射、修正 `GetBlockBytes`、实现 DX11 `SupportsTextureFormat` / `CreateTexture2DMips`；全引擎重构为统一 4 槽 PBR Shader 并迁移 `SceneDynamicRenderer`、`TextureGen`、`FBXViewer` 与 ShaderPack；引入 `GpuTextureCache` 与显存统计 | `GaUnitTests` CPU 单测覆盖 KTX2 解析与块大小；DX11 & Vulkan 双后端 `FBXViewerSwitchTest`、`TextureGenTest` 与 `playthrough` 全部通过；Vulkan 零 Validation Error |
| **M0.2** | 实现 `.mesh` 二进制读写器、`AssetCatalog` 元数据加载与索引、`ModelSource::CatalogAsset`、`"asset"` 模板简写、屏幕占比 LOD 自动切换与 `forcedLod_` | CPU 单测覆盖 `.mesh` 读写往返、LOD 阈值与 `AssetCatalog` 过滤/Lab 推荐；`CharacterSample` 双后端正确渲染测试 `.mesh` + `.ktx2` 并支持 `InstanceComponent` 散布 |
| **M0.3** | 引入 `meshoptimizer` 与 `bc7enc_rdo`（仅离线目标）；完成 `AssetIngest`（`.glb`/`.gltf` 与 `.fbx` + 贴图适配器、Z-up 米制归一化、LOD 简化、QuickHull 凸包、`bottom_open_ratio` / `recommended_sink_m`、Alpha Coverage 保真 Mip 与 KTX2 压缩） | 实测摄入标准 `.glb`、`.fbx`+贴图及带 Mask 树叶样本；压缩后显存较原始 `RGBA8` 下降 `>= 70%`；LOD 面数递减、法线与双面朝向正确 |
| **M0.4** | 实现 `512×512` 4 视角 + `1.0m` 比例尺缩略图烘焙（Headless PBR 主路径 + 无 GPU CPU 软渲染回退）并接入 `AssetIngest` | 输出非全黑、比例尺清晰、四视角居中的 `preview_sheet.png`；无 GPU CI 路径单测通过 |
| **M0.5** | 在 `AgentServer` 注册 `asset.summary` / `search` / `inspect` / `recommend_palette` / `reload_catalog`；扩展 CLI/SDK 与 `scene_templates.py`；新增 `tools/agent/tests/test_asset_catalog.py` 与使用文档 | 端到端闭环：离线摄入 -> 启动 `CharacterSample`（DX11 & Vulkan）-> Agent 检索并读取缩略图 -> `scene batch` 创建并 `scatter-instances` -> 核查 `render stats` 显存统计、`screenshot` 与零错误日志 |
