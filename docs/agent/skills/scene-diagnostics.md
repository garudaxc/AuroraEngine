# Skill — 查看实帧渲染状态与相机投影

适用于 CharacterSample 和 FBXViewer。所有 `render.*` 和 `camera.*` 查询都为只读。两款应用在绘制场景时发布最近一帧的值，查询不会推进模拟、抓取 GPU 资源或修改场景。引擎未发布首帧时返回 `frame_unavailable`。

## 1. 对照同一帧

在仓库根目录使用已发布的 Windows 程序。下面的步骤将场景保持在暂停状态。进入下一步前检查每次命令的退出码。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$dir = New-Item -ItemType Directory -Force .\tools\out\court
python $cli session start --name court --app CharacterSample --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }
try {
    python $cli cmd --session court sim.pause
    python $cli scene batch --session court --file .\tools\agent\examples\moon_court.json `
        --settle-frames 4 --capture "$dir\court.png" --check-errors
    if ($LASTEXITCODE -ne 0) { throw 'Inspect the batch response before retrying' }
    python $cli render capabilities --session court
    python $cli render lights --session court --fields name,priority,slot,reason
    python $cli render stats --session court
    python $cli render node-status --session court --node /Character --node /MoonCourt/Moon
    python $cli render visibility --session court --node /MoonCourt/Moon
    python $cli render material-status --session court --warnings-only --count-only
    python $cli camera screen-bounds --session court --node /MoonCourt/Halo --node /MoonCourt/Front_0
    '{"points":[[0,-8,4.16]]}' | python $cli camera project --session court --file -
    python $cli scene save --session court --path "$dir\court.scene.json"
    python $cli logs --session court --min-severity error
} finally {
    python $cli session stop court
}
```

- `render_frame` 为实际绘制时的模拟帧号。模拟步进的响应可能已跨到下一帧。`render_serial` 每次发布递增，能区分同一模拟帧内多次截图。对照多条结果时检查同一会话、同一序号。
- `scene_revision` 和 `render_revision` 分别记录绘制时的场景版本和 Agent 版本。`stale=true` 表示查询时版本已变化，结果仍来自旧帧。暂停时编辑后可直接调用 `render refresh`（无需步进或抓图读回 PNG）刷新快照，或调用 `screenshot`/`step` 后再查询。写操作的 `--expected-revision` 仍用最新响应顶层 `revision`。
- 列表查询支持重复 `--node` 指定 ID、完整路径或名称。重名用 ID。`--fields` 选择行内顶层字段，`--count-only` 只统计数量。摘要默认最多 64 行，`--limit 0` 或 `--detail full` 可解除默认分页。继续查询时传 `--offset` 和上一页返回的 `next_offset`。
- [庭院示例](../../../tools/agent/examples/moon_court.json)的 25 条操作通过本地模板展开为 547 条标准操作，在 `/MoonCourt` 下含根节点共 562 个节点。默认五盏候选灯中 `Spare` 被灯光预算排除。月亮中心在 1280×720 视口约为 (640, 173)，判断构图时以当帧查询为准。

## 2. 如何解释数据

| CLI 子命令 | 排查方法 |
| --- | --- |
| `render refresh` | 暂停态下执行一次无像素回读的诊断帧渲染，刷新 `render.*` / `camera.*` 快照并更新 `render_serial`。 |
| `render capabilities` | 读取后端、灯光上限、HDR、阴影和光追状态。硬件支持与本帧启用情况分别返回。动态纯色材质已支持 ConstantBuffer 真 HDR（`cbuffer_hdr`）。 |
| `render lights` | `candidates` 是已启用且层级激活的候选数。按优先级降序、同优先级方向光优先、节点 ID 升序选取前四盏。`slot` 从 0 起，未入选时为空，原因含 `inactive`、`disabled`、`priority_limit`。统计为整帧值，筛选只影响返回行。入选灯光不保证每条材质路径都消费它，角色样例的无限地面只使用主光。 |
| `render node-status` | 查看模型路径、资源就绪、主绘制提交、投影和接收阴影情况。动态普通几何体可以进入 ShadowMap。当前角色样例的光追 TLAS 包含角色和地面。 |
| `render material-status` | 加 `--detail full` 比较请求值和实际应用值。动态模型通过 ConstantBuffer 传入线性/HDR 材质因子（`source="cbuffer_hdr"`），支持 `emissive > 1.0` 不截断。角色、FBX 等宿主模型忽略材质覆盖时标记 `override_ignored_by_host`。 |
| `render visibility` | `configured_visible` 来自节点和组件，`in_frustum` 来自包围盒，`submitted` 来自节点绘制路径。遮挡、深度测试和透明裁剪会影响最终像素，`pixel_visible` 保持 `unknown`。无包围盒时 `in_frustum` 为 null。 |
| `render stats` | `model_count` 统计模型节点，`submitted_models` 统计提交过主绘制的模型。`draw_calls` 和 `triangles` 来自场景渲染时 RHI 记录的绘制，包含阴影、GBuffer 和后处理，排除后续 HUD。嵌套通道按最内层累计，通道外绘制归入 `unscoped`。这是提交统计，不能代替 GPU 时间。 |

如需分析具体像素，继续使用 [RHI 调试指南](rhi-render-debugging.md)。只想排查强度截断时，可使用 `render stats` 的 `emissive_clamped` 计数，或 `render material-status --warnings-only --fields path,warnings` 定位。

### 程序化材质与实例

1. 在暂停状态修改后运行 `render refresh`，先用 `render material-status --warnings-only` 定位，再用 `render material-status --node /Hill --detail full` 展开。对照同一次 `render_serial` 并确认 `stale=false`。
2. `texture_summary` 提供材质槽数、配置通道数、失败数、绑定数和首条错误。`texture_slots[].channels` 区分 `generated`、`cached`、`fallback`。检查 `error`、`missing_inputs`、`fallback` 和生成参数。缓存命中与派发记录对应最近一次材质构建，不能直接算成本帧 GPU 开销。
3. `texture_generation_failed` 表示通道回退，`procedural_material_failed` 表示定义或引用异常，`procedural_textures_overridden` 表示模型的纯色覆盖使程序化纹理未用于当前绘制。核对 `Model.override_material` 和 [TextureGen 预览](assets-and-texturegen.md)。
4. 散布后用 `instance query --node /Rocks --limit 5` 读目标局部变换。用 `render node-status --node /Rocks` 对照 `submitted` 和 `instance_count`，再看 `render stats --detail full` 的 `passes[].instances`。同一实例可进入多个渲染通道，全帧之和不能直接当成唯一物件数。

## 3. 用实际视口计算构图

左上角为屏幕原点，向右为 X 正方向，向下为 Y 正方向。`viewport=[x,y,width,height]`，含 FBXViewer 侧栏偏移。世界坐标使用右手系 Z 向上。以下输入可保存为 UTF-8 JSON 文档，传给 `python $cli camera <子命令> --session court --file <文件>`。点和像素批次上限为 4096。

| 子命令 | 输入示例 | 结果 |
| --- | --- | --- |
| `project` | `{"points":[[0,-8,4.16],[0,0,1]]}` | `items[].pixel`、设备深度、是否在相机背面、是否落入视锥 |
| `screen-ray` | `{"pixels":[[640,360]]}` | 近裁剪面上的射线起点、单位方向、是否位于视口 |
| `unproject` | `{"pixels":[[640,480]],"plane":[0,0,1,0]}` | 与平面 n·p+d=0 的交点。也可改传 `depth` 或逐像素的 `depths`，取值 0 到 1。三者只选一个。无有效交点会给出原因 |
| `screen-bounds` | `{"nodes":["/MoonCourt/Halo","/Character"],"include_children":true}` | `bounds_px=[左,上,右,下]`、中心、完整入镜和裁剪状态。默认合并活动子树，可用 `--self-only`。角色使用静止姿态的包围盒，屏幕矩形为保守范围 |
| `frustum` | `{}` | 世界空间六个平面、投影类型及视图投影矩阵。矩阵按行保存，点作为行向量右乘 |

Python SDK 也可直接查询。下例需要一个运行中且已暂停的 `court` 会话，并将 `tools/agent` 加入模块搜索路径。

```python
from agent_sessions import connect

client = connect("court")
projected = client.camera_project([[0, -8, 4.16]])["result"]
p = projected["items"][0]
if p["in_frustum"] and not projected["stale"]:
    back = client.camera_unproject([p["pixel"]], depth=p["depth"])["result"]
    assert projected["render_serial"] == back["render_serial"]
    print(back["items"][0]["world"])
print(client.render_material_status(warnings_only=True, limit=10)["result"])
```

## 室外光照专项

测彩色点光和聚光时，使用独立的 `--demo night-lighting`。执行 `demo.view` 并指定 `index=2` 后刷新画面。用 `render lights --detail full` 检查 `/NightLight0` 到 `/NightLight127` 的表槽。在其他机位，视锥剔除会减少入表灯数。用[夜景专项](../../../tools/agent/verify_night_lighting.py)核对实际光照贡献，`cluster_heatmap` 仅表示簇内候选灯数量。

在 CharacterSample 命名会话的启动命令末尾追加 `--extra-args --demo outdoor-lighting`。验收机位、复现命令和性能采样见[室外光照验收](../../architecture/m3-validation.md)。

- 用 `render stats --detail full` 查看最近一帧的 `pipeline.csm`、`forward_plus`、`atmosphere` 与 `clouds`。检查 `active`、回退原因、截断灯数及实际质量。分簇路径的局部灯数独立于旧版四个灯槽。
- 手动修改 `/SunLight` 或 `/Environment` 时使用 dev 会话。暂停态执行一次 `render refresh`，确认输入与发布版本相同。只改云时 `clouds.bake_count` 应增加一次，`atmosphere.lighting_revision` 应保持不变。
- 以 `pipeline.export_targets` 为准，用 `rhi export-target --attachment cloud_transmittance` 等命令检查透射率。视觉对照使用相同的机位与曝光。异步时间戳使用 `gpu_timing.request_id` 关联原始帧。
