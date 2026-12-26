# 场景空间加速、LODGroup 与 GPU Driven Hi-Z 剔除指南

本指南说明如何在 `AuroraEngine` 中配置与诊断增量动态 BVH（`SceneSpatialIndex`）、多 LOD 策略（`LODGroupComponent`）以及 DX11 / Vulkan 双后端同构的百万级 GPU Driven 剔除管线（同帧 Depth Pre-pass + 保守 Hi-Z 金字塔 + Morton 3D 空间分簇 Compute Culling + `DrawIndexedInstancedIndirect`）。

---

## 1. 动态空间索引与空间查询

- `Scene` 内部维护懒刷新动态 BVH（`SceneSpatialIndex`），任何节点变换、显隐切换、模型/地形/实例变更仅 O(1) 标脏，查询或每帧渲染提取前自动批量同步。
- `scene.overlaps` 已底层切换至 BVH 加速（$O(N \log N + K)$），协议完全向后兼容。
- 新增 `scene.query_spatial`（`ReadOnly` 权限），支持四种 3D 查询形状：

```powershell
# AABB 范围查询
python .\tools\agent\aurora_cli.py scene query-spatial --session outdoor --json "{\"shape\":\"aabb\",\"min\":[-50,-50,-10],\"max\":[50,50,40]}"

# 球体范围查询（仅计数）
python .\tools\agent\aurora_cli.py scene query-spatial --session outdoor --json "{\"shape\":\"sphere\",\"center\":[0,20,5],\"radius\":30}" --count-only

# 射线与主相机视锥查询
python .\tools\agent\aurora_cli.py scene query-spatial --session outdoor --json "{\"shape\":\"ray\",\"origin\":[0,-10,5],\"direction\":[0,1,0],\"max_distance\":200}"
python .\tools\agent\aurora_cli.py scene query-spatial --session outdoor --json "{\"shape\":\"frustum\"}" --detail full
```

---

## 2. `LODGroup` 组件与百万级实例化配置

- 单个 `InstanceComponent` 实例上限已提升至 `1,000,000`；跨节点共享同原型与材质的静态模型（`>= 2` 个）以及全部 `InstanceComponent` 节点会自动合批进入 `GpuDrivenScene`，并按 30-bit 等比例 Morton 码聚类为 64 实例/簇。
- 在场景模板或 `scene batch` 中可使用 `lod_group` 简写配置逐节点 LOD 偏移、硬剔除距离、最小屏幕占比和遮挡角色（`Auto` / `ForceOccluder` / `NeverOccluder`）：

```json
{
  "op": "create_node",
  "name": "RidgeBoulders",
  "asset": "nordic_boulder_01",
  "lod_group": {
    "lod_bias": 1.2,
    "cull_distance_m": 400.0,
    "min_screen_size": 0.004,
    "forced_lod": -1,
    "occluder_role": "ForceOccluder"
  }
}
```

- 完整 10 万级山地遮挡范例见 [nordic_boulder_field.json](../../../tools/agent/examples/nordic_boulder_field.json)，可先用 `scene expand` 离线校验再用 `scene batch` 载入。

---

## 3. GPU Driven 剔除诊断与可视化排查

### 3.1 关键 CVar 调试开关

| CVar | 默认值 | 说明 |
| :--- | :---: | :--- |
| `r.GpuDriven.Enabled` | `true` | 总开关；关闭后立即回退 CPU 实例路径，便于 A/B 对比画质与性能 |
| `r.GpuDriven.HiZEnabled` | `true` | 开关同帧保守 Hi-Z 遮挡剔除（可一键量化山体/墙体遮挡收益） |
| `r.GpuDriven.FreezeCulling` | `false` | 冻结当前视锥与 Hi-Z 剔除结果，移动相机从侧面直观检查剔除范围与空洞 |
| `r.GpuDriven.LodBias` | `1.0` | 全局 LOD 屏幕占比乘子（`>1` 在更远处维持更高精度） |
| `r.GpuDriven.OccluderInstances` | `true` | 是否在 Depth Pre-pass 写入标记为遮挡物的大实例簇 |
| `r.GpuDriven.OccluderMinRadius` | `2.5` | `Auto` 模式下自动进入 Depth Pre-pass 的最小世界包围球半径（米） |
| `r.GpuDriven.ReadbackMode` | `"auto"` | `auto`（交互态 2 帧环形异步零阻塞，Headless/`render.refresh` 同帧同步精确）、`sync`、`async` |

### 3.2 CLI 诊断与深度图导出

```powershell
# 1. 检查硬件能力（gpu_driven_culling / hiz_occlusion_culling / draw_indirect / max_instances_per_node）
python .\tools\agent\aurora_cli.py render capabilities --session outdoor

# 2. 刷新确定性诊断快照并查看 GPU 剔除账单（默认 summary，--detail full 分页返回每批次 LOD 分布）
python .\tools\agent\aurora_cli.py render refresh --session outdoor
python .\tools\agent\aurora_cli.py render culling --session outdoor --detail full

# 3. 导出 Depth Pre-pass 深度图或任意 Hi-Z Mip 级供视觉核验
python .\tools\agent\aurora_cli.py rhi export-target --session outdoor --attachment scene_depth --output .\tools\out\scene_depth.png
python .\tools\agent\aurora_cli.py rhi export-target --session outdoor --attachment hiz_mip0 --output .\tools\out\hiz_mip0.png

# 4. 切换至 LOD 热力图模式（LOD0 绿 / LOD1 蓝 / LOD2 黄 / LOD3 橙红）
python .\tools\agent\aurora_cli.py scene set --session outdoor --node /PostProcess --json "{\"components\":{\"PostProcess\":{\"visualization_mode\":\"lod-heatmap\"}}}"
```

---

## 4. 常见排障要点

- **`readback_exact: false`**：交互模式下默认 2 帧环形异步回读（避免 GPU Stall）。调用一次 `render refresh` 或将 `r.GpuDriven.ReadbackMode` 设为 `"sync"` 即可获得当帧 100% 精确数字。
- **`overflow_dropped > 0`**：表明某超大规模批次单 LOD 瞬时可见数超出初始配额，管线已在 GPU 端自动截断防止越界，并在下一帧自动 2 倍扩容至满配额。
- **怀疑误剔除**：先将 `r.GpuDriven.HiZEnabled` 设为 `false` 做 A/B 对比，再导出 `hiz_mip0.png` 或开启 `r.GpuDriven.FreezeCulling = true` 从高空俯视确认遮挡轮廓与近平面边界。
