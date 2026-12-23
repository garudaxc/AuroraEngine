# Skill: FBXViewer 与 CharacterSample 自动试玩

## 1. 一键运行双试点自动试玩套件

```powershell
# Vulkan
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer vulkan `
  --fbx-viewer .\Binaries\FBX-vk-release\FBXViewer.exe `
  --character-sample .\Binaries\Character-vk-release\CharacterSample.exe `
  --out-dir .\tools\out\agent_phase1

# DX11
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer dx11 `
  --fbx-viewer .\Binaries\FBX-dx11-release\FBXViewer.exe `
  --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe `
  --out-dir .\tools\out\agent_phase1
```

## 2. FBXViewer 专有能力

- **自省路径**：`fbxviewer`（`has_model`, `model_path`, `wireframe`, `surface`, `exposure_ev`, `show_sky`, `fxaa`, `bloom`, `triangle_count`, `vertex_count`, `node_count`, `material_count`）。
- **检查点域**：`fbxviewer`（保存/恢复显示样式与后处理开关）。
- **专有命令**：
  - `fbxviewer.get_state`（兼容别名 `get_state`）
  - `fbxviewer.open_model`（兼容别名 `open_model`）
  - `fbxviewer.set_wireframe`（兼容别名 `set_wireframe`）
  - `fbxviewer.set_surface`（`material|solid|checker|vertex-color`）
  - `fbxviewer.align_view`（`front|back|top|bottom|left|right`）
  - `fbxviewer.fit_view`

## 3. CharacterSample 专有能力

- **自省路径**：`character`（`position`, `velocity`, `horizontal_speed`, `facing_yaw`, `grounded`, `locomotion_state`, `camera.{yaw,pitch,distance,eye,target}`, `shadow_mode`, `viz_mode`, `rtao_enabled`, `model_path`, `clip_count`）。
- **检查点域**：`character`（保存/恢复角色控制器状态、相机角度与距离、阴影/可视化/RTAO 开关）。
- **专有命令**：
  - `character.reset`
  - `character.set_viz`（`lit`, `base-color`, `world-normal`, `metallic`, `roughness`, `rtao`, `shadow` 等）
  - `character.set_shadow`（`off|shadowmap|rt`）

## 4. 试玩脚本注意事项

- 在 `CharacterSample` 中旋转相机请使用**右键拖拽**（起点选画面中心 `[640, 360]` 避开左上角 HUD），避免左键触发 `SetRelativeMouseMode` 依赖前台窗口焦点。
- 使用 `sim.wait_until` 等待动作状态或离地标志（如 `character.grounded == false`），不要硬编码长等待。
