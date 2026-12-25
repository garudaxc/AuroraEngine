# Skill: 程序化建模与程序化纹理联动（MeshGen + TextureGen）

面向 Agent 的声明式 JSON DAG 程序化建模指南。使用有限的正交元语（`sdf2d`、`height2d`、`sdf3d`、`mesh`）灵活组合复杂几何体，并与 `TextureGen`（含 `NormalFromHeight`）深度联动输出多材质 PBR 模型、GPU 实例化场景及标准 `.glb` 资产。

## 1. 推荐工作流

1. **自省能力与配方**：
   - `python .\tools\agent\aurora_cli.py mesh schema --session <s>`（加 `--detail full` 查参数签名）
   - `python .\tools\agent\aurora_cli.py texture list-recipes --session <s>`
2. **离线校验与尺寸试算**（无副作用，返回精确 `bounds`、`vertex_count`、`triangle_count`、`material_slots`、`eval_ms`）：
   - `python .\tools\agent\aurora_cli.py mesh validate --session <s> --file my_arch.meshgraph.json`
3. **注册并搭景**（两种方式任选）：
   - 独立命令：`mesh define` + `scene spawn` / `scene batch`
   - 声明式场景文档：在顶层写入 `"materials"` / `"meshes"` 块，节点用 `"mesh"` / `"mesh_params"` / `"material"` 简写，通过 `scene expand` 离线检查后用 `scene batch --settle-frames 6 --capture <PNG> --check-errors` 一次提交（整批原子回滚、单次撤销）。
4. **导出沉淀为标准 `.glb`**：
   - `python .\tools\agent\aurora_cli.py mesh export --session <s> --asset stone_gate --path out/stone_gate.glb --bake-textures`
   - 导出执行 Aurora `(x, y, z)` → glTF `(x, z, -y)` 逆变换与 UV V 翻转，可用 `scene load-model` 无损往返加载。

## 2. 4 值流元语速查

| 端口类型 | 核心算子 | 典型用途 |
| --- | --- | --- |
| `sdf2d` | `circle_2d`, `box_2d`, `ellipse_2d`, `ring_2d`, `regular_polygon_2d`, `star_2d`, `capsule_2d`, `arc_2d`, `polygon_2d`; 布尔 `union_2d`/`subtract_2d`/`intersect_2d`/`smooth_*_2d`; 修饰 `transform_2d`, `mirror_2d`, `repeat_2d`, `polar_repeat_2d`, `round_2d`, `onion_2d` | 任意复杂拱窗截面、齿轮/花纹、柱身凹槽、雕花镂空。 |
| `height2d` | `noise_height`, `fbm_height`, `ridged_height`, `voronoi_height`, `ramp_height`, `radial_height`, `sdf2d_height`; 修饰 `warp_height`, `terrace_height`, `clamp_height`, `remap_height`, `blend_height` | 自然地形、石阶梯田、浮雕纹样、屋瓦。 |
| `sdf3d` | 基础体 `sphere`, `box`, `cylinder`, `cone`, `capped_cone`, `torus`, `capsule`, `ellipsoid`, `plane`; **升维** `extrude_2d`, `lathe_2d`, `sweep_2d` (RMF 无扭转扫掠), `loft_2d`, `heightfield_3d`; 布尔 `union`/`subtract`/`intersect`/`smooth_*`; 变形 `transform`, `round`, `shell`, `mirror`, `repeat`, `polar_repeat`, `bend`, `twist`, `taper`, `displace` (`fbm`/`ridged`/`voronoi`/`gyroid`); 材质 `material` | 复合建筑构件、奇石雕刻、洞穴挖孔、弯曲扶手、旋转花瓶/灯笼、多材质分区。 |
| `mesh` | 提取 `sdf_to_mesh`（窄带 8×8×8 分块 QEF Dual Contouring，硬棱锐利 + 有机平滑）, `contour_extrude`（Marching Squares + Earcut 孔洞盖板 + 倒角）, `contour_lathe`, `heightfield_to_mesh`（含可选封底裙边）; 修饰 `mesh_merge`, `mesh_transform`（支持 `pivot: "bottom"|"center"|"top"`）, `mesh_array`, `mesh_scatter`, `mesh_smooth` (Taubin), `uv_map` (`triplanar_box`/`planar`/`cylindrical`/`spherical`/`uv_transform`), `assign_material`, `compute_normals` | 跨通道组合、表面撒点、精确 UV 映射、硬边法线劈裂与贴地对齐。 |

## 3. 与 TextureGen 多通道 PBR 联动

### 一体化共享高度图（推荐）
在 `shared_graph` 中共享噪声/砖块节点，分别导出 `base_color`、`height`（自动串联 `NormalFromHeight` 输出 `RGBA16F` 有符号切线空间法线，与 `forward-pbr` 符号严格匹配）、`roughness`、`metallic`、`ao`、`emissive`：

```json
{
  "stone_brick": {
    "shared_graph": {
      "recipe": "bricks",
      "resolution": 512,
      "seed": 42,
      "tileable": true,
      "normal_strength": 3.0,
      "outputs": {
        "base_color": "walls",
        "height": "dirt",
        "roughness": "clay"
      }
    }
  }
}
```

### 给普通基础原语挂载程序化纹理
节点保留 `"primitive": "box"` 同时设置 `"material": "<已定义的材质名>"`（`scene_templates.py` 会在指定 `"material"` 且无显式纯色覆盖时关闭 `override_material`），即可直接渲染完整 PBR 纹理。

## 4. 默认安全预算与排错建议

- 单图节点上限 `256`；`sdf_to_mesh` 分辨率上限 `128`（常规构件建议 `32~56`，细节雕件 `64~80`）；活跃体素上限 `500,000`。
- 单模型输出上限 `250,000` 顶点 / `500,000` 三角形；`heightfield_to_mesh` 单轴上限 `512`；`mesh_array`/`mesh_scatter` 上限 `4,096`（万级分布请改用 `InstanceComponent` GPU 实例化）。
- 若 `sdf_to_mesh` 报 `cannot infer bounds for unbounded SDF`：请显式给出 `bounds: {"min": [...], "max": [...]}`（含 `plane` 时常见）。
- 若 `displace` / `heightfield_3d` 出现细微空洞：适当降低 `step_scale`（如 `0.5`）或增大 `resolution`。
- 若模型无贴图仅显示纯色：先执行 `render capabilities` 检查 `procedural_textures`，确认运行目录下存在对应后端的 `texturegen.shaderpack` 或 `texturegen.vulkan.shaderpack`。
- 完整综合示例见 [procedural_arch_courtyard.json](../../../tools/agent/examples/procedural_arch_courtyard.json)。
