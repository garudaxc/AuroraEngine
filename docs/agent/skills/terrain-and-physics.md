# CDLOD 程序化地形与 Jolt 物理碰撞指南

本文档说明如何在 `AuroraEngine` 中使用可碰撞程序化/混合源四叉树 CDLOD 地形、裁剪版 Jolt Physics 碰撞与角色物理，以及面向 AI Agent 的 `terrain.*` 与 `physics.*` 控制平面命令。

## 1. 核心架构与数据流

- **四叉树 CDLOD 渲染**：`TerrainComponent` + `TerrainGenerator` + `TerrainRenderer` 基于 `FMT_R16_UNORM` 高度图与 4 层 `Texture2DArray` PBR（`Albedo`、`Normal`、`ORM`、`Height`），支持连续顶点 Morph、高度感知混合（Height-Based Splatting）、陡坡三平面映射（Triplanar）、双尺度 Macro Variation 与定向阴影同步投射。
- **统一纹理对象与异步压缩**：高度图、权重图、Macro 图与 4 层 PBR 通道均通过 `TextureSourceSpec` / `ManagedTexture` / `ManagedTextureArray` 统一抽象，无缝混搭 **外部文件（`.ktx2`/`.png`/`.jpg`/`.tga`/`.r16`）**、**M0 扫描目录地表资产（`catalog`）**、**运行时程序化生成（`procedural`）** 与 **常量（`constant`）**；BC7/BC5/BC4 块压缩运行在后台 `AsyncBlockCompressor` 线程池，显存较未压缩 RGBA8 下降 `>= 70%`。
- **裁剪版 Jolt Physics v5.3.0**：三层裁剪（编译宏 + CMake 白名单 + 最小 `EnsureAuroraPhysicsInitialized()`），严格右手系正交映射 `ToJolt(x, y, z) = (x, z, -y)`，直接复用量化后的 `TerrainCpuField` 构建 `HeightFieldShape`（渲染与碰撞零偏差）。
- **角色与相机防穿模**：`CharacterController` 由 Jolt `CharacterVirtual` 驱动（支持贴地、最大爬坡角 `max_slope_deg` 陡坡自然滑落、`<= 0.40 m` Step-up、Collide-and-Slide、Checkpoint 确定性恢复）；`CameraComponent` 通过 `CameraCollision` SpringArm 球体扫掠与 `terrain_clearance` 防穿地/防穿墙。

## 2. 快速上手：`CharacterSample` 与地形配方

启动带北欧丘陵地形的 `CharacterSample`：

```powershell
.\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan --terrain-preset nordic_hills
```

或者通过 Agent 会话加载声明式配方 [nordic_terrain.json](../../../tools/agent/examples/nordic_terrain.json)：

```powershell
# 1. 启动 dev 会话
python .\tools\agent\aurora_cli.py session start --name outdoor --exe .\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan --headless

# 2. 原子设置地形配方并同步等待重建与物理同步
python .\tools\agent\aurora_cli.py terrain set-recipe --session outdoor --node /Terrain --create-if-missing --file .\tools\agent\examples\nordic_terrain.json --sync

# 3. 核查地形摘要、显存压缩率与异步构建状态
python .\tools\agent\aurora_cli.py terrain summary --session outdoor
python .\tools\agent\aurora_cli.py terrain flush --session outdoor
```

## 3. `terrain.*` 控制平面命令

| 命令 | 权限 | 说明 |
| :--- | :--- | :--- |
| `terrain summary [--node /Terrain] [--detail full]` | `ReadOnly` | 查询地形尺寸、分辨率、高度区间、纹理源类型（`procedural`/`file`/`catalog`/`constant`）、`build_state` 与显存压缩统计 |
| `terrain sample --points "0,0;15,20;-30,45"` | `ReadOnly` | 单次批量查询 1..4096 个世界 XY 点的高度 `z`、单位法线、坡度角 `slope_deg`、4 层 `splat_weights` 与 `dominant_layer` |
| `terrain set-recipe [--file FILE] [--preset ...] [--seed ...] [--sync]` | `Dev` | 原子更新地形配方或外部纹理绑定，压入 Undo 栈并触发地形与 Jolt 高度场同步刷新；支持 `--expected-revision` |
| `terrain sculpt --op <op> ... [--sync]` | `Dev` | 非破坏性追加雕刻/涂抹算子（`flatten_disk`/`stamp_hill`/`flatten_path`/`paint_disk`/`paint_path` 等），自动物化预设基座，可 `scene undo` 完整撤销 |
| `terrain flush [--node /Terrain]` | `Dev` | 阻塞等待后台 Worker 加载/生成/压缩任务完成并上传 GPU，同步物理世界 |

常用雕刻示例：

```powershell
# 在原点压平出生平地（半径 8m，过渡 12m，目标高度 0m）
python .\tools\agent\aurora_cli.py terrain sculpt --session outdoor --node /Terrain --op flatten_disk --center 0,0 --radius 8 --falloff 12 --target-height 0 --sync

# 在 (20, 15) 抬升一座 12m 高小丘
python .\tools\agent\aurora_cli.py terrain sculpt --session outdoor --node /Terrain --op stamp_hill --center 20,15 --radius 12 --falloff 8 --delta-height 12 --sync

# 在路径上涂抹第 2 层砂砾贴图
python .\tools\agent\aurora_cli.py terrain sculpt --session outdoor --node /Terrain --op paint_path --layer 2 --points "0,0;10,18;24,36" --width 4 --falloff 3 --strength 0.9 --sync
```

## 4. `physics.*` 控制平面命令与贴地落位

| 命令 | 权限 | 说明 |
| :--- | :--- | :--- |
| `physics status` | `ReadOnly` | 查看 Jolt 物理世界摘要（地形分辨率、静态刚体数、实例碰撞体数、共享扫描资产形状数、角色 `grounded`/`slope_deg`/`sliding` 状态） |
| `physics raycast --origin X,Y,Z --dir DX,DY,DZ [--max-dist 200] [--layers terrain,static]` | `ReadOnly` | 单条或批量（`--json '{"rays":[...]}'`，上限 1024）射线检测 |
| `physics sweep --shape sphere\|capsule\|box --from X,Y,Z --to X,Y,Z [--radius 0.25]` | `ReadOnly` | 形状扫掠（检查道路净宽、相机视线遮挡与障碍物净空） |
| `physics drop-to-ground --node /Boulder01 [--align-normal] [--sink 0.08] [--apply]` | `ReadOnly`（`--apply` 需 `Dev`） | 多点射线精确贴地；若节点引用 M0 扫描资产，自动继承 `recommended_sink_m` 中值、`footprint_radius_m` 与 `max_slope_deg`；`--apply` 写回 Transform 并入 Undo 栈 |

```powershell
# 射线核查山坡高程与法线
python .\tools\agent\aurora_cli.py physics raycast --session outdoor --origin 20,15,150 --dir 0,0,-1 --max-dist 300 --layers terrain

# 球体扫掠检查通道是否被岩石遮挡
python .\tools\agent\aurora_cli.py physics sweep --session outdoor --shape sphere --radius 0.35 --from 0,0,1.2 --to 12,12,1.2 --layers terrain,static

# 先试算再贴地放置扫描巨石（带法线对齐与防过期保护）
python .\tools\agent\aurora_cli.py physics drop-to-ground --session outdoor --node /Boulder01 --align-normal
python .\tools\agent\aurora_cli.py physics drop-to-ground --session outdoor --node /Boulder01 --align-normal --apply --expected-revision <rev>
```

## 5. 场景模板简写与诊断视图

- **模板简写（`scene_templates.py`）**：声明式场景节点支持 `"terrain": "nordic_hills"` / `"terrain": { ... }` 展开为 `Terrain` 组件，以及 `"collider": false` / `"collider": "capsule"` / `"collider": { ... }` 展开为 `Collider` 组件。
- **地形诊断视图（`PostProcess.visualization_mode`）**：
  - `lit`：完整 PBR 渲染；
  - `slope`（`WalkableSlope`）：绿色可通行缓坡、黄色临界过渡、红色不可通行陡坡（`> max_slope_deg`）；
  - `terrain-lod`（`TerrainLod`）：按四叉树 CDLOD 级别着色，直观检查细分与剔除。
- **帧统计核查**：`render stats --detail full` 返回 `terrain.visible_patches`、`terrain.triangles`、`terrain.vram_bytes`、`terrain.uncompressed_equivalent_bytes` 与 `terrain.build_state`。
