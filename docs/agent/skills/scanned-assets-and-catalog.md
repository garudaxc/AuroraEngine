# 扫描资产离线摄入与 AI Agent 目录发现指南

本文档说明如何将外部扫描资源（标准 `.glb`/`.gltf`、`.fbx` + PBR 贴图文件、纯扫描地表材质贴图目录）离线标准化为 `AuroraEngine` Cooked 资产库，并通过 `asset.*` 命令自主发现、检视缩略图与搭建室外场景。

## 1. 离线摄入（`AssetIngest`）

构建离线摄入工具（不进入运行期 `engine.lib`）：

```powershell
.\build.bat -Modules "AssetIngest" -Config Release -Backend Vulkan
```

使用 CLI 批量或单个摄入扫描资源（自动跳过 `source_hash` 未变更项）：

```powershell
python .\tools\agent\aurora_cli.py asset ingest `
  --src <扫描源目录或模型文件> `
  --library <资产库目录> `
  --max-tex 2048 `
  --pivot bottom_center `
  --compression bc7
```

**摄入自动完成的工作**：
1. 坐标系与单位统一转为 Aurora 右手系 Z-up 米制，`bottom_center` 将底面居中对齐原点。
2. 使用 `meshoptimizer` 生成多级 LOD（默认 `100% / 40% / 15% / 4%`）并输出 `model.mesh`。
3. 生成 3D 凸包/树干胶囊碰撞代理 `collider.json`，并计算 `bottom_open_ratio` 与 `recommended_sink_m` 防露底建议。
4. 将贴图标准化为 4 槽现代 PBR（`Albedo.rgba`、`Normal` UNORM XY、`ORM` `R=AO/G=Rough/B=Metal`、`Emissive`）及可选 `Height`，生成线性/法线/Alpha Coverage 保真 Mipmap，并多线程压制为无超压缩 `BC7`/`BC5`/`BC1`/`BC4` `.ktx2`（显存较原始 `RGBA8` 下降 75%~87.5%）。
5. 烘焙 `512×512` 四视角 + 比例尺缩略图 `preview_sheet.png`，原子更新 `<library>/catalog.json`。

### 旁路元数据（可选 `<model>.meta.json` 或 `meta.json`）

```json
{
  "category": "foliage",
  "subcategory": "fern",
  "biome_tags": ["nordic_forest"],
  "tags": ["fern", "understory"],
  "double_sided": true,
  "shading_model": "foliage_sss",
  "alpha_mode": "mask",
  "alpha_cutoff": 0.5
}
```

## 2. 运行时挂载与 Agent 资产发现

启动 `CharacterSample` 或 `FBXViewer` 时传入 `--asset-library <dir>`（可重复）或设置环境变量 `AURORA_ASSET_LIBRARY`（Windows 以 `;` 分隔）。

```powershell
# 1. 概览库内资产分布与当前 GPU 压缩纹理支持
python .\tools\agent\aurora_cli.py asset summary --session outdoor

# 2. 按生态、类别、尺寸、面数或着色模型检索（默认 summary 卡片分页）
python .\tools\agent\aurora_cli.py asset search --session outdoor --category rock --biome nordic_forest --min-size 1.5 --max-size 5.0

# 3. 检视单个或多个资产完整度量、LOD、显存估算与 preview_sheet_path 缩略图路径
python .\tools\agent\aurora_cli.py asset inspect --session outdoor --id rock_nordic_granite_01

# 4. 基于 CIE Lab 色差距离推荐色调协调的整套生态配盘
python .\tools\agent\aurora_cli.py asset recommend --session outdoor --biome nordic_forest --mood overcast

# 5. 热重载新摄入的 catalog.json（dev 模式；可附带 --library 挂载新库）
python .\tools\agent\aurora_cli.py asset reload --session outdoor
```

> [!TIP]
> 多模态 Agent 在摆放核心地标或植被前，应先调用 `asset inspect` 读取 `preview_sheet_path` 确认造型、比例尺与 `recommended_sink_m`，再下发 `scene batch`。

## 3. 在场景与模板中引用目录资产

在 `scene batch` 或模板 JSON 中使用 `"asset"` 简写（纯 ID 会自动展开为 `asset://<id>`）：

```json
{
  "ops": [
    {
      "op": "create_node",
      "name": "HeroBoulder",
      "asset": "rock_nordic_granite_01",
      "position": [2.0, 3.0, -0.10]
    },
    {
      "op": "create_node",
      "name": "RockScatterProto",
      "asset": "asset://rock_nordic_granite_01",
      "forced_lod": -1
    }
  ]
}
```

- 节点自动按屏幕高度占比切换 LOD；调试时可设置 `Model.forced_lod`（`0..3`，`-1` 恢复自动）。
- 可直接作为 `mesh scatter-instances` 的 `--target-node` 原型进行 GPU 实例化散布，也可作为 `mesh sample-surface` 的采样表面。
- 用 `render node-status` 核查 `render_path`（`catalog_asset` / `catalog_asset_instanced`）、`lod_count`、`active_lod`，用 `render stats` 核查 `compressed_texture_count` 与 `texture_vram_bytes`。
