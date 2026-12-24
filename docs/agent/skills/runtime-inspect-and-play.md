# Skill: 运行时控制、自省、输入注入与检查点

## 1. 启动常驻 Headless 实例

使用 `--headless --agent-pipe <name> --agent-mode dev|readonly` 启动引擎实例（不弹窗、不抢焦点、支持任意帧截图与后台 IPC）：

```powershell
# 通过 Python SDK 自动管理进程生命周期与退出清理
python .\tools\agent\aurora_cli.py help --tree --json
```

在 Python 脚本中：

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

## 2. 核心命令分组

| 分组 | 命令 | 权限 | 说明 |
| :--- | :--- | :--- | :--- |
| `core` | `agent.capabilities`, `agent.status`, `cmd.exec` | ReadOnly / RuntimeMutate | 能力发现（默认 summary 省上下文）、状态与控制台执行 |
| `cvar` | `cvar.list`, `cvar.describe`, `cvar.set` | ReadOnly / RuntimeMutate | 强类型参数查询与会话级修改（如 `prof.Enabled`） |
| `logs` | `logs.query` | ReadOnly | 按 `since_seq`、`min_severity`（`error\|warning\|info`）增量拉取内存环形缓冲 |
| `profiler` | `profiler.snapshot`, `profiler.diff` | ReadOnly | 需先 `cvar.set("prof.Enabled", True)` 开启采集后推进帧 |
| `sim` | `sim.pause`, `sim.resume`, `sim.step`, `sim.wait_until`, `sim.set_fixed_dt`, `sim.set_seed`, `sim.quit` | RuntimeMutate / ProcessControl | 确定性步进与按自省路径条件等待 |
| `inspect` | `inspect.list`, `inspect.get` | ReadOnly | 支持 `.` 或 `/` 分隔的多级路径及数组下标（如 `scene.by_name.Character.world_position.2`） |
| `checkpoint` | `sim.checkpoint_save`, `sim.checkpoint_restore`, `sim.checkpoint_list` | RuntimeMutate / ReadOnly | 跨已注册域（`simulation` / `scene`）快照与回滚 |
| `scene` | `scene.schema`, `scene.tree`, `scene.query`, `scene.get_node`, `scene.create_node`, `scene.delete_node`, `scene.duplicate_node`, `scene.reparent_node`, `scene.add_component`, `scene.remove_component`, `scene.set`, `scene.invoke`, `scene.batch`, `scene.spawn_primitive`, `scene.load_model`, `scene.undo`, `scene.redo`, `scene.export`, `scene.save`, `scene.load` | ReadOnly / RuntimeMutate / AssetPersist | 统一 3D 场景图与组件动态编辑（右手系 Z-up），支持 `$ref` 原子事务回滚、64 步 Undo/Redo 与 JSON Schema 自描述 |
| `input` | `input.key_tap`, `input.key_hold`, `input.mouse_move`, `input.mouse_button`, `input.mouse_drag`, `input.mouse_wheel`, `input.clear`, `input.record_start`, `input.record_stop`, `input.replay` | RuntimeMutate | 经 `EventDispatcher` 分发，与真实输入走同一路径 |
| `capture` | `capture.screenshot` | ReadOnly | 输出 PNG 并返回 `mean_rgb`、`luma_stddev`、`non_black_ratio` |

## 3. 通用场景动态编辑示例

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

- **防过期引用**：`expected_revision` 与当前 `revision` 不一致时返回 `stale_revision` 与刷新提示；模型切换、CVar 修改、检查点恢复均会递增 `revision`。
- **按键帧边沿**：`input.key_tap` 在帧 N 派发 `KeyDown`、帧 N+1 派发 `KeyUp`，确保 `InputState::WasKeyPressed` 与 `KeyUp` 快捷键都能准确触发。
- **图像快检**：无需视觉模型即可先依据 `non_black_ratio` 与 `luma_stddev` 识别黑屏或纯色异常，再结合 `compare_png` 计算 MAE/PSNR。
