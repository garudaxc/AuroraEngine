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

### 3.1 在山谷中检查道路、河流、山脉和侵蚀

[山谷示例](../../../dev/data/sample/character/demos/terrain-valley.json) 的 `nodes[0].components.Terrain` 是完整配方。场景覆盖 512 m × 512 m，高度与权重各为 1024²，4 m 路面约占 8 个高度网格。以下命令从仓库根目录执行。

```powershell
python -B tools/agent/aurora_cli.py session start --name valley --exe Binaries/Character-vk-release/CharacterSample.exe --renderer vulkan --headless --extra-args --demo terrain-valley
python -B tools/agent/aurora_cli.py terrain flush --session valley
python -B tools/agent/aurora_cli.py terrain summary --session valley --node /Terrain
# 顺序为路面、河床、支流汇入口。以负数开头的参数用等号传递。
python -B tools/agent/aurora_cli.py terrain sample --session valley --points="-41,-83;13,-8;21,30" --masks road,riverbed,riverbank,flow,channel,divide,erosion,deposition,vegetation_exclusion
# 只切换地貌算法。改回 watershed 可恢复新版。
python -B tools/agent/aurora_cli.py terrain set-recipe --session valley --node /Terrain --landform-mode classic
python -B tools/agent/aurora_cli.py terrain flush --session valley
```

- `landform_mode` 默认为 `watershed`，显式指定 `classic` 可对照旧算法。没有地貌特征且未启用独立侵蚀时不执行流域处理。山谷的 `channel` 和 `divide` 两张遮罩分别反映流域阶段的沟谷强度和分水岭，记录主河精刻、筑路前的地貌。CharacterSample 的 Alpine valley 菜单可切换 Watershed 和 Classic，并保留当前预设机位。菜单切换会重载场景，保留临时编辑时请用上面的配方命令。
- 运行 `python -B tools/agent/compare_terrain_valley.py --character-sample Binaries/Character-vk-debug/CharacterSample.exe --renderer vulkan --out-dir tools/out/valley_compare` 可在独立进程中采集两组四机位实帧。工具用 512² 个世界坐标采样最终高度，按场景太阳方向计算无材质地形明暗图，不包含投影。输出含两份 little-endian float32 高度、PNG 和 `report.json`。比较坡度和岩石权重时两种模式都使用旧版选出的同一组山地点。
- 摘要中的 `feature_count` 计配方条目，`path_count` 计已生成的道路和河道，支流单独计数。`mask_names` 列出已生成遮罩，`timings_ms` 记录 CPU 生成阶段耗时。异步改动后先执行 `terrain flush`。
- `terrain summary --session valley --node /Terrain --detail full` 返回原始 `features`、`erosion` 和 `paths`。每条路径的 `feature_index` 指向配方下标，`points` 是世界 XYZ 中心线，道路 Z 表示路基标高，河流 Z 表示水面参考高程。自然河流的 `section_scales`、`depth_scales` 分别乘以路径的 `width`、`depth` 得到当地参考宽深。普通自动河流沿用同一组 `section_scales` 缩放宽深。河床实际高度由 `terrain sample` 读取，场景只雕刻河槽。超出回复预算会省略后续完整路径，检查 `paths_truncated` 和顶层 `omitted`。
- `terrain sample` 每次最多 4096 个点。传入 `--masks` 才会返回每点的 `masks`，名称可选 `mountain`、`ridge`、`channel`、`divide`、`road`、`road_shoulder`、`riverbed`、`riverbank`、`flow`、`erosion`、`deposition`、`vegetation_exclusion`。每个值独立落在 0..1，未生成的遮罩或地形外点返回 0。未知名称报错。`flow` 是天然地形汇水强度，可通过水力侵蚀或自动河网生成。植被布置可查询 `vegetation_exclusion`。
- `splat_weights` 是四层材质的归一化 CPU 权重，默认层 0..3 依次为草地、泥土、砂砾、岩石。引擎在绘制时还会执行高度混合。道路和河床都能使用砂砾，用独立遮罩区分二者。追加 `splat_ops` 可以覆盖自动配色，遮罩保持原值。

### 3.2 编辑配方

所有 XY 均为世界坐标，距离单位为米。每条特征有 `type`、可选 `seed_offset`、全宽 `width`。提供 `points_xy` 时默认为 `mode: "manual"`，至少两个点，相邻点须不同。省略控制点时默认 `mode: "auto"`。每个 Terrain 最多 128 条特征，每条最多 4096 个控制点。

| type | 常用参数及默认值 | 编辑要点 |
| --- | --- | --- |
| `mountain_range` | `width=120`、`height=60`、`branches=6`、`layer=3` | `left_slope`、`right_slope` 为沿主脊方向两侧的剖面指数，范围 0.25..4，默认 1。支脊数 0..32。 |
| `river` | `profile="uniform"`、`width=8`、`depth=2`、`falloff=6`、`bed_layer=2`、`bank_layer=1` | 手动按上游到下游给点，先写主河，再让支流终点落到主河。自动模式可指定源头 `start_xy`、汇水面积阈值 `threshold_area`（m²，0 自动）和支流数量上限 `branches`（默认 2）。 |
| `road` | `width=4`、`shoulder=1`、`falloff=6`、`max_slope_deg=12`、`layer=2` | 自动模式可成对给出 `start_xy`、`end_xy`。端点应在地形内且离河槽足够远。跨河受阻时移动端点到同岸。 |

通过 `terrain sculpt --op road`、`--op river`、`--op mountain_range` 追加单条特征。需要替换整个特征数组或设置侵蚀时使用 `terrain set-recipe --file` 或 SDK。只更新提交的顶层字段，`features: []` 清空特征，`erosion: {}` 关闭新增侵蚀阶段，原 `height_ops` 中的 `thermal_erosion` 仍有效。建议从可编辑的 RGBA8 权重图或程序化基底开始，外部 BC7 KTX2 不能直接在 CPU 上叠画。

从仓库根目录用 Python 连接上面的 dev 会话。下面先读取当前版本，再把两侧山坡、水系和道路一次性应用到平坦基底。

```python
import sys
sys.path.insert(0, "tools/agent")
import agent_sessions

c = agent_sessions.connect("valley")
revision = c.status()["revision"]
recipe = {
    "preset": "flat", "height_ops": [], "splat_ops": [],
    "features": [
        {"type": "mountain_range", "points_xy": [[-190, -180], [-170, 0], [-190, 160]]},
        {"type": "mountain_range", "points_xy": [[170, 180], [180, 0], [150, -180]]},
        {"type": "river", "points_xy": [[32, 220], [16, 0], [42, -256]], "depth": 2},
        {"type": "road", "start_xy": [-52, -140], "end_xy": [-60, 90], "width": 5}
    ],
    "erosion": {
        "hydraulic": {"iterations": 8, "strength": 0.3, "deposition": 0.45},
        "thermal": {"iterations": 4, "strength": 0.3, "talus_angle_deg": 38},
        "rock_layer": 3, "sediment_layer": 2
    }
}
c.terrain_set_recipe(recipe, node="/Terrain", sync=True, expected_revision=revision)
print(c.terrain_sample([[16, 0]], masks=["riverbed", "erosion", "deposition"])["result"])
c.scene_undo()
```

`hydraulic` 和 `thermal` 子对象存在即启用，设置 `enabled: false` 可单独停用。示例列出默认数值。两种侵蚀各支持 1..64 轮，水力 `strength` 和 `deposition` 范围 0..1，热侵蚀 `strength` 范围 0..0.5。同步构建失败时旧场景保留，异步构建错误由 `terrain flush` 报告。收到 `stale_revision` 时重新查询版本，核对配方再编辑。

复现山谷的河岸过渡时，给干流和支流都指定 `profile: "natural"`，在侵蚀前形成宽谷，侵蚀后按两岸地形和弯曲方向调整河槽。`riverbed`、`riverbank` 仍可用于空间查询，查看实际材质请读取 `splat_weights`。水力侵蚀的 `routing` 默认 `"d8"`，山谷选择 `"mfd"` 让水和泥沙向多个下游格分散。两项可以分别启用。

```powershell
python -B tools/agent/aurora_cli.py session stop valley
python -B tools/agent/aurora_cli.py verify --suite demo --scenario terrain-valley --renderer vulkan --character-sample Binaries/Character-vk-release/CharacterSample.exe --out-dir tools/out/valley-vk
```

专项检查纵坡、河道剖面、Jolt 射线和角色沿路行进，并输出实景、侵蚀开关对照及 `map-*.png`。这些 PNG 是按世界坐标采样的 256² 缩略图。设置 `AURORA_VALLEY_PREVIEWS=0` 可跳过缩略图。DX11 专项同步替换 `--renderer`、可执行文件和输出目录。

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
