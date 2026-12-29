# Skill: 运行时控制、自省、输入注入与检查点

## 1. Windows 快速搭景与出图

在仓库根目录使用 Python 3.10+ 和已发布的 CharacterSample。以下命令跨多次 CLI 调用复用同一个进程。[示例文件](../../../tools/agent/examples/beacon.json)有 32 个操作，调整相机、天空、主光和后处理，再创建 1 个父节点、24 个几何体和 3 盏点光源。去掉 `--headless` 可在窗口中查看。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$out = New-Item -ItemType Directory -Force .\tools\out\beacon
python $cli session start --name night --app CharacterSample --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }
try {
    $before = python $cli scene query --session night --path-prefix /Beacon --count-only | ConvertFrom-Json
    if (!$before.ok -or $before.result.count -ne 0) { throw 'Expected a fresh scene' }
    python $cli scene batch --session night --file .\tools\agent\examples\beacon.json `
      --expected-revision $before.revision --settle-frames 6 --capture "$out\beacon.png" --check-errors
    if ($LASTEXITCODE -ne 0) { throw 'Check the response before repeating any operation' }
    python $cli scene query --session night --path-prefix /Beacon --count-only
    python $cli scene save --session night --path "$out\beacon.scene.json"
    python $cli scene undo --session night
    python $cli scene query --session night --path-prefix /Beacon --count-only
    python $cli scene redo --session night
    python $cli logs --session night --min-severity error
} finally {
    python $cli session stop night
}
```

检查 `result.applied_count=32`、`result.errors=0`，以及 `/Beacon` 的节点数从 28 回到 0。PNG 应显示蓝色夜景、金色菱形和两个青色尖塔。用 `scene load --path` 读取保存的完整场景。重复执行创建批次前先撤销旧批次或打开新场景。

Windows CharacterSample 可用 `scene save --session night --path "$out\review.json" --finalize` 保存已就绪场景的配方、宿主配置及输入校验值。材质未就绪时先用 SDK 的 `texture_wait(scope="all", quality="target", timeout_ms=60000)` 和 `render_refresh()`。普通保存仍允许草稿。

使用 `scene load-async --session night --path "$out\review.json" --workers 4` 在后台重建。用返回的 `result.id` 进行 `scene load-status --session night --load-id 1` 查询或 `scene load-cancel --session night --load-id 1` 取消。请求可加 `--wait` 在客户端等待，只有 `committed=true` 表示已切换。也可通过启动参数 `--scene <路径>` 直接选择场景。详见[程序化场景定稿与并行异步生成](../../architecture/procedural-scene-loading.md)。

### 会话生命周期

- `session start` 默认 Vulkan Release、dev、显示窗口。`--config Debug`、`--renderer dx11` 可切换构建。自定义路径用 `--exe <EXE>` 替代 `--app`。`--extra-args` 置于末尾。启动返回 PID、进程标识、管道、启动参数和日志目录。命名实例的工作目录是独立日志目录，批次内引用外部资产时用绝对路径。
- `session list` 只列已登记的会话。`session status night` 实际连接引擎。每次写入前验证管道所属 PID 和进程身份。`stale_session` 表示原进程已失效，核实后可用同名重新启动。临时管道忙或尚未就绪时在超时前重试连接，`access_denied` 应检查 Windows 用户和运行权限。
- 已有进程需在启动时提供 `--agent-pipe <管道名>`。使用 `session attach --name night --pipe <管道名>` 登记，或直接传 `--pipe`。`session detach night` 只删除记录。`session stop night` 会向目标发送 `sim.quit` 并等待退出（对由 `session start --agent-mode readonly` 启动的进程，在校验 PID 与 `session_id` 后可安全终止，也可传 `--force`），借用已有实例时避免调用。
- `tools/out/agent_sessions/` 保存本地会话记录与日志。退出后检查启动响应的 `result.log_dir` 下的 `stdout.log`、`stderr.log`，尤其是 Vulkan 的 `Validation Error`。`--check-errors` 只统计当前批次及后续预览期间的新错误，启动阶段错误另用 `logs --min-severity error` 查。

### 交还 CharacterSample 的相机与实时输入

需要手动接管时启动有窗口的实例。编辑前记录 `status` 的 `result.simulation.mode` 和 `/MainCamera` 的 `Camera.rig_mode`。自动化截图可临时暂停。在暂停态，Windows 主循环仍接收命名管道请求，连续更新和交互 UI 帧会停止。单次 `step`、`render refresh` 或截图都不能证明已经恢复实时运行。

仅当本轮注入过输入、暂停了原本实时的窗口时，按需执行以下步骤。保留用户主动设置的暂停或镜头模式。

```powershell
python $cli input clear --session nordic
python $cli cmd sim.resume --session nordic
python $cli status --session nordic
```

检查两次状态间 `frame_index` 递增。CharacterSample 默认使用 `follow`，本轮临时切到固定机位时需还原原来的相机参数。左键捕获鼠标，Esc 或 Alt 释放。在非 UI 区按住右键拖动旋转，滚轮缩放。预览命令本身不切换相机，不暂停模拟。交给用户继续操作的窗口保持运行。

检查引擎命令系统可用性时通过 SDK 调用 `client.request("cmd.exec", {"line": "cmd.list"})` 并检查 `result.success`。命令系统运行正常并不能证明当前应用有屏幕内控制台或绑定了反引号快捷键。

### 控制查询体积

下面的命令用于仍在运行的 `night` 会话。先用 `help --tree --json` 发现 CLI 命令，`capabilities --session night --detail full` 查看进程实际支持的协议。

```powershell
python $cli scene schema --session night
python $cli scene schema --session night --component Light --detail full
python $cli scene query --session night --component Light --active-only --limit 2 --offset 0 `
  --fields id,path,world_position,components.Light.intensity
python $cli scene query --session night --tag demo --fields id,name
python $cli inspect --session night scene.by_name.Amber.components.Light.intensity
```

- `schema` 默认列出组件、重点字段和动作，完整约束及枚举按组件取 `full`。`inspect scene.by_name` 带节点名时只序列化同名的最后一个匹配节点，重名时用 `scene get --node /Beacon/Amber --detail full` 指定路径。
- `--name` 支持子串与 `*`、`?`，`--path-prefix` 是字符串前缀。重复 `--component` 表示必须同时拥有这些组件。包围盒条件可用查询文件，形如 `{"bounds_intersects":{"min":[-2,-6,0],"max":[2,-2,5]}}` 或 `{"bounds_contains_point":[0,-4.5,1]}`。
- `count` 为本页条数，`total` 为全部命中数。若返回 `next_offset`，将它传给下一次 `--offset`。`--limit 0` 或省略时不限制数量。`--count-only` 忽略分页，只返回总数。`--fields` 用逗号列出路径，结果保留嵌套结构，缺失的属性跳过。`truncated` 也会因字段裁剪而为真，翻页看 `next_offset`。

### Python SDK

将 `tools/agent` 加入 Python 模块搜索路径。`agent_sessions.connect("night")` 可复用已登记的会话。下面的上下文管理器单独启动并清理一个 FBXViewer。

```python
from aurora_client import AuroraSession

with AuroraSession(
    r".\Binaries\FBX-vk-release\FBXViewer.exe",
    renderer="vulkan",
    headless=True,
    agent_mode="dev",
) as client:
    caps = client.capabilities(detail="summary")
    status = client.status()
    client.pause()
    client.step(frames=5, dt=1.0 / 60.0)
    logs = client.logs(min_severity="error")
    shot = client.screenshot(r".\tools\out\shot.png", include_ui=False)
```

### 巡检场景

命名会话可在 `session start` 末尾加 `--extra-args --demo inspection`。已有 CharacterSample 开发会话用 `client.request("demo.select", {"id": "inspection"})` 切换。重新选择会重载场景，先保存需要保留的编辑。用 `client.request("demo.view", {"index": 0})` 回到跟随机位。

下面的示例沿用上面的 Python SDK 环境，启动独立的无窗口实例。开场按 E 开箱门，Tab 从人物（`human`）切到四足巡检机（`walker`）。在门旋转途中保存检查点，行走后恢复。

```python
from aurora_client import AuroraSession

exe = r".\Binaries\Character-vk-release\CharacterSample.exe"
with AuroraSession(exe, renderer="vulkan", extra_args=["--demo", "inspection"]) as client:
    client.pause()
    client.step(3, 1 / 60)
    ids = {i["asset"]: i["instance_id"] for i in client.motion_status()["result"]["instances"]}
    client.key_tap("E")
    client.step(12, 1 / 60)
    client.key_tap("Tab")
    client.step(2, 1 / 60)
    assert client.request("demo.status")["result"]["controlled"] == "walker"
    client.checkpoint_save("mid-swing")
    client.key_hold("W", frames=40)
    client.step(41, 1 / 60)
    print(client.motion_inspect(ids["patrol_motion"])["result"]["gait"])
    print(client.motion_events(instance_id=ids["patrol_motion"])["result"]["events"])
    if client.capabilities(prefix="audio.")["result"]["count"]:
        print(client.audio_status()["result"])
    client.checkpoint_restore("mid-swing")
    print(client.motion_inspect(ids["cargo_motion"])["result"]["drivers"]["swing"])
```

`motion.status` 返回的 `instance_id` 用于动作查询和控制。查看 `gait` 判断巡检机的位置与支撑，`drivers.swing` 中的 `position`、`target` 和 `blocked` 分别表示门角、目标和阻挡状态。恢复后重新读取 `epoch` 再提交带代次的输入。使用 `motion.input` 驱动时，`motion.release` 可提前取消该实例的排队输入。实景断言和截图见[巡检专项](build-and-test.md#巡检专项)。

## 2. 核心命令分组

搭建重复物件时先阅读[模板与阵列](scene-templates.md)。需要确认某盏灯、材质或画面位置时，参考[实帧诊断和坐标工具](scene-diagnostics.md)。

| 分组 | 命令 | 权限 | 说明 |
| :--- | :--- | :--- | :--- |
| `core` | `agent.capabilities`, `agent.status`, `cmd.exec` | ReadOnly / RuntimeMutate | 能力发现（默认 summary 省上下文）、状态与控制台执行 |
| `cvar` | `cvar.list`, `cvar.describe`, `cvar.set` | ReadOnly / RuntimeMutate | 强类型参数查询与会话级修改（如 `prof.Enabled`） |
| `logs` | `logs.query` | ReadOnly | 按 `since_seq`、`min_severity`（`error\|warning\|info`）增量拉取内存环形缓冲 |
| `profiler` | `profiler.snapshot`, `profiler.diff` | ReadOnly | 需先 `cvar.set("prof.Enabled", True)` 开启采集后推进帧 |
| `sim` | `sim.pause`, `sim.resume`, `sim.step`, `sim.wait_until`, `sim.set_fixed_dt`, `sim.set_seed`, `sim.quit` | RuntimeMutate / ProcessControl | 确定性步进与按自省路径条件等待 |
| `inspect` | `inspect.list`, `inspect.get` | ReadOnly | 支持 `.` 或 `/` 分隔的多级路径及数组下标（如 `scene.by_name.Character.world_position.2`） |
| `checkpoint` | `sim.checkpoint_save`, `sim.checkpoint_restore`, `sim.checkpoint_list` | RuntimeMutate / ReadOnly | 跨已注册域（`simulation` / `scene`）快照与回滚 |
| `demo` | `demo.status`、`demo.select`、`demo.view` | ReadOnly / RuntimeMutate | CharacterSample 查询状态、选择场景和切换机位 |
| `motion` | `motion.status`、`motion.inspect`、`motion.events`、`motion.preview`、`motion.input`、`motion.release` | ReadOnly / RuntimeMutate | 巡检场景的动作、事件和定时输入 |
| `audio` | `audio.status`、`audio.voices`、`audio.preview`、`audio.play`、`audio.export` | ReadOnly / RuntimeMutate / AssetPersist | 开启音频的巡检场景可查询混音状态、预览电平、播放或导出 WAV |
| `scene` | `scene.schema`, `scene.tree`, `scene.query`, `scene.overlaps`, `scene.get_node`, `scene.create_node`, `scene.delete_node`, `scene.duplicate_node`, `scene.reparent_node`, `scene.add_component`, `scene.remove_component`, `scene.set`, `scene.invoke`, `scene.batch`, `scene.spawn_primitive`, `scene.load_model`, `scene.undo`, `scene.redo`, `scene.export`, `scene.save`, `scene.load` | ReadOnly / RuntimeMutate / AssetPersist | 统一 3D 场景图与组件动态编辑（右手系 Z-up），支持 `set_where`/`delete_where`、`$ref` 原子事务回滚、3D AABB 重叠检测、64 步 Undo/Redo 与 JSON Schema 自描述 |
| `input` | `input.key_tap`, `input.key_hold`, `input.mouse_move`, `input.mouse_button`, `input.mouse_drag`, `input.mouse_wheel`, `input.clear`, `input.record_start`, `input.record_stop`, `input.replay` | RuntimeMutate | 经 `EventDispatcher` 分发，与真实输入走同一路径 |
| `capture` | `capture.screenshot` | ReadOnly | 输出 PNG 并返回 `mean_rgb`、`luma_stddev`、`non_black_ratio` |
| `render` | `render.capabilities`、`render.refresh`、`render.lights`、`render.node_status`、`render.material_status`、`render.visibility`、`render.stats` | ReadOnly | 场景最近一次绘制的灯光、材质、节点及渲染通道统计；`render.refresh` 支持无像素回读刷新快照 |
| `camera` | `camera.project`、`camera.screen_ray`、`camera.unproject`、`camera.screen_bounds`、`camera.frustum` | ReadOnly | 使用实际矩阵与视口批量转换坐标 |
| `mesh` | `mesh.schema`、`validate`、`list`、`inspect`、`sample_field`、`sample_surface` | ReadOnly | [MeshGen 自省与采样](procedural-modeling.md)，使用 `graph_node` 选择图内节点，`node` 指场景节点 |
| `mesh` | `mesh.define`、`delete`、`scatter_instances` | RuntimeMutate | 替换原型节点上的实例是单次可撤销编辑。传顶层 `expected_revision` 防过期写入 |
| `instance` | `instance.query` | ReadOnly | 局部变换分页，默认 32、最大 256，按 `next_offset` 继续。旧 `scene.invoke` 查询同样不写历史，但通用命令仍需 dev |
| `texture` | `texture.schema`、`list_recipes`、`validate` | ReadOnly | 查[纹理算子、配方及输入依赖](assets-and-texturegen.md) |
| 资源输出 | `mesh.preview`、`texture.preview`、`mesh.export` | AssetPersist | 预览 PNG 或导出 GLB。只查询 UV 的 `texture.preview` 也需要 dev |

## 3. 通用场景动态编辑示例

CLI 用 `scene batch --file <文件>` 或 `--file -` 接收本地 UTF-8 文档，支持 BOM、操作数组或 `{"ops":[...]}`。小请求仍支持 `--json`。SDK 的 `scene_batch` 和 `scene_batch_preview` 均接受列表或文件路径。先声明唯一 `"ref":"base"`，后续在同一批次用 `"parent":"$base"` 引用。完整单行 JSON 请求按 UTF-8 计算上限 4 MiB（含协议外层，不含结尾 LF）。超限返回 `request_too_large`，不会自动拆分事务。

```python
from agent_sessions import connect

client = connect("night")
before = client.scene_query(path_prefix="/Beacon", count_only=True)
if before["result"]["total"] == 0:
    response = client.scene_batch_preview(
        "tools/agent/examples/beacon.json", expected_revision=before["revision"],
        settle_frames=6, capture="tools/out/beacon.png", check_errors=True,
    )
    print(response)
```

CLI 默认返回 `applied_count`、`refs` 和 `timing_ms`，`--detail full` 获取逐项 `results`。SDK 基础方法 `scene_batch` 仍默认返回逐项结果，可传 `compact=True`。预览可步进 0 到 600 帧，截图前保持步进状态，完成后恢复原来的实时或暂停状态。`result.capture.frame` 是实际截图帧，`timing_ms` 是各阶段客户端耗时。

| 返回情况 | 处理方式 |
| --- | --- |
| `stale_revision` | 重新读取并核对差异。`--expected-revision` 使用顶层 Agent `revision`，场景内的 `result.revision` 可能随每帧变化。 |
| `batch_failed` | 该批次已回滚。按 `error.details.failed_index` 从 0 定位出错操作。若为 `rollback_failed`，先重新读取并核对场景。 |
| `ok=false` 且 `result.committed=true` | 编辑已提交。检查 `result.failures`，只重做失败的截图、日志等步骤，或显式撤销。 |
| 写入后断线或超时 | 提交状态未知。先查询目标节点和版本，客户端不会自动重放写请求。 |

每个成功批次占一个撤销步骤，最多 64 步。仅更改 Light、Model、Environment、PostProcess 中可独立恢复的属性时，`scene.set` 和纯 `set` 批次记录字段差量。修改 `Light.direction_to_light` 会改变节点旋转，因此这类操作与相机、节点变换、结构编辑和混合批次一样保留整场景快照。成功恢复场景检查点会清空此前的撤销与重做记录。

```python
# 原子批量添加红色金属球体与蓝色点光源（失败自动完整回滚）
client.scene_batch([
    {
        "op": "spawn_primitive",
        "ref": "ball",
        "name": "HeroSphere",
        "primitive": "sphere",
        "position": [1.0, 0.0, 0.5],
        "base_color": [0.95, 0.15, 0.1, 1.0],
        "metallic": 0.85,
        "roughness": 0.22,
    },
    {
        "op": "create_node",
        "name": "BluePoint",
        "parent": "$ball",
        "transform": {"position": [0.0, -1.5, 1.2]},
        "components": {"Light": {"light_type": "point", "color": [0.2, 0.5, 1.0], "intensity": 6.0}},
    },
])
client.scene_undo()
```

## 4. 关键机制说明

- **按键帧边沿**：`input.key_tap` 在帧 N 派发 `KeyDown`、帧 N+1 派发 `KeyUp`，确保 `InputState::WasKeyPressed` 与 `KeyUp` 快捷键都能准确触发。
- **图像快检**：无需视觉模型即可先依据 `non_black_ratio` 与 `luma_stddev` 识别黑屏或纯色异常，再结合 `compare_png` 计算 MAE/PSNR。
