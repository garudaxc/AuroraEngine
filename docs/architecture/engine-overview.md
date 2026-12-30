# AuroraEngine 整体架构与开发现状

2026-12-27 · 仓库 GaEngine · 以 `master` 的 `d9c9b3c` 及当前重构工作区为准

> **PC 渲染重构已完成 R1–R3 验收。** CharacterSample 是综合验收入口，默认窗口场景为 `station`。ParticleViewer 已退役，GPU 粒子由引擎统一处理。各宿主的职责、场景清单及自动验证命令见[引擎重构计划](sample-to-engine-refactor.md)。

**引擎目前最完整的工作流，是由外部工具搭建场景，在真实渲染进程中编辑、试玩和检查结果。** Windows 已能把扫描资产、程序化网格、地形碰撞、角色运动和大批量实例连在一起。引擎统一处理场景、资源和帧内绘制顺序。样例组织角色玩法、视图配置与专用几何。要理解整体运行过程，建议先读 [CharacterSample](../../source/sample/CharacterSample/CharacterSample.cpp)。

P1、P2 已分别提交为 `96a68be` 和 `d9c9b3c`。本文将当前重构与第 5 节保留的早期测试快照分开记录。P4 仍在设计阶段。

## 一、系统如何连接

下图的箭头表示调用或数据流。编译依赖见 [CMake 目标](../../source/CMakeLists.txt) 和 [跨平台源文件清单](../../source/cmake/EngineCoreSources.cmake)。定位设备接口、帧调度和各功能通道可查阅[渲染源码导航](../../source/engine/Render/README.md)。

```mermaid
flowchart TB
    host["Windows 主循环 / Android 与 HarmonyOS Host"] --> app["应用持有场景，更新并提交视图"]
    core["Core · 时钟、输入调度、日志、反射、检查点"] --> app
    app --> scene["Scene · 节点树、组件、变换、空间索引"]
    cli["Python SDK / CLI"] --> server["AgentServer · 权限、版本、命令分发"]
    server --> bridge["SceneAgentBridge 与应用回调"]
    bridge --> scene
    bridge --> app
    ingest["外部模型与贴图"] --> catalog["AssetIngest → AssetCatalog"]
    catalog --> scene
    recipes["JSON 配方"] --> proc["MeshGen / TextureGen / 装配编译"]
    proc --> scene
    scene --> phys["地形高度场、碰撞体 → Jolt 查询"]
    phys --> motion["角色控制、动画与相机"]
    motion --> scene
    app --> renderer["SceneRenderer · 视图请求与帧内调度"]
    renderer --> extract
    scene --> extract["SceneRenderExtractor · 按视图提取"]
    extract --> draws["动态模型、地形、专用模型与粒子"]
    draws --> passes["引擎执行阴影、剔除、HDR 与后处理"]
    passes --> rhi["IRenderDevice → DX11 / Vulkan"]
    passes --> diag["实帧诊断、目标读回与截图"]
    diag -.-> cli
```

### 源码导航

| 边界 | 负责的事情 | 首选入口 |
|---|---|---|
| 平台与应用 | 窗口或无窗口运行、输入、模拟时钟、应用回调、呈现。Windows 的 Engine 管理设备与资源生命周期 | [entry.cpp](../../source/platform/windows/entry.cpp)、[engine.cpp](../../source/engine/Core/engine.cpp) |
| 运行时公共服务 | 命令与 CVar、日志、启动和帧分析、暂停与单步、状态自省、检查点、反射与序列化 | [Core](../../source/engine/Core/)、[SimulationControl](../../source/engine/Core/SimulationControl.cpp) |
| 场景 | Scene 拥有节点树和程序化资产库。节点挂载组件，按需更新世界变换。动态 BVH 为范围、射线和视锥查询提供候选节点 | [Scene](../../source/engine/Scene/Scene.h)、[组件注册](../../source/engine/Scene/SceneComponent.cpp)、[空间索引](../../source/engine/Scene/SceneSpatialIndex.h) |
| 资产与生成 | 模型和动画加载、扫描资产目录、压缩纹理、程序化图、装配与几何复用 | [Resource](../../source/engine/Resource/)、[ProceduralAssetLibrary](../../source/engine/Scene/Procedural/ProceduralAssetLibrary.cpp)、[MeshGen](../../source/engine/Render/MeshGen/)、[TextureGen](../../source/engine/Render/TextureGen/) |
| 物理与动画 | 静态场景碰撞、角色移动、相机避障、骨骼采样、交叉淡化、重定向与蒙皮。走跑跳状态切换在样例层 | [CharacterController](../../source/engine/Physics/CharacterController.h)、[PhysicsWorld](../../source/engine/Physics/PhysicsWorld.cpp)、[Animation](../../source/engine/Animation/)、[CharacterLocomotion](../../source/sample/CharacterSample/CharacterLocomotion.cpp) |
| 渲染与着色器 | 视图提取、资源准备、绘制与计算、材质绑定和实帧统计。设备接口按能力提供纹理视图、间接绘制与可选光追 | [SceneRenderer](../../source/engine/Render/Pipeline/SceneRenderer.cpp)、[帧接口](../../source/engine/Render/Pipeline/SceneFrame.h)、[动态渲染](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp)、[设备接口](../../source/engine/Render/RHI/Renderer.h)、[Shader](../../source/engine/Shader/) |
| 开发工具 | 进程内 ImGui 检查器、外部 Python 自动化、批量编辑、输入录制回放、截图和回归套件 | [SceneInspectorUi](../../source/engine/Render/Diagnostics/SceneInspectorUi.h)、[AgentServer](../../source/engine/Core/AgentServer.cpp)、[SceneAgentBridge](../../source/engine/Scene/Agent/SceneAgentBridge.cpp)、[Python 工具](../../tools/agent/) |

Windows 使用 C++17、MSVC、CMake 和 Ninja。[统一脚本](../../tools/build_project.ps1)分别构建 DX11 和 Vulkan。共享的 `ga_core_common` 包含场景、物理、资源和相当一部分渲染代码，`engine` 再组合平台实现与后端静态库。模块目录划分比编译目标更细。当前主要编辑入口是运行中的样例、控制台、检查器和 Agent，主构建没有独立的通用编辑器目标。

## 二、沿三条路径读代码

### 一帧如何画出来

1. **推进模拟。** Windows 主循环取得模拟步长，处理输入并调用应用的 `OnUpdate`。CharacterSample 依次更新角色控制、动作混合、相机和碰撞。暂停时仍能响应 Agent 请求。
2. **从场景提取当前视图。** [ExtractRenderScene](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp) 选择相机和灯光，查询空间索引，区分通用模型、外部模型、蒙皮模型和地形。提取结果仍引用场景对象，使用时要考虑它们的生命周期。
3. **准备可绘制资源。** [SceneDynamicRenderer](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp) 处理基础几何、静态 glTF、扫描模型与程序化模型。[TerrainRenderer](../../source/engine/Render/Terrain/TerrainRenderer.cpp) 管理高度场、地表分层与 CDLOD 地块。应用另外提交角色、FBX 或数字人等专用对象。
4. **按能力与场景选择通道。** 公共管线在启用预深度的完整视口可从本帧遮挡体深度建立 [Hi-Z 深度金字塔](../../source/engine/Render/Visibility/HiZPass.cpp)。[GpuDrivenScene](../../source/engine/Render/Visibility/GpuDrivenScene.cpp) 按原型与材质合批，使用 Morton 空间分簇、计算着色器剔除、LOD 选择和间接绘制。CPU 的 BVH 处理节点级候选，GPU 进一步筛选实例。
5. **输出与诊断。** 主绘制结束前执行[粒子加法绘制](../../source/engine/Render/Particles/SceneParticlePass.cpp)，[FrameComposer](../../source/engine/Render/Pipeline/FrameComposer.cpp) 组织 HDR、[可选超采样与景深](view-image-settings.md)、Bloom、色调映射和 FXAA。成功帧通过可选观察者发布到 [SceneDiagnostics](../../source/engine/Render/Diagnostics/SceneDiagnostics.cpp)，Windows 的 `Engine::RenderOneFrame` 完成帧率统计、GUI 和 Present。绘制已提交仍可能被遮挡，像素结果要看截图或渲染目标。

**两个重要限制。** [LightRig](../../source/engine/Render/Lighting/LightRig.h) 当前最多绑定 4 盏解析光。Windows Vulkan 的 RTAO 和光追阴影需要设备支持 Ray Query。CharacterSample 的光追加速结构覆盖角色与平地，提取到地形时关闭这条路径，光追阴影请求回退到方向光阴影贴图。[FBXViewer](../../source/sample/FBXViewer/FbxPreviewRenderer.cpp) 主视图剔除未传入 Hi-Z，不能把 CharacterSample 的完整通道表套到其他样例。

### 内容如何进入场景

| 来源 | 运行路径 | 关键边界 |
|---|---|---|
| 外部制作的模型 | FBXViewer 直接预览 FBX。引擎另有 glTF 场景、骨架与动画加载路径 | 模型预览和目录资产实例化的生命周期不同 |
| 扫描模型、地表贴图 | [AssetIngest](../../source/tools/AssetIngest/) 离线生成多级 `.mesh`、KTX2、碰撞代理、元数据和预览图。[AssetCatalog](../../source/engine/Resource/AssetCatalog.cpp) 挂载检索，渲染时复用 [GpuTextureCache](../../source/engine/Render/Textures/GpuTextureCache.cpp) | 新资产优先沿目录和渲染器追踪。旧 [ResourceManager](../../source/engine/Resource/ResourceManager.cpp) 的 `CreateTextureFromFile` 仍返回空指针 |
| 声明式配方 | MeshGraph 从显式网格、高度场或距离场生成几何，TextureGraph 通过计算着色器生成纹理，材质绑定到模型 | P2 多输出材质通过 GPU 烘焙与缓存共享，暂停时可单独等待材质达到目标质量 |
| 参数化装配 P1 | [装配编译器](../../source/engine/Scene/Procedural/ProceduralPrefabCompiler.cpp) 解析参数、零件、锚点、铰链和依赖，生成共享几何、LOD 分组和碰撞代理 | 保存定义与实例参数，重载后重建派生节点。编辑优先使用稳定零件路径，避免持久化进程内几何令牌 |

[场景文件](../../source/engine/Scene/Scene.cpp) 为版本 1 的 JSON，采用右手系、Z 轴向上、米制。场景存档用于跨进程重载。检查点用于同一进程内恢复场景、模拟或应用自定义状态。Python 在引擎外展开模板和组织调用，运行时使用声明式数据与受限表达式。

### 一次 Agent 编辑如何得到反馈

1. [SDK](../../tools/agent/aurora_client.py) 或 [CLI](../../tools/agent/aurora_cli.py) 经 Windows 命名管道或移动端 Socket 发出请求。运行时区分 `readonly` 与 `dev`，并校验需要防过期保护的写入。
2. 先查询目标，使用响应**顶层** `revision` 作为 `expected_revision`。批量操作由桥接层执行，应用回调负责模型加载、地形同步等专有行为。简单修改可记录逆操作，复杂编辑仍可能序列化整个场景。
3. 在暂停态执行 `render refresh` 刷新快照。用 `render node-status`、`render material-status`、`render culling` 和截图定位提交、回退或遮挡。对照 `render_serial` 与 `stale`，避免读取编辑前的结果。
4. 区分编辑失败与编辑后捕获失败。若 `result.committed=true`，保留已提交内容，只重试失败的后续步骤。可参考[运行时指南](../agent/skills/runtime-inspect-and-play.md)和[双应用试玩](../agent/skills/fbxviewer-and-character-playthrough.md)。

### 注册 Agent 命令与组件动作

[AgentSchema](../../source/engine/Core/AgentTypes.h) 支持直接传入静态 JSON 字面量，例如 `R"({"type":"object","properties":{}})"_schema`。命令注册和 `agent.capabilities` 的摘要查询只保留描述，完整查询先按类别和前缀筛选，再通过 `Get()` 解析并缓存命中的 Schema。组件动作的完整查询、检查器的必填参数判断和渲染诊断的参数校验也会按需读取。

依赖引擎上限或共享字段的描述用 `AgentSchema::Deferred` 和无捕获函数构造。工厂应无副作用，首次并发读取时可能构造多次，只保留一份结果。也可传入已构造的 `nlohmann::json`。依赖当前场景、设备和配方目录的查询结果仍由处理函数实时生成。修改后用 `TestAgentCommandSchemas` 和 [Windows 管道测试](../../tools/agent/tests/test_windows_pipe.py) 检查筛选、缓存与完整参数描述。

## 三、平台与样例的实际覆盖

| 入口 | 主要用途 | 本次证据 |
|---|---|---|
| Windows · [CharacterSample](../../source/sample/CharacterSample/) | [五个入口](../../readme.md#综合-demo-与回归)覆盖货场、角色、压力测试、粒子与夜间多光源 | DX11、Vulkan 共用九个场景 ID，`night-lighting` 逐灯验证 Forward+，`rt-flat` 按设备能力验证光追或贴图回退 |
| Windows · [FBXViewer](../../source/sample/FBXViewer/) | 模型预览、材质通道路由、动画、线框、场景操作、检查点 | DX11、Vulkan Debug 试玩通过 |
| Windows · [ScenePlayer](../../source/sample/ScenePlayer/) | 不依赖角色与 Agent 的场景发布 | 双后端空目录验证，分别对比纯配方与混合预烘焙发布包 |
| Windows · [DigitalHuman](../../source/cmake/DigitalHuman.cmake) | 数字人材质、[静态棚拍](digital-human-studio.md)与[共享 Forward+ 灯光](projector-lights.md) | Windows Vulkan 科幻女孩六机位、自动对焦、实例切换和投影诊断 |
| [Android](../../source/cmake/AndroidEngine.cmake) / [HarmonyOS](../../source/cmake/HarmonyEngine.cmake) | 原生宿主、Vulkan、触摸、移动端 Agent 和读回，复用 [MobileFbxViewer](../../source/sample/FBXViewer/MobileFbxViewer.cpp) | 已有构建和真机验证入口，本次未安装 APK、HAP 或验证设备 |
| [Windows OpenGL](../../source/engine/Render/RHI/RenderDeviceFactory.cpp) | 保留设备创建和链接路径 | 统一着色器资产与帧读回工厂主要覆盖 DX11、Vulkan，OpenGL 未纳入同等回归 |

## 四、开发阶段

| 阶段 | 状态 | 可使用的能力与尚待验证的部分 |
|---|---|---|
| [M0 扫描资产](m0-scanned-assets-and-discovery.md) | 已提交 | 离线摄入、模型与纹理标准化、目录检索、预览与实例渲染。提交范围从 `1581c51` 到 `d5207c6` |
| [M1 地形和物理](m1-terrain-and-physics.md) | 已提交 | CDLOD、四层地表、异步压缩、地形雕刻、静态碰撞体、角色与相机查询。当前集成以静态世界和角色控制为主，通用动态刚体玩法尚待建设。见 `54cdc38`、`615897c` |
| [M2 空间索引与 GPU 剔除](m2-spatial-and-gpu-driven.md) | 已提交 | `1f7d042` 引入增量 BVH、LODGroup、深度金字塔与间接绘制。单节点上限 100 万实例，本次实景覆盖 10.2 万 |
| [P1 参数化装配](p1-procedural-prefabs.md) | 已提交 `96a68be` | 箱体与嵌套装配、门角度、换色、实例分离、网格质量诊断和多级细节。当前以同步编译和静态代理更新为主，连续运动碰撞、异步编译和离线预烘焙仍待接入 |
| [P2 程序化材质](p2-procedural-materials.md) | 已提交 `d9c9b3c` | [SurfaceGraph](../../source/engine/Render/MeshGen/SurfaceGraph.cpp) 与 [SurfacePlan](../../source/engine/Render/TextureGen/SurfacePlan.h) 支持多输出图编译，主 Demo 覆盖货箱改色时几何复用和千箱场景，独立发布由 ScenePlayer 验证 |
| [P4 动作与声音](p4-procedural-motion-audio.md) | 设计阶段 | 计划覆盖关节驱动、运动学碰撞、IK、四足步态和事件音频。当前可直接设置门角度，尚不能据此确认连续开关门和锁扣音效 |
| [M3～M5 室外路线](outdoor-agent-roadmap.md) | 后续规划 | 大尺度级联阴影、Forward+、植被生态与地表接缝、自动搭景和通行巡检。现有方向光、地形笔刷和可视化工具只能覆盖部分需求 |

## 五、历史验证快照（重构前的 `1f7d042` 工作区）

**验证范围**为本机 12 月 27 日约 18:52 生成的 Windows Debug 产物。源码状态核对到当日 19:31，期间工作区仍在增加 P2 代码。本次复用现有程序，未重新编译最新工作区，也未跑完整 GPU CTest、Release 全矩阵或移动真机。

| 本次复跑 | 结果 | 能说明什么 |
|---|---|---|
| CPU CTest | DX11 3/3，Vulkan 4/4 | 两端均通过 TextureGraphCPU、AssetIngestTests、GaUnitTests，Vulkan 另有 ShaderPack 检查 |
| Python 默认发现 | 76 项中 56 通过、20 跳过 | 未指定实景程序时的 SDK、CLI 与模板回归。下行专项有重叠，计数不相加 |
| [双应用试玩](../../tools/agent/playthrough_suite.py) | 两后端共 4 个组合通过 | FBX 编辑与撤销、角色行走与跳跃、检查点和回放。四组错误日志计数为 0，Vulkan 输出未出现 `Validation Error` |
| 指定程序后的专项 | 两后端各 8/8，含 2 项离线和 6 项实景 | [扫描摄入](../../tools/agent/tests/test_asset_ingest_runtime.py)、[地形路线](../../tools/agent/tests/test_terrain_integration.py)、[GPU 剔除](../../tools/agent/tests/test_gpu_driven_culling.py)、[装配与堆场](../../tools/agent/tests/test_prefab_integration.py) |

三组可复查的结果如下，均来自固定样例，不能直接推算其他场景帧率。

- **地形与碰撞**　两端各比较 289 个高度采样点和物理射线命中点，最大差约 0.033 毫米。该测试地表纹理压缩节省约 76.4%。
- **实例遮挡**　[山脊场景](../../tools/agent/examples/nordic_boulder_field.json) 放置 2,000 个前景实例和 100,000 个山后实例。两端均通过 Hi-Z 剔除超过 70,000 个实例、无溢出、关闭后可见数量增加超过 60,000 的断言。
- **装配复用**　[箱体](../../tools/agent/examples/p1_cargo.json)堆场放置 1,000 件。固定相机下单色和八色均为 4 个装配批次，三个可见 LOD 分别有 8、67、658 件，合计 733 件。全场主视图有 14 条间接绘制指令。Vulkan 地形和装配记录均显示验证层开启，错误计数为 0。

本次截图与测量在本机 `tools/out/architecture-check/`，未纳入版本控制。复跑入口见[构建与测试指南](../agent/skills/build-and-test.md)。专项使用 `test_asset_ingest_runtime`、`test_gpu_driven_culling`、`TerrainIntegrationTests.test_nordic_route` 和 `PrefabIntegrationTests` 的 `test_cargo`、`test_nested`、`test_yard_cost`。

### 当时的建议优先级（保留供对照）

1. **先建立能从干净检出复现的 P1 基线。** 核对未跟踪的编译器、网格算子、示例、测试与 CMake 清单是否一起交付。随后用同一批样例衡量 P2 改动，分开记录内容生成耗时、稳态帧耗时与资源占用。
2. **优先验证材质更新的等待时间。** 旧路径在 GPU 生成后回读，并在 CPU 合并遮蔽、粗糙度、金属度通道。本机已有的 Release 基线在 2K 配方下，改材质到刷新完成的 5 次中位数为 DX11 约 282 ms、Vulkan 约 1,346 ms。数据来自本机 `tools/out/p2/baseline/`，包含进程通信、生成与刷新，没有隔离 GPU 时间。P2 应对照读回次数、重用率和输出一致性，另查耗时差异。
3. **明确共享渲染路径与样例扩展点。** 先把资源准备、深度、剔除、阴影和诊断的能力条件列成统一契约。用同一场景比较 FBXViewer 与 CharacterSample，避免把某个样例的能力误报为全局支持。
4. **单独验收发布边界。** 静态检查发现 DX11 的 `-Modules All` 会选到只在 Vulkan 定义的 DigitalHuman 目标。Engine 发布库清单也未列全 CMake 传递依赖。建议用独立小程序链接发布包，并实测 Windows 下 `GA_ENABLE_AGENT_RUNTIME=OFF` 的管道与命令是否关闭。以上为待验证风险，本次没有执行这些发布配置。
