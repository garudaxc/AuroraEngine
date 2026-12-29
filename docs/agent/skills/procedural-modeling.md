# Skill: 程序化建模与程序化纹理联动（MeshGen + TextureGen）

在 CharacterSample 中生成地形、石块、植被或程序化材质时，先查询当前进程的 MeshGen 和 TextureGen 能力。使用 JSON 图描述几何和材质，用 Python SDK 或 CLI 编排、抽样、检查并提交。需要独立操作的对象用场景节点，大量相同原型贴地摆放用实例。

需要参数化装配、可动门、碰撞代理与多档 LOD 时，参考 [P1 运行步骤](../../architecture/p1-procedural-prefabs.md) 和 [工业箱体](../../../tools/agent/examples/p1_cargo.json)。用 `prefab schema` 查支持项，加载后用 `prefab inspect --node /Cargo` 检查分组、各档三角形和铰链。编辑根节点用 `scene batch` 的 `set_prefab_params`，独立操作批次内的单件先用 `extract_prefab`。

嵌套示例见[双门柜](../../../tools/agent/examples/p1_double_bay.json)。用 `prefab dependents --kind mesh --asset grip` 反查把手影响范围。用 `prefab inspect --node /Cabinet --detail full` 读取各组零件路径、锚点与上次编译的缓存统计。对父节点执行 `set_prefab_params` 并传入 `"angles":{"left/door":-75}` 可以单独打开左门。连续的 `define_prefab` 可互相引用，父子配方不能形成环。

[叉形支架](../../../tools/agent/examples/p1_surface.json) 演示封闭网格的 `mesh_bevel`、`mesh_curvature_mask`、`mesh_occlusion_mask` 和逐档自动减面。严格倒角失败时先查报错的图节点和边，允许统一缩窄时才开启 `clamp_width`。用 `mesh validate` 读取实际宽度、遮罩范围和减面统计。独立网格用 `mesh_simplify`，装配远景档用 `simplify_ratio` 和 `simplify_error`。详见 [P1 表面处理](../../architecture/p1-procedural-prefabs.md#表面处理与自动减面)。

[局部细分示例](../../../tools/agent/examples/p1_refine.json) 中用 `mesh_refine` 选择棱角附近的区域，再用 `mesh_retriangulate` 改善细长面，最后显式重算曲率、遮蔽。对比 `refine` 和 `optimize` 时加 `--min-angle-deg 10`。默认只翻边，需要移动顶点时设置局部单位的 `max_displacement`。减面用 `min_angle_deg` 和 `max_edge` 限制新面，装配 LOD 对应 `simplify_min_angle_deg` 和 `simplify_max_edge`。质量优先，检查 `simplify.target` 与 `output` 的差值和 `retained_slots`。用 `mesh diagnose --file <图> --graph-node wear --require-closed --intersections` 只读检查，先看 `passed`、`complete` 和 `issues`，需要定位再加 `--detail full`。检查最终网格加 `--finalized`，检查已编译装配用 `--node /Bracket --group body --lod 1`。用 `mesh preview --mode quality` 看可见面的问题分布。参见 [P1 诊断和细分](../../architecture/p1-procedural-prefabs.md#几何质量诊断和局部细分)。

## 1. 从山坡图到实例的最短流程

以下 PowerShell 命令在仓库根目录运行，使用已构建的 Vulkan Release 和 [nordic_slope.json](../../../tools/agent/examples/nordic_slope.json)。示例在独立的无窗口进程中执行，想手动操作相机和控制台时去掉 `--headless`，交付前按[运行时指南](runtime-inspect-and-play.md)检查输入和暂停状态。

### 查询、校验与预览

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$graph = '.\tools\agent\examples\nordic_slope.json'
$out = (New-Item -ItemType Directory -Force .\tools\out\nordic).FullName
python $cli session start --name nordic --app CharacterSample --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }

python $cli mesh schema --session nordic
python $cli mesh schema --session nordic --op heightfield_to_mesh
python $cli texture schema --session nordic --op FBM
python $cli texture schema --session nordic --recipe rock
python $cli texture validate --session nordic --recipe rock --graph-node stone
python $cli texture preview --session nordic --recipe rock --graph-node stone --tileable --seed 57 --resolution 128 --uv '[[0.25,0.5]]' --path "$out\stone.png"
python $cli mesh validate --session nordic --file $graph
if ($LASTEXITCODE -ne 0) { throw 'Check MeshGraph and material bindings' }
python $cli mesh sample-field --session nordic --file $graph --graph-node height --points '[[0,0],[1,2]]'
python $cli mesh preview --session nordic --file $graph --graph-node height --mode value --path "$out\height.png"
python $cli mesh preview --session nordic --file $graph --graph-node surface --mode wireframe --path "$out\surface.png"
```

- `mesh schema` 默认按输出类型列出算子和预算。`--op` 查询单个算子的 `fields`、`ref_type`、`example`，依赖示例在 `example_nodes`。`--detail full` 列出全部签名。区分算子名、图内节点名和场景节点路径，例如 `heightfield_to_mesh`、`surface`、`/Hill`。
- `--file` 在客户端读取 UTF-8 JSON，支持 BOM 和 `--file -` 标准输入。`--json` 接受相同内容。可传裸图、`mesh_graph` + `materials` 包装或完整参数对象。显式命令行选项覆盖同名参数。SDK 的 `mesh_validate(file=...)` 和 `mesh_define(file=...)` 由引擎打开路径，客户端本地文件可先读成字典。预览和 GLB 的 `--path` 写入引擎所在机器，推荐绝对路径。
- `mesh validate` 连接运行中的引擎，在 CPU 校验图和材质，默认试算 `bounds`、`vertex_count`、`triangle_count`、`material_slots` 和 `eval_ms`。只校验用 `--no-evaluate`。验证已有资产用 `--asset`，参数覆盖用 `{"params":{"gain":1.6}}`。校验结果不能证明最终贴图、光照或可见性。
- `mesh sample-field`、`sample-surface`、`preview` 和 `scatter-instances` 的源在 `mesh_graph`、`--asset` 和 `--node` 中三选一。`--graph-node` 默认取图输出。场景节点支持路径或正整数 ID，先读节点的 `procedural_params` 再应用本次 `params`。基础原语和 `gltf_static` 节点可直接作为三角面源，此时不传 `graph_node` 和 `params`。
- `mesh scatter-instances` 默认存显式落点。加 `--persist-rule` 可保存具名或内联网格图、原语的散布规则和本次变换。重载时按保存的参数与种子重建，外部文件网格仍使用显式落点。可选 `--overrides '{"remove":[0],"replace":[{"index":1,"color_tint":[1,0,0]}],"add":[{"position":[1,2,3]}]}'`，编号从零开始，指向删除前的成功落点，位置和旋转采用目标局部空间。改变规则时重新检查编号。

### 注册、采样并贴地散布

```powershell
python $cli mesh define --session nordic --name ridge --file $graph
if ($LASTEXITCODE -ne 0) { throw 'Check mesh.define' }
'{"ops":[{"op":"create_node","name":"Hill","mesh":"ridge","position":[0,5.5,-0.2]},{"op":"create_node","name":"Rocks","primitive":"sphere","size":[0.28,0.22,0.2],"base_color":[0.42,0.46,0.48,1]}]}' |
  python $cli scene batch --session nordic --file - --settle-frames 3 --check-errors
if ($LASTEXITCODE -ne 0) { throw 'Check the batch response before retrying' }

python $cli mesh sample-surface --session nordic --node /Hill --space world --points '[[0,5.5],[1,2],[100,100]]'
$state = python $cli status --session nordic | ConvertFrom-Json
'{"max_slope_deg":55,"min_distance":0.35,"scale_range":[0.8,1.2],"align_normal":true}' |
  python $cli mesh scatter-instances --session nordic --node /Hill --target-node /Rocks --count 32 --seed 7 --expected-revision $state.revision --file -
if ($LASTEXITCODE -ne 0) { throw 'Check placement and revision' }
python $cli instance query --session nordic --node /Rocks --offset 0 --limit 5
python $cli render refresh --session nordic
python $cli render material-status --session nordic --warnings-only
python $cli screenshot --session nordic --output "$out\scene.png"
python $cli logs --session nordic --min-severity error
python $cli mesh export --session nordic --node /Hill --path "$out\hill.glb" --bake-textures
python $cli session stop nordic
```

本例保留应用的相机和灯光。若要确认画面覆盖范围，先查 `camera screen-bounds` 和 `render visibility`，再按[场景诊断指南](scene-diagnostics.md)调整视角。`mesh export` 只导出指定程序化资产或节点，检查返回的 `textures_baked`。整场景含实例另用 `scene save`。借用已有会话时，跳过启动和关闭命令。

### 选择采样与散布方式

| 需求 | 命令与结果 |
| --- | --- |
| 查询连续高度、距离或法线 | `mesh sample-field` 对 `height2d` 和 `sdf2d` 传 XY，`sdf3d` 传 XYZ。`value` 是原始场值。高度场可用 `base_z`、`scale_z` 计算实际高度，本例 `surface` 将 `height` 乘以 `gain=1.3`。世界空间的二维场要求节点保持直立，世界 SDF 距离要求均匀缩放。 |
| 贴合实际三角面 | `mesh sample-surface` 从上向下投影 XY，取最高命中面。按输入顺序检查 `samples[].hit`，再读 `position`、`height`、`normal`、`slope_deg`、`triangle`、`uv` 和 `material`，按需读取 `masks`。无命中时不能把高度当成零。两种采样每次 1–4096 点，默认 `local`，已变换的节点用 `--space world`。 |
| 查看中间结果 | `mesh preview` 在 CPU 生成局部空间的 PNG，不添加节点或移动相机。分辨率 8–512，默认 256。`shaded`、`normal`、`value` 通用，`wireframe`、`uv` 仅用于网格。已有遮罩可用 `axis`、`convex`、`concave`、`occlusion` 预览。`sdf3d` 可传 `--axis z --slice 0`。二维预览范围可传 `{"bounds":{"min":[-6,-5],"max":[6,5]}}`。 |
| 复用大量同一原型 | `mesh scatter-instances` 从源网格的世界空间表面取样，将结果转换为目标节点局部变换。目标须是另一个未锁定、世界缩放均匀且无剪切的 Model 节点，支持 `primitive`、`gltf_static`、`procedural`。一次写入会替换目标的实例记录，支持 `scene undo`。 |
| 检查散布密度 | `count` 范围 1–100000。可选 `seed`、`min_distance`、`max_slope_deg`、`align_normal`、`offset_along_normal`、`yaw_range_deg` 和 `scale_range`。检查 `requested`、`placed`、`rejected` 和拒绝原因，约束过严可能只放下一部分。`instance query` 只读，返回局部实例，默认 32 条，单页最多 256 条，用 `next_offset` 继续。 |

只读会话可查询、校验和采样。预览写文件、资产导出和场景编辑需要 `dev`。需要多个独立可编辑的物件或单批注册材质、网格并创建节点时，参见[组合模板](scene-templates.md)。

## 2. 4 值流元语速查

| 端口类型 | 核心算子 | 典型用途 |
| --- | --- | --- |
| `sdf2d` | `circle_2d`, `box_2d`, `ellipse_2d`, `ring_2d`, `regular_polygon_2d`, `star_2d`, `capsule_2d`, `arc_2d`, `polygon_2d`; 布尔 `union_2d`/`subtract_2d`/`intersect_2d`/`smooth_*_2d`; 修饰 `transform_2d`, `mirror_2d`, `repeat_2d`, `polar_repeat_2d`, `round_2d`, `onion_2d` | 任意复杂拱窗截面、齿轮/花纹、柱身凹槽、雕花镂空。 |
| `height2d` | `noise_height`, `fbm_height`, `ridged_height`, `voronoi_height`, `ramp_height`, `radial_height`, `sdf2d_height`; 修饰 `warp_height`, `terrace_height`, `clamp_height`, `remap_height`, `blend_height` | 自然地形、石阶梯田、浮雕纹样、屋瓦。 |
| `sdf3d` | 基础体 `sphere`, `box`, `cylinder`, `cone`, `capped_cone`, `torus`, `capsule`, `ellipsoid`, `plane`; **升维** `extrude_2d`, `lathe_2d`, `sweep_2d` (RMF 无扭转扫掠), `loft_2d`, `heightfield_3d`; 布尔 `union`/`subtract`/`intersect`/`smooth_*`; 变形 `transform`, `round`, `shell`, `mirror`, `repeat`, `polar_repeat`, `bend`, `twist`, `taper`, `displace` (`fbm`/`ridged`/`voronoi`/`gyroid`); 材质 `material` | 复合建筑构件、奇石雕刻、洞穴挖孔、弯曲扶手、旋转花瓶/灯笼、多材质分区。 |
| `mesh` | 提取 `sdf_to_mesh`（窄带 8×8×8 分块 QEF Dual Contouring，硬棱锐利 + 有机平滑）, `contour_extrude`（Marching Squares + Earcut 孔洞盖板 + 倒角）, `contour_lathe`, `heightfield_to_mesh`（含可选封底裙边）; 修饰 `mesh_merge`, `mesh_transform`（支持 `pivot: "bottom"|"center"|"top"`）, `mesh_array`, `mesh_scatter`, `mesh_smooth` (Taubin), `uv_map` (`triplanar_box`/`planar`/`cylindrical`/`spherical`/`uv_transform`), `assign_material`, `compute_normals` | 跨通道组合、表面撒点、精确 UV 映射、硬边法线劈裂与贴地对齐。 |

## 3. 与 TextureGen 多通道 PBR 联动

`texture list-recipes` 列出内置配方。`texture schema --recipe rock` 可查看实际节点名和依赖。用 `texture validate --recipe rock --graph-node stone` 校验某条分支，检查 `required_inputs`、`missing_inputs` 和 `dispatches`。`texture preview` 通过应用的 GPU 回调生成 PNG、采样 UV 或同时进行。预览要与实际材质使用相同的 `seed`、`tileable` 和分辨率。

- `texture validate` 接受 `--recipe`、裸图、`{"graph":...}`、单份材质定义或 `{"materials":{"槽名":...}}`。仅图和配方可传 `--graph-node`。图校验默认平铺，`--non-tileable` 可关闭。
- `texture preview` 选择图或配方，至少传 `--path` 或 `--uv` 之一。默认 256×256、种子 42、关闭平铺。`--resolution` 指定边长，JSON 的 `width` 和 `height` 可分别覆盖，单轴 1–2048。`uv` 为 1–64 对 [0,1] 坐标。JSON 的 `channel` 可选 `auto`、`rgba`、`rgb` 或 `r/g/b/a`，`measure_gpu` 可请求 GPU 计时。
- `shared_graph` 以相同的图定义选择各通道输出。`height` 自动接入 `NormalFromHeight`，输出 `RGBA16F` 有符号切线空间法线。已有法线图时改用 `normal`。其余通道包括 `base_color`、`roughness`、`metallic`、`ao`、`emissive` 和 `opacity`。用 `texture validate` 检查各通道的总调度次数。

将下面的**单份材质**保存为 `stone.json`。在已启动的会话中先用 `texture validate --file stone.json` 检查，再用 `mesh define --name stone --kind material --file stone.json` 注册，两条命令都需带 `--session <会话名>`。在场景文档中也可将这份定义放到 `materials.stone`。

```json
{
  "shared_graph": {
    "recipe": "rock",
    "resolution": 128,
    "seed": 57,
    "tileable": true,
    "normal_strength": 3.0,
    "outputs": {
      "base_color": "surface",
      "height": "stone",
      "roughness": "noise"
    }
  }
}
```

基础原语配合 `"material":"stone"` 可以使用程序化纹理。CLI/SDK 在原语没有显式纯色覆盖时将 `override_material` 设为 `false`。若已有手工覆盖，请检查 `components.Model.override_material` 和纹理绑定。更多纹理约束见 [TextureGen 指南](assets-and-texturegen.md)。

## 4. 默认安全预算与排错建议

- 单图节点上限 `256`；`sdf_to_mesh` 分辨率上限 `128`（常规构件建议 `32~56`，细节雕件 `64~80`）；活跃体素上限 `500,000`。
- 单模型输出上限 `250,000` 顶点 / `500,000` 三角形；`heightfield_to_mesh` 单轴上限 `512`；`mesh_array`/`mesh_scatter` 上限 `4,096`（万级分布请改用 `InstanceComponent` GPU 实例化）。
- 若 `sdf_to_mesh` 报 `cannot infer bounds for unbounded SDF`：请显式给出 `bounds: {"min": [...], "max": [...]}`（含 `plane` 时常见）。
- 若 `displace` / `heightfield_3d` 出现细微空洞：适当降低 `step_scale`（如 `0.5`）或增大 `resolution`。
- 若模型无贴图仅显示纯色：先执行 `render capabilities` 检查 `procedural_textures`，确认运行目录下存在对应后端的 `texturegen.shaderpack` 或 `texturegen.vulkan.shaderpack`。
- 完整综合示例见 [procedural_arch_courtyard.json](../../../tools/agent/examples/procedural_arch_courtyard.json)。
