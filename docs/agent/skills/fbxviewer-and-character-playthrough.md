# FBXViewer 与 CharacterSample 自动试玩

## 1. 从仓库根目录运行双应用回归

按 [构建指南](build-and-test.md) 准备对应后端的可执行文件、Shader 包和样例资产。下列命令使用仓库内的测试模型，`--model` 可指定其他 FBX。保留 `--character-sample` 才会运行角色用例。

```powershell
# Vulkan
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer vulkan `
  --fbx-viewer .\Binaries\FBX-vk-release\FBXViewer.exe `
  --character-sample .\Binaries\Character-vk-release\CharacterSample.exe `
  --model .\tests\assets\fbx\material-uv.fbx --out-dir .\tools\out\agent_scene_vk

# DX11
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer dx11 `
  --fbx-viewer .\Binaries\FBX-dx11-release\FBXViewer.exe `
  --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe `
  --model .\tests\assets\fbx\material-uv.fbx --out-dir .\tools\out\agent_scene_dx11
```

[playthrough_suite.py](../../../tools/agent/playthrough_suite.py) 会依次启动独立的 Headless 实例，完成验证后关闭。检查两个应用的 `PASSED` 输出、进程退出码和输出目录中的截图。套件要求 `logs.query(min_severity="error")` 计数为 0，Vulkan 的标准输出和错误输出均不得出现 `Validation Error`。

| 应用 | 套件覆盖 | 复核文件 |
| --- | --- | --- |
| FBXViewer | 加载模型、失败批次回滚、球体与子灯光、查询、保存、撤销、重载、Tab 切换及检查点恢复 | `fbx_<后端>_material.png`、`_scene_edited.png`、`_scene_undone.png`、`_scene.json` |
| CharacterSample | 录制行走、增加球体和调光、右键转镜头、跳跃、检查点恢复及输入回放 | `char_<后端>_walk.png`、`_dynamic_prop.png`、`_jump.png` |

## 2. 手动复查 FBXViewer

两个应用均使用 `scene.*` 命令与 `scene.by_name` 自省路径。检查点包含 `scene` 和 `simulation` 域，只在本次进程中有效。跨进程保存场景用 `scene save`，重新加载用 `scene load`。以下命令另建 Windows 命名会话，默认使用 Release 构建。已连接的实例可参照[运行时指南](runtime-inspect-and-play.md)使用已有会话或管道。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
python $cli session start --app FBXViewer --renderer vulkan --name fbx-check --headless
if ($LASTEXITCODE -ne 0) { throw 'FBXViewer launch failed' }
try {
    python $cli scene load-model --session fbx-check --node /Model --path .\tests\assets\fbx\material-uv.fbx
    python $cli step --session fbx-check --frames 2
    python $cli scene get --session fbx-check --node /Model --detail full
    python $cli checkpoint save --session fbx-check --id mat
    python $cli input tap --session fbx-check --key Tab
    python $cli step --session fbx-check --frames 3
    python $cli inspect --session fbx-check scene.by_name.Model.components.Model.wireframe
    python $cli checkpoint restore --session fbx-check --id mat
    python $cli step --session fbx-check --frames 2
    python $cli inspect --session fbx-check scene.by_name.Model.components.Model.wireframe
} finally {
    python $cli session stop fbx-check
}
```

- 默认线框状态应从 `off` 切到 `only`，恢复后回到 `off`。`Tab` 在 KeyUp 触发，暂停状态下要推进帧。3D 视口获得焦点后，`F/B/T/D/L/R` 对齐前、后、上、下、左、右视图，`Home` 适配模型。
- 用 `scene set` 修改 `/Model` 的 `Model.wireframe`（`off|overlay|only`）或 `Model.surface_mode`（`material|solid|checker|vertex-color`）。模型路径、顶点数和三角形数可从 `scene get --detail full` 的 `result.components.Model` 读取。
- 主光节点为 `/KeyLight`。天空由 `/Environment` 的 `Environment.show_sky` 控制，曝光、FXAA 和 Bloom 位于 `/PostProcess` 的 `PostProcess` 组件。

## 3. 手动复查 CharacterSample

要验证阵列搭建、主光筛选、轨道相机投影和场景保存重载，另见[月下庭院示例](scene-templates.md)和[实帧诊断](scene-diagnostics.md)。[test_scene_diagnostics.py](../../../tools/agent/tests/test_scene_diagnostics.py) 同时验证 FBXViewer 实际视口偏移。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
python $cli session start --app CharacterSample --renderer vulkan --name char-check --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }
try {
    python $cli scene query --session char-check --component Light --fields 'id,name,components.Light.intensity'
    python $cli scene invoke --session char-check --node /Character --component CharacterController --action-name reset
    python $cli step --session char-check --frames 5 --dt 0.016666667
    python $cli inspect --session char-check scene.by_name.MainCamera.components.Camera.orbit_yaw
    python $cli input tap --session char-check --key Space
    python $cli wait-until --session char-check --path scene.by_name.Character.components.CharacterController.grounded `
      --op eq --value false --max-frames 20 --dt 0.016666667
    python $cli step --session char-check --frames 6 --dt 0.016666667
    python $cli inspect --session char-check scene.by_name.Character.world_position.2
    python $cli screenshot --session char-check --output .\tools\out\char-check\jump.png
    python $cli logs --session char-check --min-severity error
} finally {
    python $cli session stop char-check
}
```

- 离地时检查 `result.matched` 为 `true`，再推进 6 帧后检查 Z 坐标大于 0.1 米。`step` 和 `wait-until` 都会暂停实时模拟。继续操作窗口前用 `cmd sim.resume` 恢复。
- 角色状态读取 `scene.by_name.Character.components.CharacterController`，包括 `horizontal_speed`、`grounded` 和 `locomotion_state`。查询 `velocity` 等非摘要字段时加 `--detail full`。
- 主光节点为 `/SunLight`。调试视图和阴影通过 `scene set` 修改 `/PostProcess` 的 `PostProcess.visualization_mode` 和 `PostProcess.shadow_mode`。可用枚举见 `scene schema --component PostProcess --detail full`，光追还取决于设备和后端。
- 转镜头使用 SDK 的 `client.mouse_drag("right", [640, 360], [780, 360], frames=8)`。这些坐标适用于默认 1280×720 窗口，其他尺寸应按视口中心调整，避开左上角 HUD。右键拖拽可避免左键进入相对鼠标模式时对前台焦点的依赖。
