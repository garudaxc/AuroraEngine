# AGENTS.md — AuroraEngine Agent 开发与验证指南

本文档为 AI Agent 在 `AuroraEngine` 仓库中工作时的核心规则与导航入口。复杂任务操作细节按需查阅 [docs/agent/skills/](docs/agent/skills/)，避免一次性加载过长说明。

## 1. 仓库结构与技术栈

- **语言与构建**：C++17、CMake + Ninja、Windows MSVC（Release 使用 `/O1 /GL /LTCG` 控体积）。
- **图形后端**：`DX11` 与 `Vulkan 1.1`（含 Vulkan 1.2 硬件光追 RTAO/RTShadow）解耦独立构建；另含 OpenGL/Android/HarmonyOS 平台代码。
- **关键目录**：
  - `source/engine/Core/`：`Engine`、`CmdSystem`/`CVar`、`Log`（含环形缓冲）、`Profiler`、`SimulationControl`、`InspectHub`、`CheckpointRegistry`、`AgentServer`、`Reflection`、`Serialization`。
  - `source/engine/Motion/` 和 `source/engine/Audio/` 提供关节驱动、四足步态、角色 IK、空间音效和混音。接入流程见[动作与音频指南](docs/architecture/p4-runtime.md)。
  - `source/engine/Scene/`：`Scene`、`SceneNode`、`SceneComponent`、`SceneComponents`（`Camera`/`Light`/`Model`/`Environment`/`PostProcess`/`ParticleSystem`）、`SceneAgentBridge`、`Transform`、`AABB`、`EventDispatcher`、`InputState`、`InputInjector`。
  - `source/engine/Render/`：渲染通道、`SceneRenderer`、`FrameComposer`、`SceneRenderExtractor`、`SceneDynamicRenderer`、`SceneParticlePass`、`SceneSkinnedPass`、`SceneInspectorUi`、`ProceduralMesh`、`HdrScene`、`BloomPass`、`DirectionalShadow`、`RtaoPass`、`RtShadowPass`、`MeshGen/`、`TextureGen/`。程序化 Agent 命令见 `source/engine/Scene/ProceduralAgent.cpp` 和 `SceneAgentBridge.cpp`。
  - `source/platform/windows/`：`entry.cpp`（主循环、Headless、AgentServer 挂载）、`NamedPipe.cpp`、`FrameReadbackWin.cpp`。
  - `source/sample/`：`CharacterSample`（主验收 Demo）、`FBXViewer`、`DigitalHuman`、`ScenePlayer`。
  - 写实外海使用 `CharacterSample --demo ocean`。海况、程序化细节、实帧录制与 Android 性能复测见[外海指南](docs/architecture/ocean.md)。
  - `tests/`：`GaUnitTests.cpp`、`MeshGenTests.cpp`、`TextureGenTest.cpp`、`P4Tests.cpp` 与测试资产。
  - `tools/agent/`：零依赖 Python SDK（`aurora_client.py`）、CLI（`aurora_cli.py`）、Windows 命名会话（`agent_sessions.py`）与双应用自动试玩套件（`playthrough_suite.py`）。
  - [tools/agent/examples/](tools/agent/examples/) 存放场景与模板示例，[tools/agent/tests/](tools/agent/tests/) 存放 Python 回归测试。

## 2. 常用构建与验证命令

```powershell
# 构建（Windows，支持 DX11 / Vulkan 解耦）
.\build.bat -Modules "Engine,FBXViewer,CharacterSample,Tests" -Config Debug -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend DX11

# CTest（Vulkan 构建目录位于 intermediate\windows\Vulkan\<Config>；DX11 位于 intermediate\windows\<Config>）
ctest --test-dir intermediate\windows\Vulkan\Debug -L cpu --output-on-failure

# SDK 与 CLI 测试。运行实景用例时按构建和测试指南设置 AURORA_AGENT_TEST_EXE、AURORA_AGENT_TEST_FBX 和 AURORA_AGENT_TEST_RENDERER
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v

# 主验收只需 CharacterSample 发布包。可加 --scenario inspection、ridge、depot 或 rt-flat 跑专项
python .\tools\agent\aurora_cli.py verify --suite demo --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\demo_vk
python .\tools\agent\aurora_cli.py verify --suite demo --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\demo_dx11

# 端到端自动试玩与动态场景编辑套件（统一 scene.* 协议）
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer vulkan --fbx-viewer .\Binaries\FBX-vk-release\FBXViewer.exe --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\agent_scene_vk
python .\tools\agent\aurora_cli.py verify --suite playthrough --renderer dx11 --fbx-viewer .\Binaries\FBX-dx11-release\FBXViewer.exe --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\agent_scene_dx11

# Android 真机构建、安装与 Agent 端到端验证
powershell -ExecutionPolicy Bypass -File .\tools\build_android.ps1 -Mode Apk -Abi arm64-v8a -Config Debug
adb -s <serial> install -r .\android\app\build\outputs\apk\debug\app-debug.apk
powershell -ExecutionPolicy Bypass -File .\tools\android_adb_msg.ps1 -Serial <serial> ping
python .\tools\agent\aurora_cli.py verify --suite android --serial <serial> --out-dir .\tools\out\agent_android

# HarmonyOS 真机构建、安装与 Agent 端到端验证
$env:DEVECO_HOME = 'E:\Program Files\DevEco Studio'
$env:VULKAN_SDK = 'E:\VulkanSDK\1.4.363.1'
powershell -ExecutionPolicy Bypass -File .\tools\build_harmonyos.ps1 -Mode Hap -Config Debug
hdc -t <serial> install -r .\harmonyos\entry\build\default\outputs\default\entry-default-signed.hap
python .\tools\agent\aurora_cli.py verify --suite harmonyos --serial <serial> --out-dir .\tools\out\agent_harmonyos
```

## 3. 面向 Agent 的控制平面约定

- **编译期开关**：`GA_ENABLE_AGENT_RUNTIME`（默认 `ON`，Shipping 可设为 `OFF`）。
- **权限隔离**：支持 `--agent-mode readonly|dev`。`readonly` 仅允许 `read_only` 命令，写操作返回 `permission_denied`。
- **上下文预算**：所有支持 `detail` 的命令默认返回 `summary`（包含 `truncated` 和 `omitted`），按需传入 `detail: "full"`。
- **跨命令会话**：Windows 先用 `session start` 或 `session attach`，后续传 `--session <名称>`。用 `session stop` 关闭本次启动的 dev 实例，借用已有进程时用 `session detach` 解除关联。
- **巡检场景**用 `CharacterSample.exe --demo inspection` 启动，命名会话将 `--extra-args --demo inspection` 放在末尾。用 `motion status` 查实例，`capabilities --prefix audio.` 检查音频能力。场景切换、操控与检查点示例见[运行时指南](docs/agent/skills/runtime-inspect-and-play.md#巡检场景)。
- **按需查询**：优先 `scene query --component Light --fields id,path,components.Light.intensity --limit 10`，只需数量时用 `--count-only`。单值用 `inspect scene.by_name.<节点>.<字段>`。
- **程序化建模与纹理**：生成地形、岩石或植被前，先读[建模指南](docs/agent/skills/procedural-modeling.md)和[纹理指南](docs/agent/skills/assets-and-texturegen.md)。在目标进程用 `mesh schema --op heightfield_to_mesh`、`texture schema --recipe rock` 查签名与示例，优先复用引擎图，Python 负责外部编排。可从 [nordic_slope.json](tools/agent/examples/nordic_slope.json) 开始，先校验和预览中间节点，再定义资产、创建节点和检查实帧。
- **扫描资产与目录发现**：离线摄入外部 `.glb`/`.gltf`、`.fbx`+贴图或地表材质目录用 `asset ingest --src <源> --library <库>`；运行期通过 `--asset-library` 挂载并用 `asset summary/search/inspect/recommend/reload` 发现资产、读取 `preview_sheet.png` 与 `recommended_sink_m`，场景中用 `"asset": "<id>"` 简写实例化，详见[扫描资产指南](docs/agent/skills/scanned-assets-and-catalog.md)。
- **CDLOD 地形与 Jolt 物理**：大尺度室外地形用 `terrain summary/sample/set-recipe/sculpt/flush`（范例 [nordic_terrain.json](tools/agent/examples/nordic_terrain.json)），物理查询与贴地落位用 `physics status/raycast/sweep/drop-to-ground`（`--apply` 需 dev 权限，支持 `--expected-revision` 与 `scene undo`）。坡度与 LOD 检查切换 `PostProcess.visualization_mode` 至 `slope`/`terrain-lod`，详见[地形与物理指南](docs/agent/skills/terrain-and-physics.md)。
- **山脉、河网和道路**：从 [terrain-valley](dev/data/sample/character/demos/terrain-valley.json) 的 Terrain 组件开始，使用 `features`、`erosion` 联合生成高度、四层权重与独立遮罩。用 `terrain summary --detail full` 读中心线，`terrain sample --masks road,riverbed,flow` 查覆盖。生成顺序、性能和实景验收见[地貌生成](docs/architecture/terrain-features.md)。
- **空间加速、LODGroup 与百万级 GPU Driven 剔除**：3D 范围/射线/视锥查询用 `scene query-spatial`，多 LOD 与遮挡体角色通过 `LODGroup` 组件或模板 `lod_group` 简写配置（单节点支持至 100 万实例，范例 [nordic_boulder_field.json](tools/agent/examples/nordic_boulder_field.json)）。剔除率、Hi-Z 深度导出与热力图排查用 `render culling`、`rhi export-target --attachment hiz_mip0|scene_depth`、`PostProcess.visualization_mode=lod-heatmap` 及 `r.GpuDriven.*` CVar，详见[GPU Driven 与 LOD 指南](docs/agent/skills/gpu-driven-and-lod.md)。
- **地形采样与实例**：`mesh sample-field` 查数学高度场或 SDF，`mesh sample-surface --space world` 查网格在世界 XY 的最高交点。大量同一原型用 `mesh scatter-instances --node /Hill --target-node /Rocks --count 32 --expected-revision <revision>` 一次替换目标实例，`instance query` 只读分页。核对 `placed`、`rejected`、`render node-status` 和 `render stats --detail full`。单次查询上限 4096 点。
- **纹理排障**：`texture validate` 查看 `missing_inputs`，`texture preview` 可读回中间节点 PNG 和 UV 样本。用 `render material-status --detail full` 检查材质槽、通道、回退和覆盖警告。CPU 校验无法保证 GPU 生成或绑定成功。
- **交还交互**：需要用户操作时启动有窗口的 CharacterSample。保留原相机控制方式，检查 `status` 的模拟模式，恢复本次自动化改变的暂停与输入状态，详见[运行时指南](docs/agent/skills/runtime-inspect-and-play.md)。
- **按参考制作粒子效果**　从 `CharacterSample --demo vfx` 和[制作指南](docs/agent/skills/gpu-particles.md)开始。用 `vfx schema`、`vfx validate` 检查分层配方，`scene batch` 定义和实例化 `ParticleEffect`。锁定机位与种子，用 `vfx preview`、`vfx compare` 检查多帧、独显和开关差分。旧版银河继续使用 `ParticleSystem`。
- **实帧诊断**：CharacterSample 和 FBXViewer 使用 `render lights`、`render material-status --warnings-only`、`render visibility` 与 `camera screen-bounds` 分析最近一次绘制。暂停态修改后可用 `render refresh` 轻量刷新快照（无需步进或读回 PNG）。动态材质覆盖已走 ConstantBuffer 真 HDR（`cbuffer_hdr`）。对照 `render_serial` 和 `stale`。已提交绘制不保证像素可见。
- **复用场景与空间检查**：先用 `scene expand --file tools/agent/examples/moon_court.json --output tools/out/court.batch.json` 离线检查模板与阵列（支持 `pivot` 底/顶对齐与 `group_name` 自动分组）。可直接将源文档传给 `scene batch`，支持原生 `set_where`/`delete_where` 条件批量操作及 `scene overlaps` 3D 重叠检测。重复物件仍为普通节点。
- **批量编辑**：`scene batch --file <JSON> --settle-frames 6 --capture <PNG> --check-errors`。完整请求上限 4 MiB。若 `result.committed=true` 且 `ok=false`，只检查失败阶段，避免重复创建。详见[运行时指南](docs/agent/skills/runtime-inspect-and-play.md)。
- **防过期校验**：`scene set/batch --expected-revision` 使用最近读取的响应顶层 `revision`。`result.revision` 属于场景本身。收到 `stale_revision` 先刷新再评估改动。
- **不接入嵌入式脚本**：外部编排统一使用 `tools/agent/` Python SDK/CLI；纹理/材质通道继续使用声明式 JSON 与受限字节码 DSL。

## 4. 分层验证纪律

- 新的通用场景与渲染能力优先接入引擎，配套 [CharacterSample 场景](dev/data/sample/character/demos) 与 [demo 实景断言](tools/agent/verify_demo.py)。普通交互进入 `station`，无界面和 Agent 默认 `baseline`。公共渲染路径改动用双后端复测，按影响面补专项。
- 动作与音频的 CPU 用例是 `P4Tests`，实景专项用 `verify --suite demo --scenario inspection`。日常套件只跑 `baseline`、`station` 和 `particles`。

- **编译通过 ≠ 单测通过 ≠ 运行正常 ≠ 画面正确**：涉及渲染、输入或状态机的修改，必须在修改后同时跑对应构建、CPU 单测以及 `smoke` / `playthrough` 实景运行验证。
- Vulkan 验证必须确认 `logs.query(min_severity="error")` 为 0，且 stderr/stdout 无 `Validation Error`。
- 若仓库原本缺少外部资产导致既有测试失败（如 `bust_reference.glb`），须如实报告并确认零新增失败。

## 5. 按需加载的技能指南（Skills）

- 构建矩阵、产物目录与 CTest 分类：[build-and-test.md](docs/agent/skills/build-and-test.md)
- 启动 Headless、状态自省、输入注入与检查点：[runtime-inspect-and-play.md](docs/agent/skills/runtime-inspect-and-play.md)
- 组合物件模板、阵列与子树导出：[scene-templates.md](docs/agent/skills/scene-templates.md)
- 程序化建模与 TextureGen 联动：[procedural-modeling.md](docs/agent/skills/procedural-modeling.md)
- 灯光、材质、提交统计与坐标投影：[scene-diagnostics.md](docs/agent/skills/scene-diagnostics.md)
- `FBXViewer` 与 `CharacterSample` 自动试玩剧本：[fbxviewer-and-character-playthrough.md](docs/agent/skills/fbxviewer-and-character-playthrough.md)
- RHI 帧诊断、RT 读回与资产校验回滚：[rhi-render-debugging.md](docs/agent/skills/rhi-render-debugging.md)
- `TextureGraph` 程序化纹理与 PBR 纹理路由预设：[assets-and-texturegen.md](docs/agent/skills/assets-and-texturegen.md)
- 扫描资产离线摄入、`preview_sheet.png` 与 `asset.*` 目录发现：[scanned-assets-and-catalog.md](docs/agent/skills/scanned-assets-and-catalog.md)
- CDLOD 地形控制、非破坏性雕刻与 Jolt 物理查询/贴地：[terrain-and-physics.md](docs/agent/skills/terrain-and-physics.md)
- 增量动态 BVH、LODGroup 与双后端 GPU Driven Hi-Z 剔除：[gpu-driven-and-lod.md](docs/agent/skills/gpu-driven-and-lod.md)
- 轻量 GPU 粒子[设计与实施计划](docs/architecture/gpu-particles.md)及[按参考制作指南](docs/agent/skills/gpu-particles.md)
- Android 真机构建、Socket 转发与自动验收：[android-device-testing.md](docs/agent/skills/android-device-testing.md)
- HarmonyOS 真机构建、HDC 转发与自动验收：[harmonyos-device-testing.md](docs/agent/skills/harmonyos-device-testing.md)
