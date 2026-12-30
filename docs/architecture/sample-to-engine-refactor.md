# 以 CharacterSample 为主验收 Demo 的引擎重构计划

2026-12-27 更新 · 对照本地 `master` 的 `d9c9b3c`（含 P1、P2）及工作区的 P4 设计 · [架构与开发现状快照](engine-overview.md)

**Windows 已完成 R1–R3 的实施与验收。** ParticleViewer 已退役。日常开发、人工试玩和自动回归共用 CharacterSample。公共渲染器已接入四个宿主，本文的验收范围为 PC 的 DX11 和 Vulkan，DigitalHuman 仅支持 Vulkan。移动真机和 P4 新功能独立安排。

| 阶段 | 已落地的内容 | 核心入口 |
|---|---|---|
| R1 | 场景选择、机位、重置和资源打包，粒子改用引擎模拟与绘制 | [DemoSession](../../source/sample/CharacterSample/DemoSession.cpp)、[SceneParticlePass](../../source/engine/Render/Particles/SceneParticlePass.cpp)、[粒子 GPU 测试](../../tests/ParticleGpuTests.cpp) |
| R2 | 统一帧请求、渲染与合成，普通窗口默认打开 `station`，六个场景可单独回归 | [SceneRenderer](../../source/engine/Render/Pipeline/SceneRenderer.cpp)、[FrameComposer](../../source/engine/Render/Pipeline/FrameComposer.cpp)、[主验收套件](../../tools/agent/verify_demo.py) |
| R3 | ScenePlayer、FBXViewer、DigitalHuman 复用公共管线，角色控制与物理同步迁入引擎，拆出独立测试 | [SceneRuntime](../../source/engine/Scene/SceneRuntime.cpp)、[引擎独立绘制](../../tests/SceneRendererGpuTests.cpp)、[FBX 专项](../../tests/FBXViewerCoreTests.cpp) |

| 入口 | 目标职责 | 何时需要运行 |
|---|---|---|
| **CharacterSample** | 主验收 Demo，覆盖角色、地形、物理、装配、材质、粒子、渲染和场景操作 | 每次新增功能或改变公共运行时行为 |
| FBXViewer | 资产预览、动画与材质检查、子视口、UV、桌面和移动端兼容 | 导入、预览、公共视图或平台改动 |
| DigitalHuman | 人像着色、特殊透明顺序与道具投影 | 涉及这些路径时跑 Windows Vulkan 专项 |
| ScenePlayer | 检查场景能否脱离角色资产和 Agent 独立发布运行 | 场景包、资源加载、烘焙或公共渲染器改动 |

**架构原则。** 引擎负责把一个场景按指定视图画完。CharacterSample 选择内容、安排操作与验收路线，宿主管理更新、GUI、读回和呈现。新增效果由引擎管线执行，禁止在 Demo 的 `DrawFrame` 里继续堆叠 Pass。首轮沿用现有 RHI、Shader 包、帧内同步调用和 Agent 协议。完整 Render Graph 与独立渲染线程另行评估。

## 主验收 Demo 设计

### 一条完整的试玩路线

主场景是**堆场巡检**。角色沿用第三人称操作，从场站入口观察地形、吊机和货箱，走近货箱检查编号与涂装，再观察设备信标的粒子效果。F1 切换面板，选择跟随、入口、货箱、信标或全景机位。自动化通过 `demo.view` 选择机位，`index` 为 0 时恢复跟随。`demo.select` 按 `id` 切场，再选当前场景即可重置。

R1 用现有角色、地形、物理、P1 装配与 P2 材质搭出可玩路线，并接入局部粒子效果。关节姿态可先用既有装配能力验证。[P4 动作与声音设计](p4-procedural-motion-audio.md)中的门遇阻、四足 IK、事件和音频待相应模块交付后逐项接入，同一条路线即可验证新功能。保留原角色、输入与镜头，四足作为可选模式。

### 一个程序，多套可复现场景

使用 `--demo <id>` 指定场景。主场景控制内容量，压力场景独立加载，避免每次启动都生成千箱和大规模实例。

| 场景 ID | 复用的内容与用途 | 验收时实际检查 |
|---|---|---|
| `baseline` | 现有轻量角色、平地与跟随镜头 | 走跑跳、蒙皮、相机避障、检查点、旧 smoke 和姿态预览兼容 |
| **`station`** | 精简的[地形](../../tools/agent/examples/nordic_terrain.json)、[装配](../../tools/agent/examples/p1_cargo.json)、[带编号货箱](../../tools/agent/examples/p2_cargo.json)、小规模重复物件和一个局部粒子系统 | 出生点和贴地正确，角色与货箱投影可见，遮挡前后颜色和深度正确，改涂装后几何复用，恢复后继续行走 |
| `particles` | 单系统、固定机位和种子的 GPU 回归场景，和主场景共用同一套引擎实现 | 真积分、暂停不推进、重置可重放、外观刷新、遮挡及移除后资源释放 |
| `ridge` | [山脊实例场景](../../tools/agent/examples/nordic_boulder_field.json)，独立压力测试 | 固定机位检查 Hi-Z、LOD、间接绘制、溢出、冻结与 GPU 开关，见 1.1 |
| `depot` | [千箱场站](../../tools/agent/examples/p2_depot.json)，独立压力测试 | 验证 1,000 个放置项、材质目标质量和全景货箱区的亮度对比度。缓存与发布另用 P2 专项和 ScenePlayer |
| `rt-flat` | 仅角色和平地的 Vulkan 条件专项 | 能力满足时核对 RTAO、RTShadow 及其实际输出。在 `station` 验证存在地形时的阴影贴图回退 |

- **启动兼容。** 保留 `CharacterSample.exe`、`Character-*` 目录和现有 `--renderer`。无参数交互启动进入 `station`。无显式场景的旧 Agent、headless、`--smoke`、`--png` 和 `--pose` 继续用 `baseline`。现有离屏入口绕过 Agent，自动试玩用 `--headless --demo <id>` 启动 Agent 会话，避免把离屏测试当成可交互会话。
- **样例组织。** [DemoSession](../../source/sample/CharacterSample/DemoSession.h) 管理场景配置、机位和出生设置。HUD 展示当前场景与运行数据。自动化读取 `render.stats` 的 `pipeline`、`particles` 等字段，并用实帧检查最终画面。
- **内容与发布。** [场景配方](../../dev/data/sample/character/demos/)与依赖随构建一起复制，C++ 在载入场景时组装节点和实例。用 [CharacterSample.cmake](../../source/cmake/CharacterSample.cmake) 同步更新开发目录和发布包的 `assets`，核对 Shader 包、配方、贴图和依赖清单。复制到空目录后，交互启动不依赖源码树、Python、其他 Sample 或 Agent 服务。自动化仍使用外部 Python SDK。
- **切换与复位。** 保留 `/MainCamera`、`/SunLight`、`/Environment`、`/PostProcess`、`/Character` 五个锁定路径，示例只添加内容并按白名单更新宿主字段。先验证候选资源，失败保留当前场景。成功后按新场景重新绑定节点、物理、诊断和回调，清空输入、待消费模拟步、旧快照和失效的异步任务。重置恢复指定种子、时间、角色与镜头。用 `station → particles → station` 检查泄漏与串场。

### 新功能的验收要求

1. **提交可复现的内容。** 优先扩展现有停靠点。需要隔离的功能新增场景配置，注明依赖、启动方式、固定输入、可见效果、失败表现和降级条件。不要为单项效果新增可执行程序。
2. **同时交付两个层次的证据。** 引擎单测覆盖算法与边界。在 Demo 中增加一个人工可达的检查点和一个自动断言，至少验证一次与已有系统的交互。例如货箱换色后对照局部截图、几何复用统计和碰撞结果，暂停重画还要检查模拟时钟。
3. **按影响选择验证。** 日常跑轻量路线及改动对应的场景。改公共渲染器时补双后端和相关专项。只有某个平台或专用材质可验证的能力，注明原因并在对应宿主验收。压力测试单列，明确设备、画质和预算。
4. **将结果留给下一次回归。** 每个用例记录代码与资产版本、后端、场景 ID、种子、步数、机位、目标质量、状态断言、关键帧和失败原因。缺必需资产或预期功能未执行算失败。只有声明了能力前提的测试可标记跳过，并记录原因。

**以未来的 P4 箱门为例。** 在原有货箱旁新增“门前”机位。玩家开门时走进门的运动范围，门应停止，退出后门继续运动。自动化从同一个检查点回放输入，核对关节角度、角色位置、碰撞状态、门上编号和投影是否一起移动。暂停后连续截图，确认门没有继续转动。这样一次验收能同时发现动作、物理、材质、阴影与模拟时序的回归。

## 1. 迁移前的实测基线

以下沿用上版对 `1f7d042` 加当时工作区 P1、P2 改动的实测记录，供迁移时对照。表中包含现已删除的旧入口，数据仅用于迁移前后对照。

### 1.1 双后端帧记录

上轮用当时的 Windows Debug 程序分两轮启动独立无窗口进程。DX11 程序生成于 20:17，Vulkan 两轮分别使用 20:19 和 20:24 的程序。用 SDK 的 `rhi.capture_frame` 和 `render.stats` 交叉核对。下表压缩了重复的 Bloom 和 Hi-Z 层级，Pass 列按开始记录的先后排列，嵌套关系结合源码判断。

| 用例 | 观测到的关键顺序 | DX11 / Vulkan 绘制次数 |
|---|---|---|
| FBXViewer，1200×800，`material-uv.fbx` | FxaaScene → HdrSky → HdrOpaque 内生成 DirectionalShadow → Bloom → ToneMap → FxaaOutput | 17 / 17 |
| CharacterSample，1280×720，阴影贴图、RTAO 关 | SkinningCompute → DirectionalShadow → FxaaScene → HdrSky → HdrOpaque → Bloom → ToneMap → FxaaOutput | 18 / 18 |
| 同一角色程序加载[山脊场景](../../tools/agent/examples/nordic_boulder_field.json) | 蒙皮 → DepthPrepass → Hi-Z → GpuCullShadow → DirectionalShadow → GpuCullMain → HDR 与后处理 | 27 / 27 |

山脊相机在 (0, 0, 5)，看向 (0, 50, 5)。两端均报告 102,000 个实例，Hi-Z 剔除 100,000 个，可见 2,000 个，2 条间接绘制，溢出 0。数字只适用于这个固定场景。绘制次数用于发现路径变化，不能代替像素、动画、阴影或性能验收。

### 1.2 已复现的缺陷与需要验证的风险

**已经复现。** 两个后端各运行 ParticleViewer，20 万粒子、种子 42。全局暂停，重置后按 1/60 秒执行 10 步。第一次初始化不积分。以下操作期间，宿主的 `simulation.frame_index` 在首轮始终等于 12，模式始终为 `paused`，组件自身的 `paused` 保持默认 false。

| 操作后 | 粒子 `sim_time`（秒） | 返回结果 |
|---|---:|---|
| 单步结束 | 0.1500 | 正常 |
| 第一次截图 | 0.1667 | 正常 |
| 第二次截图 | 0.1833 | 正常 |
| RHI 捕获 | 0.2000 | 含 ParticleCompute |
| 查询 render.stats | 0.2000 | frame_unavailable |
| 执行 render.refresh | 0.2167 | frame_unavailable |

`source/sample/ParticleViewer/ParticleViewer.cpp` 的 `OnUpdate` 保存 dt，`OnRender → Draw(false)` 再消费它。[Windows 宿主](../../source/platform/windows/entry.cpp) 截图和诊断时只调用 OnRender，导致上次 dt 被重复使用。ParticleViewer 还没有发布场景诊断快照，所以刷新即使已完成绘制，仍返回失败。两轮各 6 个进程，error 日志计数和退出码均为 0，Vulkan 验证层开启，未发现 Validation Error。这也说明日志检查无法发现所有状态错误。

两轮原始帧记录、场景统计、粒子截图、汇总 CSV 和复测脚本保存在本机 `tools/out/architecture-check/Sample-Render-Baseline.zip`，未纳入版本控制。包内 `probe.py` 依赖旧 Debug 产物及 `ParticleViewer.exe`，仅供历史复现。新回归应在 CharacterSample 上重新采集，不能从旧发布目录借用文件。

**静态风险，尚未复现。**

- DigitalHuman 调用动态模型的 Prepare 和 DrawOpaque，但没有对应的主视图 GPU 剔除和 GPU 投影物绘制。引擎会跳过已由 GPU 批次接管的节点。需先测试两个同原型道具、显式 Instance 和投影，不能直接推定已经漏绘。
- [PostProcess::TryDrawFxaa](../../source/engine/Render/PostProcess/PostProcess.cpp) 可在调用 drawScene 后才因输出失败返回 false。外层重画时可能重复阴影准备、节点计数和绘制统计。需要故障注入区分进入回调之前和之后的失败。
- [SceneDiagnostics](../../source/engine/Render/Diagnostics/SceneDiagnostics.cpp) 的 refresh 当前检查是否已有快照。若上一帧成功，这次因 UV 模式、空视口或绘制失败提前返回，旧快照可能被当作本次结果。应校验本次请求是否发布了新快照。

以上是迁移前基线。DigitalHuman、移动端和硬件光追上轮仅审查源码。下文的新增接口与测试均为建议。

## 2. 各 Sample 的迁移依据

这一节记录迁移前的问题与取舍。旧路径和退役清单用于解释迁移范围，现行接口见第 3 节。

判断依据是代码掌握的信息。涉及设备、Pass 顺序、临时资源、通用场景组件和跨应用一致性的逻辑由引擎维护。需要知道具体演示资产、输入方式、窗口布局或美术规则的逻辑留给 Sample。只服务单一题材的绘制由可选扩展承接。

下表描述迁移前各入口的职责。第 2 节中的函数行号以 `d9c9b3c` 为准，便于回查旧实现。

| 职责 | CharacterSample | FBXViewer | DigitalHuman | ScenePlayer |
|---|---|---|---|---|
| 提取与相机 | 全屏，第三人称或自由相机 | 侧栏右侧子视口，含轨道相机回退 | 全屏，人像镜头 | 场景相机、自由移动 |
| 场景对象 | 蒙皮角色、动态模型、地形、无限地面 | 动态模型加外部 FBX | 动态道具加人像 | 发布场景的动态模型与地面 |
| 深度与 GPU 剔除 | 遮挡体、阴影、主视图，同帧 Hi-Z | 主视图，空 Hi-Z | 调用 Prepare，缺少显式剔除 | 阴影和主视图剔除 |
| 阴影 | 地形与实例、角色，条件光追 | 预览模型自阴影，含蒙版 | 2048 人像阴影加动态投影物 | 方向光贴图与视锥外投影物 |
| 色彩与后处理 | HDR，Lit 模式按设置启用 FXAA | 条件 HDR，部分表面在 ToneMap 后绘制，线框叠加在 FXAA 后 | HDR、FXAA、专用透明顺序 | HDR、天空、雾、可选 FXAA |
| 诊断 | 已发布，含地形、深度导出与 P2 | 已发布，含侧栏和外部模型 | 已接桥，缺 Publish | 独立运行报告，不要求 Agent |

### 2.1 CharacterSample 组织综合体验，渲染流程交给引擎

主入口为 [CharacterSample.cpp](../../source/sample/CharacterSample/CharacterSample.cpp)。迁移前 `DrawFrame` 从第 1149 行延伸到第 1559 行，同时承担资源、场景同步、绘制和诊断。当前版本只准备视图与姿态，调用公共渲染器并处理返回状态。

| 迁移前的入口 | 迁移到引擎 | 样例保留与兼容条件 |
|---|---|---|
| OnInitApp、OnShutdownApp、RebuildEnvironment、CreateCharacterProgram，203–339、769–840 | 环境资源创建和替换、天空与 IBL 绑定、标准蒙皮 PBR 参数、设备代次失效处理 | 初始环境、地面配方、资产路径和命令行偏好 |
| DrawFrame，1161–1199 | 统一提取、动态资源准备、地形准备和蒙皮调度。复用 [SkinnedModel](../../source/engine/Render/Characters/SkinnedModel.h) | 提供骨骼姿态和世界矩阵。保留 GroundOffsetZ 与朝向修正，不能直接换成节点原始矩阵 |
| TryInitRayTracing、DrawFrame，841–926、1206–1281 | 可选光追资源、BLAS 更新、TLAS、共享 GBuffer、RTAO、RTShadow 和降级原因 | 声明角色与平地几何。当前加速结构仅含这两者。出现地形就停用该路径，光追阴影回退阴影贴图 |
| DrawFrame，1283–1406 | 遮挡体剔除、深度预通道、Hi-Z、视锥外投影物、阴影与主视图剔除 | 提供跟随角色的阴影中心和范围。保留有无地形时 Z 方向的不同范围 |
| DrawFrame，1408–1556 | 地面与地形互斥、HDR、雾、可视化、合成、GPU 统计与诊断 | 提供角色节点 ID 和绘制数据。兼容 `character_skinned`、角色包围盒和纹理统计 |
| AttachAgent、SyncPhysicsFromScene、StepCharacterAndCamera，401–535、661–681、1114–1134 | 地形候选提交、物理同步、通用角色运动和物理相机查询 | 输入映射、跑跳动作挑选、冲刺视野、出生点、HUD 和演示脚本 |

[CharacterController](../../source/engine/Physics/CharacterController.h) 的输入、配置和可恢复状态已经与 [CharacterPhysics](../../source/engine/Physics/CharacterPhysics.h) 放在一起，保留无 Jolt 时的平面回退。行走与跳跃的参数由应用提供。[CharacterLocomotion](../../source/sample/CharacterSample/CharacterLocomotion.cpp) 的文件名匹配和具体动作状态机留在样例。角色检查点保留 `character_physics` 域和依赖恢复顺序。

### 2.2 FBXViewer 决定公共接口能否支持编辑器视口

| 迁移前的入口 | 下沉内容 | 保留与约束 |
|---|---|---|
| [PreviewController::Render](../../source/sample/FBXViewer/FbxPreviewController.cpp) 359–505 | 视口校验、场景提取、相机矩阵、统计与诊断发布 | UI 先算 sidebar、viewHeight，选定 UV 和骨骼取景。UV 页面或空视口仍清屏并跳过 3D 绘制 |
| [PreviewRenderer::RenderFrame](../../source/sample/FBXViewer/FbxPreviewRenderer.cpp) 718–861 | 蒙皮调度、动态模型准备、主视图剔除、条件 HDR、色调映射、FXAA 与回退 | 提供轨道相机回退、外部模型变换、材质与调试绘制。预览模型走线性或显示色空间由实际 Shader 决定 |
| RenderShadows、DrawModel，447–580 | 阴影资源、执行点、结果绑定和错误处理 | 样例提供受光条件、模型范围、子网格及透明度贴图和 cutoff。纯线框、纯色和顶点色保留原分支。通用动态模型暂不接收这张阴影 |
| [PreviewSession](../../source/sample/FBXViewer/FbxPreviewSession.cpp) 与 [FbxAnimation](../../source/sample/FBXViewer/FbxAnimation.cpp) | 可共享 ufbx 轴向、单位、轨道采样和过期结果校验。与 [FbxAnimationLoader](../../source/engine/Resource/FbxAnimationLoader.cpp) 对照后再合并 | 模型候选上传成功再换模、相邻动作扫描、严格关节路径匹配、路由预设、多 UV、归一化和选中状态 |

**必须保住四种绘制位置。** 线性材质进入 HDR 主体阶段。显示色空间表面在 ToneMap 后且 FXAA 前。线框 Overlay 和法线、切线在 FXAA 后。骨骼、操纵器及 ImGui 由上层布局并提交。纯线框与叠加线框是不同路径。

**相机写入要按字段区分。** UI 改曝光只提交曝光，不能顺带用旧 orbit 回写 Agent 设置的相机。场景恢复后重新绑定模型加载回调。预览用的 `FbxViewer::Scene` 继续表示导入数据，运行时节点、相机和灯光统一从 `Aurora::Scene` 读取。

[桌面入口](../../source/sample/FBXViewer/FbxPreview.cpp) 的 Agent headless 仍走交互布局，离线 RenderPreview 才关闭交互。[移动入口](../../source/sample/FBXViewer/MobileFbxViewer.cpp) 直接管理 Vulkan 和 Surface。复用控制器与公共渲染器，保留宿主对触摸、设备、GUI、读回、Present 的控制。

### 2.3 退役 ParticleViewer，保留粒子能力与测试

**不再为旧程序开发新功能或适配新渲染器。** 删除星系专用交互、独立命令行、CSV 基准入口和发布包。保留 `ParticleSystemComponent`、[GPUParticleSystem 与 ParticleRenderer](../../source/engine/Render/Particles/GPUParticleSystem.h)、相关着色器与通用 TextureGen 配方。星系参数、气体再生和轨道数值仅作为回归数据与测试逻辑，不成为主场景的业务规则。

#### 引擎改动

1. **模拟。** 把固定步累计、容量变化、初始化、重置与设备失效处理放在引擎。交互模式维持 1/60 秒固定步、最多 8 个子步和原余量上限。真实更新产生步请求，每个请求至多消费一次。全局暂停时只有显式 step 可以产生新步请求，组件自身暂停时禁止积分。外观变更可执行[零步长更新](../../dev/data/shader/dx11/galaxy-particles.cs.hlsl)。清除缓存 dt，禁止在截图、刷新、材质等待或 FXAA 重试时重放上次更新。
2. **场景接入。** [提取器](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp)目前只取首个粒子组件。首版显式限制单系统，发现额外系统时报出限制。传递所属节点 ID、世界矩阵和可见性。`station` 使用小规模、可独立开关的局部效果。多系统和通用特效编辑器留待另案，避免新增不可见的第二个系统。
3. **渲染。** [绘制器](../../source/engine/Render/Particles/GPUParticleSystem.cpp)原先关闭深度测试且采用 One/One 加法混合模式，[顶点着色器](../../dev/data/shader/dx11/particle-billboard.vs.hlsl)直接使用粒子中心。场景内要应用节点变换，使用当前视图的相机基向量，在 HDR 透明之后、Bloom 之前做加法绘制。开启深度测试、禁止写深度，退出后恢复状态。比较遮挡物前后和开关特效的截图，确认粒子不穿过货箱、角色和地形。
4. **诊断。** 报告节点、有效数量、初始化或积分次数、模拟时间、资源代次和绘制状态。沿用 CharacterSample 已有的场景快照接口，R2 再迁入公共报告。读取统计和刷新本身不能推进粒子时钟。

#### 先替换测试，再删除入口

| 旧覆盖 | 新归属与通过条件 |
|---|---|
| CTest 的 `ParticleViewer_dx11/vulkan` smoke | 新增引擎 GPU 测试，保留初始化半径和速度、Z-up、有限值、气体再生、暂停缓冲不变和可见像素检查。257 粒子积分 600 步，半径漂移不超过 1.5%。测试资源由自身目标声明 |
| [旧试玩](../../tools/agent/playthrough_suite.py)的确定性与调度 | `CharacterSample --demo particles` 加主验收套件的粒子用例。固定 1280×720、20 万粒子、种子 42，reset 两次各走 10 步，同后端无 UI 图像 MAE < 2，并比较粒子开关区域。用引擎 GPU 测试检查真实 ParticleCompute 与状态变化，取消“暂停抓帧必须出现积分”的断言 |
| 1.2 的时钟缺陷 | 保留首次初始化不积分的语义。10 步后约 0.1500 秒，连续两次截图、RHI 捕获、stats、refresh 后仍约 0.1500 秒，宿主帧号不变，refresh 返回新快照。再显式一步才增加 1/60 秒。另测组件暂停、暂停改外观及恢复 |
| 专用演示无法覆盖的集成问题 | `station` 检查节点移动、遮挡、后处理、暂停、切场与重置。粒子关闭时无遗留绘制、无旧 GPU 引用，其他透明物和 UI 状态不受影响 |

#### 退役提交的删除清单

- **源码与 CMake。** 删除 `source/sample/ParticleViewer/`、`source/cmake/ParticleViewer.cmake` 和 [主构建](../../source/CMakeLists.txt)的 include，移除旧 EXE、Assets、Publish 与 CTest 注册。保留共享 Shader。若新测试仍用密度图，由新目标显式打包 `dev/data/texturegen/clouds.json`，移除旧 `particle-clouds.json` 别名依赖。
- **构建与分发。** 在 [build_project.ps1](../../tools/build_project.ps1) 删除模块、标签、菜单项与合法键、Tests 依赖中的旧目标及其发布文件，补齐新 GPU 测试。用新构建目录和空发布目录验收，检查默认、显式模块、Tests 和发布清单均不再生成或寻找旧程序。
- **工具。** 移除[会话映射](../../tools/agent/agent_sessions.py)、[CLI](../../tools/agent/aurora_cli.py) 的 `--particle-viewer`、`--suite particles`、专用导入与帮助文字，删除旧试玩函数。`all` 调用新的主验收套件并覆盖粒子用例。更新参数解析、帮助、测试与失败提示，在迁移说明中给出替代命令。
- **文档。** 同步根目录 `readme.md`、`AGENTS.md`、[构建指南](../agent/skills/build-and-test.md)和总览的当前入口。旧记录明确标注历史版本。退出后保留的 `particles` 是 CharacterSample 场景 ID，不再代表可独立构建的应用。

### 2.4 DigitalHuman 用来验证透明绘制扩展

[DigitalHumanMain](../../source/sample/DigitalHuman/DigitalHumanMain.cpp) 的 OnRender 与 RunOffscreen 应共用同一场景入口。[DigitalHumanRenderer](../../source/sample/DigitalHuman/DigitalHumanRenderer.cpp) 的环境、HDRI 回退、法线逆转置、动态模型、阴影、合成和诊断进入公共路径。保留人像 profile、七种专用 Shader、镜头与灯光预设、材质 UI 和调试视图。

| 位置 | 人像贡献 | 不能改变的行为 |
|---|---|---|
| 阴影准备 | 皮肤、眼内及通用动态投影物 | 2048 分辨率，主体世界包围盒合并场景范围。[Hair Card 不作为普通实心投影物](../../source/sample/DigitalHuman/DigitalHumanModel.cpp) |
| 通用不透明物体前 | 皮肤 → 口腔 → 眼内 | 深度测试并写入，使用主体变换和法线矩阵 |
| 通用不透明物体后 | HairCore | 双面，维持现有深度与遮罩规则 |
| HDR 透明阶段 | 角膜 → 泪线 → 睫眉 → HairFringe | 预乘透明 One / InvSrcAlpha，LessEqual、只读深度。睫眉限 Lit，发丝边缘还需双遍开关，依次剔除正面和背面，离开时恢复状态 |

第一轮保留人像绘制代码在 Sample，通过有限的阶段接口参与。材质加载的颜色空间、Mip 和纹理缓存可以独立下沉。等第二个使用者出现后，再评估人像着色模块是否单独发布。当前 [CMake](../../source/cmake/DigitalHuman.cmake) 只配置 Windows Vulkan。

### 2.5 ScenePlayer、其他目录与反向依赖

- [ScenePlayer](../../source/sample/ScenePlayer/ScenePlayer.cpp) 原有独立的 Draw，包含场景提取、材质准备、剔除、方向光阴影、HDR 和 FXAA。[构建目标](../../source/cmake/ScenePlayer.cmake) 标记为 `EXCLUDE_FROM_ALL`。迁到无角色、无 Agent 的公共绘制入口，保留 `scene.json` 解析、自由相机、资源等待、离线提交、读回和运行报告。用 [P2 验证脚本](../../tools/agent/verify_p2.py)检查独立发布，防止引擎反向链接主 Demo。
- [RayTracer](../../source/sample/RayTracer/main.cpp) 是独立 Qt 入口，当前主构建没有对应目标。暂不迁移其 KDTree、材质和 UI，避免与 Vulkan 硬件光追路径混合。
- 旧粒子程序对 FBX 平台包装的依赖随删除消失。[TextureGen.cmake](../../source/cmake/TextureGen.cmake) 原先直接编译 [FBX 平台包装](../../source/sample/FBXViewer/FbxPreviewPlatformWin.cpp)，改用 `Aurora::GetExecutableDirectory` 和 `SaveFramePixelsPng`，删除跨样例 include 和源文件依赖。
- [GaUnitTests](../../source/CMakeLists.txt) 原先直接编译角色控制器并条件链接 ga_fbxviewer_core。角色移动单测随控制器下沉，确实依赖路由和预览导入的 CPU 测试独立成查看器测试，保持 CTest 的 cpu 标签和全部断言。
- 多个目标共享 ViewerShaderPacks。使用 [ShaderPackPaths](../../source/engine/Shader/ShaderPackPaths.h) 集中查找，保留 `fbxviewer*.shaderpack` 与 `texturegen*.shaderpack` 的现有文件名及移动端读取方式。后续再按产物清单决定是否分包。

## 3. 当前架构

### 3.1 由谁持有数据

```mermaid
flowchart TB
    H["平台宿主 · 输入、模拟、GUI、读回与呈现"]
    A["应用 · 场景选择、验收路线、控制器、UI 与视图策略"]
    S["Scene · 节点、组件、空间索引与配方"]
    U["SceneRuntime · 可选地形与物理同步"]
    V["SceneRenderer · 一次视图请求"]
    E["应用绘制扩展 · 专用几何、材质和绘制项"]
    D["场景资源 · 动态网格、地形、环境、蒙皮、粒子"]
    P["前向管线 · 光追、深度、阴影、剔除与主绘制"]
    C["帧合成 · HDR、Bloom、色调映射、FXAA"]
    R["现有 IRenderDevice 与各后端"]
    O["诊断适配器 · 当前帧、资源统计与可选导出"]
    H --> A
    A --> S
    A --> U
    U --> S
    A --> V
    A --> E
    V -->|提取| S
    V --> D
    E -->|贡献本帧数据| P
    D --> P
    P --> C
    P --> R
    C --> R
    V -->|完成一次请求| O
    O -->|可选| B["SceneAgentBridge / SceneDiagnostics"]
```

| 代码位置 | 实例归属 | 责任与禁止事项 |
|---|---|---|
| `Scene/SceneRuntime` | 每个活动场景按需创建 | 协调地形数据提交、碰撞同步与 Agent 挂钩。没有角色或 Jolt 的查看器无需为绘制创建世界 |
| `Render/Pipeline/SceneRenderer` | 首轮每个活动场景、设备代次一份 | 管理已有 Pass、环境和缓存。对外提供 Render、Reset 与可用能力。不可持有 Sample 类、节点路径或 ImGui |
| `SceneRenderer::State` | 渲染器内部，顺序固定、阶段可选 | 解析特性、安排各阶段和错误回退。蒙皮和粒子分别由 SceneSkinnedPass、SceneParticlePass 管理 |
| `Render/Pipeline/FrameComposer` | 每个渲染器一份 | 包装现有 HdrScene、PostProcess 和输出状态。接收已经准备好的绘制项，不推进模拟、烘焙、蒙皮和剔除 |
| `Render/Pipeline/SceneFrame` | 一次请求的栈对象 | 持有提取结果、实际启用特性、深度引用、外部提交项及计数。禁止跨场景编辑、跨帧或跨线程保存借用指针 |
| `FrameResult` 和 `SceneFrameObserver` | 值类型报告，发布时复制必要数据 | 由引擎收集实际执行情况，适配器投影到现有 SceneFrameInfo。渲染器无需 AgentServer 也能工作 |
| `sample/CharacterSample/` 下的场景清单与会话 | 每个 Demo 会话 | 选择配方、机位、路线和重置策略。只通过公共场景、模拟与渲染接口调用引擎，验收脚本从外部驱动 |
| `sample/*` | 跟随应用或当前模型 | 提供外部绘制项、视口布局、示例配置和业务回调。无需自行管理通用阴影、HDR、剔除或帧统计 |

依赖从 Sample 指向公共接口。跨平台渲染源文件登记在 [RenderSources.cmake](../../source/cmake/RenderSources.cmake)，其他共享源文件登记在 [EngineCoreSources.cmake](../../source/cmake/EngineCoreSources.cmake)。共享代码不引用 Windows 窗口、命名管道或 FBX 预览头文件。移动端仍沿 [Android](../../source/cmake/AndroidEngine.cmake) 与 [HarmonyOS](../../source/cmake/HarmonyEngine.cmake) 的源清单构建。仅桌面可用的 ShaderPack、TextureGenerator 和硬件光追资源由能力判断及平台编译条件隔离。

### 3.2 最小接口与调用约定

[SceneRenderer.h](../../source/engine/Render/Pipeline/SceneRenderer.h) 定义生命周期和每帧入口。[SceneFrame.h](../../source/engine/Render/Pipeline/SceneFrame.h) 定义请求、外部几何、可选观察者和返回值。静态场景只需提供场景和视图。下例省略设备创建和宿主的帧边界。

```cpp
// 初始化时调用一次，assets 与 scene 的生命周期覆盖 renderer。
Aurora::SceneRenderer renderer;
if (!renderer.Initialize(assets, scene, error))
    return false;

// 每个真实模拟步调用一次。暂停截图时跳过此调用。
renderer.Update(dt);

// 每次请求可独立指定视口和诊断接收端。
Aurora::SceneViewRequest view(width, height);
view.observer = observer; // 允许为空
const auto result = renderer.Render(scene, view);
if (result.status == Aurora::FrameStatus::Failed)
    error = result.stage + ": " + result.error;

// 设备关闭前调用 renderer.Reset()。
```

- **角色**在载入时调用 `PrepareSkin`，绘制时传入 `SceneSkin`。动作选择由应用负责，蒙皮和条件光追由 [SceneSkinnedPass](../../source/engine/Render/Characters/SceneSkinnedPass.cpp) 管理。
- **预览与数字人**通过 `SceneDrawSource` 提交投影物和绘制回调。可选位置为 `beforeDynamic`、`afterDynamic`、`transparent`、`display`、`overlay`。所有借用数据只在本次同步调用中使用。
- **诊断**仅在成功绘制后发布。跳帧和失败都不会推进快照序号。地形准备失败可标记为可恢复，允许宿主继续响应编辑和撤销。
- **资源**由 `RendererConfig` 指定模块、包路径、环境构造和地形同步回调。独立播放器无需角色模型、物理世界或 Agent。

### 3.3 一帧的固定顺序

| 阶段 | 输入与输出 | 调用约束 |
|---|---|---|
| 0. 宿主更新 | 真实模拟步 → 角色姿态、粒子步请求、相机与节点变换 | 截图、刷新、RHI 抓帧和材质等待均不生产模拟步。显式 step 在全局暂停时仍可驱动一次真实更新 |
| 1. 解析视图 | 帧缓冲尺寸、3D 矩形、布局、请求策略 → 有效相机与特性 | 宽高比使用视口尺寸，HDR 和 FXAA 目标用完整输出尺寸。无相机先解析回退，再做视锥提取 |
| 2. 提取与准备 | [场景提取器](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp)、动态模型、地形、蒙皮、粒子、外部对象 → 本帧有效资源 | 环境变化先建候选。Prepare 回写边界与统计。图形 Pass 外完成计算，按序消费待处理的真实模拟步，同一步只积分一次 |
| 3. 可选光追 | 蒙皮后的几何 → BLAS/TLAS → 共享 GBuffer → RTAO 和 RTShadow | 按输出分别记成功状态。AO 失败无需强制关闭已成功的阴影。光追阴影不可用时退回方向光贴图 |
| 4. 可选预深度 | 遮挡体剔除 → 地形和大型遮挡体深度 → 结束 Pass → 构建 Hi-Z | 仅使用当帧成功的深度与金字塔。冻结主视图时沿用当前冻结语义。子视口的采样坐标未验证前保持关闭 |
| 5. 阴影 | 包围盒、视锥外投影物、蒙皮与蒙版 → 阴影纹理 | [DirectionalShadowPass](../../source/engine/Render/Lighting/DirectionalShadow.h) 的 preRenderCompute 在 Pass 前执行，extraCasters 在 Pass 内只绘制。阴影结果必须在下一次 Render 或 Reset 前消费 |
| 6. 主视图剔除 | 最终相机和可用 Hi-Z → 可见流、LOD、间接绘制参数 | 阴影消费完参数后再执行主视图剔除，防止共用间接参数被覆盖。失败不得读取上一帧参数 |
| 7. 主绘制 | 地面或地形 → BeforeDynamicOpaque → 通用模型 → AfterDynamicOpaque → Transparent → Additive | 主体、蒙版、透明和加法分别绑定确定的状态。只有有效预深度允许共用外部深度并使用匹配的 LessEqual |
| 8. 合成与覆盖 | [HdrScene](../../source/engine/Render/PostProcess/HdrScene.cpp) 内完成天空、主绘制、Bloom 和 ToneMap，再绘显示色空间内容、解析 FXAA、绘 3D 覆盖 | FXAA 开启时 FxaaScene 包住 HDR 和用于显示的模型，FxaaOutput 才是最终解析。关闭 HDR 时沿用预览直绘分支 |
| 9. 完成 | 读取必要统计 → 成功后发布快照 → 宿主处理 GUI、读回和 Present | UI 不计入场景统计。截图是否包含 UI 由宿主决定。离线、移动与正常窗口各自沿用现有呈现规则 |

### 3.4 实现时最容易出错的六个边界

1. **区分模拟步、渲染请求与资源代次。** 宿主逐次记录实际模拟步，粒子按步长累计执行子步。P4 接入时沿用同一更新源。渲染用独立 requestId，重画不分配新 ID。角色或粒子重置、检查点恢复和设备重建都要清除待消费步。不要仅靠 `SimulationControl::FrameIndex()` 去重，Windows 在绘制完成后才调用 RecordAdvancedFrame。已公开的 render_serial 仍表示成功发布序号。
2. **P2 烘焙可以在暂停时推进。** 当前 [SceneDynamicRenderer::Prepare](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp) 依次处理 SurfaceBaker::Touch、Advance、更新槽位、同步 GPU 批次和 CPU 回退流。首轮保持整个 Prepare 一次调用。后续多视图需先汇总需求再推进一次预算。每次 `texture.wait` 循环可发出新的资源请求，保留 scope、代次、超时和过期检查，不允许单次 FXAA 回退再次 Advance。
3. **动态批次必须有唯一绘制路径。** 在 SyncGpuDriven 之前决定 CPU 或 GPU 归属。禁用 GPU 时要同步清除托管状态并准备 CPU 流。剔除失败时，仅允许使用已经有效的 CPU 数据或显式重建后再画，否则本帧失败。不能只跳过 ExecuteGpuCulling。保持遮挡体、阴影和主视图的计算与消费顺序。
4. **画面重试与统计分开。** FXAA 输出失败时只重复阶段 7–8 中可重放的绘制。重置该次尝试的节点 draws 和提交标记，统计只发布最终有效结果。RHI 原始捕获保留真实重试成本。区分输出目标失败和内部对象绘制失败，后者应直接报告。显式重绑 viewport、blend、depth、rasterizer 及必要资源，不能假定输出快照会恢复所有状态。
5. **资源必须在引用者之后释放。** 天空纹理的生命周期覆盖 HdrScene。环境重建时先构造新环境与依赖绑定，成功后一起切换，失败保留上次有效配置。若地面几何变化，检查关联 BLAS。设备代次变化时失效所有 GPU 缓存和深度导出回调。先解除诊断与回调，再释放 Pass、外部模型和依赖资源，最后由宿主销毁设备。
6. **场景同步与绘制职责分开。** 地形编辑依次准备候选高度场、验证物理绑定、提交、通知渲染与检查点，失败沿用原回滚机制。保持 [SceneAgentHooks](../../source/engine/Scene/Agent/SceneAgentBridge.h) 的 PrepareTerrainEdit、Flush 和纯 CPU 回退。先保留既有同步时点并验证同帧高度，再按已提交的数据版本消除重复同步。渲染器不能直接改变角色位置。

### 3.5 诊断与扩展如何接入

沿用 [SceneDiagnostics::Publish](../../source/engine/Render/Diagnostics/SceneDiagnostics.h) 的数据结构，逐步把收集逻辑从各 Sample 移出。先收集设备与管线事实，再合并专用对象事实，最后由可选的桥接适配器发布。没有 Agent 时不创建快照、不强制读回 GPU 统计。

| 结果 | 由谁提供 | 验收规则 |
|---|---|---|
| 相机与视口 | 提取器与 SceneViewRequest | `SceneFrameInfo` 包含 left、top、width、height，投影、反投影、屏幕包围盒共用同一矩形 |
| 功能状态 | 渲染计划与执行结果 | 区分设备支持、视图请求、实际启用和回退原因。例如 FBX 可支持计算剔除，但本帧没有 Hi-Z。保留旧字段含义，扩展信息优先放在 full |
| 节点事实 | 通用绘制器与各绘制来源 | 保留 `fbx_preview`、`character_skinned`。人像提交主体的 draws 和世界边界，粒子单独报告系统、有效数量、步数和模拟时间，不能伪装成网格三角形 |
| 纹理与地形 | 动态缓存、蒙皮、地形和 P2 | 复用 SurfaceStats、纹理字节和地形进度，标明共享资源计数范围。通用挂钩提供 PreviewTexture、SurfaceTool 和 Bake，具体模型加载与恢复仍由应用实现 |
| GPU 统计与深度导出 | 剔除、Hi-Z 与诊断适配器 | 明确异步和精确读回。一次性请求即使跳过绘制也要释放。导出检查设备代次、请求 ID 与当帧有效性，杜绝回调引用已释放的 Pass |
| 失败与跳帧 | FrameResult | refresh 和 texture.wait 要求本次成功发布。失败时保留可识别的上一帧供排障，不能把旧帧回复为本次成功 |

## 4. 三阶段实施计划

每个阶段交付一个可独立验证的结果。各入口迁移前记录原有画面、Pass、输入和测试结果，通过后随即删除重复代码与临时开关。基线采集和清理随迁移完成。

### R1　CharacterSample 接管主验收，退役 ParticleViewer

- **主场景与工具。** 在 [CharacterSample](../../source/sample/CharacterSample/CharacterSample.cpp) 增加 `--demo`、场景选择、重置、固定机位和资源打包。交付 `baseline`、精简 `station` 与 `particles`。新增 `tools/agent/verify_demo.py`，复用[角色试玩](../../tools/agent/playthrough_suite.py)的输入与检查点操作。CLI 在检查 `--fbx-viewer` 前分派 `demo`，缺资产、未知场景或回归失败返回非零退出码。
- **粒子迁移。** 把固定步调度、节点变换、深度测试和统计移入引擎，通过角色现有 HDR 入口接入。按 2.3 节迁移 CPU、GPU 和实景测试。双后端通过后删除旧程序、构建目标、发布与工具入口。

**验收**　只提供 CharacterSample 发布包即可独立试玩和自动验收。DX11、Vulkan 均通过粒子积分、暂停、重置与遮挡检查。旧角色输入、姿态、smoke、Agent 和检查点兼容。全新构建和发布不再依赖 ParticleViewer。

### R2　引擎接管渲染，综合 Demo 成为默认入口

- **公共渲染。** 统一 SceneViewRequest、FrameResult、诊断发布和 FrameComposer。先用角色和 FBX 子视口验证帧接口，单独对照 FBX 阴影前移的结果。将场景提取、动态资源、地形、蒙皮、深度、阴影、剔除、条件光追及回退迁入 SceneRenderer。粒子并入 Additive 阶段，删除 R1 的临时调用。
- **综合场景。** 补齐 `ridge`、`depot`、`rt-flat`，验证压力场景与能力回退。主路线通过后切换默认场景。普通交互启动进入 `station`，旧自动化继续使用 `baseline`。

**验收**　CharacterSample 的绘制入口只提交场景、视图、姿态和 UI。验证子视口投影、跳帧诊断、离视锥投影物、GPU 开关、冻结恢复和地形光追回退。FXAA 故障重试不重复推进模拟、烘焙或统计。默认场景有问题时可单独切回 `baseline`。

### R3　其他宿主复用公共管线，验证引擎独立性

- **并行迁移。** ScenePlayer 验证无角色、无 Agent 的独立发布。FBXViewer 接入外部几何、材质、蒙版与覆盖绘制，本次验证桌面。DigitalHuman 核对实例、投影、透明顺序与状态恢复。各宿主分别对照迁移前记录。
- **消除反向依赖。** 将通用角色移动、地形物理同步、Shader 包查找和共享测试移出 Sample，补充只链接引擎的最小场景测试，把新功能验收要求写入开发指南。

**验收**　P2 场景包能在空目录独立运行。FBX 的换模、UV、线框通过桌面专项验证，人像在 Vulkan 下完成画面对照。最小程序无需 Sample 头文件即可绘制带阴影的 HDR 场景、截图和获取诊断，关闭 Agent 后仍可渲染。

P4 功能按自身进度接入主 Demo，复用同一套模拟步、物理世界和恢复顺序。R1 的交付无需等待 P4。

## 5. 验收矩阵

**2026-12-27 Windows 验收记录。** DX11 和 Vulkan 的 Release 构建、CPU 与 GPU CTest 共 34 项全部通过，六个场景在两个后端分别通过。SDK 和命令行实景回归中，Vulkan 通过 85 项，DX11 通过 84 项并按设计跳过 Vulkan 数字人专项。FBX 联合试玩、RHI、跨后端比较和 ScenePlayer 空目录发布验证均通过。Vulkan 未发现验证层错误。移动真机不在本轮范围。原始日志与截图索引位于本机 `tools/out/demo-refactor/pc-validation.md`，不纳入版本控制。

### 5.1 主入口与执行频率

`--suite demo` 主套件只需对应后端的 CharacterSample 发布包和外部 SDK。省略 `--scenario` 时跑日常检查，指定场景时只跑该项，便于定位失败。示例路径沿用现有 Windows 发布目录。

```powershell
# 日常主验收，分别使用两个后端的程序
python .\tools\agent\aurora_cli.py verify --suite demo --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\demo_vk
python .\tools\agent\aurora_cli.py verify --suite demo --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\demo_dx11

# 隔离复现暂停和粒子重置问题
python .\tools\agent\aurora_cli.py verify --suite demo --scenario particles --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\demo_particles_vk
```

| 频率 | 需要跑的内容 | 产出 |
|---|---|---|
| 日常功能改动 | `baseline` 快速检查、`station` 的走动与定点检查、受影响的功能场景。R1 起加入短粒子暂停回归 | 标明每项通过、失败或跳过，失败附场景、机位、输入序列与首个异常 |
| 修改公共渲染、输入或状态机 | 对应构建、CPU 单测、GPU smoke 和主 Demo 实景，公共路径跑双后端。补受影响的 FBX、数字人或移动专项 | 固定步截图、可见性与 Pass 记录、模拟和恢复断言、后端日志 |
| 大场景、性能或发布改动 | `ridge`、`depot`、适用的 `rt-flat`，发布用 [P2 验证](../../tools/agent/verify_p2.py)。发布前汇总双后端结果 | 资源和时间分布、压力用例统计、空目录运行报告。性能计时与截图读回分开 |

既有 `playthrough` 保留 FBX 与角色联合回归，`rhi` 和 `cross-backend` 保留各自用途。更新 `all` 时明确校验所需的角色和 FBX 程序，缺少主 Demo 不能悄悄略过。日常 `demo` 不依赖这组兼容入口。

### 5.2 各专项的验证责任

| 验收对象 | 可复用入口 | 应覆盖的断言 |
|---|---|---|
| 基础构建与 CPU | [构建指南](../agent/skills/build-and-test.md)、GaUnitTests、TextureGraphCPU、AssetIngestTests | 视口溢出、策略降级、模拟步消费、场景重置与生命周期。拆分测试后核对用例覆盖 |
| 主 Demo 与粒子 | CharacterSample、demo 套件和粒子 GPU 测试 | 检查点、撤销、重载、重复切场、真实积分和暂停重画。粒子消失或错误穿透时，即使背景非黑也应失败 |
| Windows 双后端 | [FBXViewerSwitchTest](../../source/sample/FBXViewer/FbxPreviewSwitchTest.cpp)、CharacterSample、TextureGen、Vulkan RHI 专项 | Pass 名与顺序、Compute 位置、实际绑定与最终像素。缩放、设备重建、资源失效及 FXAA 输出失败 |
| FBX 与角色 | CLI 的 playthrough、rhi、cross-backend，[场景诊断](../../tools/agent/tests/test_scene_diagnostics.py)、[管道测试](../../tools/agent/tests/test_windows_pipe.py) | 侧栏与非零 top、屏幕坐标往返、UV 跳过、蒙版与线框、暂停刷新和截图 |
| M0–M2 | [扫描摄入](../../tools/agent/tests/test_asset_ingest_runtime.py)、[地形路线](../../tools/agent/tests/test_terrain_integration.py)、[剔除专项](../../tools/agent/tests/test_gpu_driven_culling.py) | 地形与碰撞同版本，精确与异步统计分开，深度导出不跨帧，GPU 关闭、恢复和冻结不漏绘 |
| P1、P2 与独立发布 | [装配实景](../../tools/agent/tests/test_prefab_integration.py)、[材质事务](../../tools/agent/tests/test_surface_runtime.py)、[P2 发布方案](p2-procedural-materials.md) | 换色不重建几何，重画不重复 Advance。预览升级、失败保旧、代次过期、离屏等待、正常烘焙无工具读回，ScenePlayer 无角色资产依赖 |
| 数字人 | DigitalHumanSample_vulkan、固定相机 `--render` | 透明顺序、状态恢复、双实例、GPU 开关和投影 |
| 移动 | [Android](../agent/skills/android-device-testing.md)、[HarmonyOS](../agent/skills/harmonyos-device-testing.md) 真机套件 | 生命周期重建、触摸、暂停截图、无重复 Present、无桌面专用链接依赖。仅编译通过时明确标为未测设备 |

退役后的 Windows 常规构建模块建议选 `Engine,CharacterSample,Tests`。联合回归按需追加 `FBXViewer,TextureGen`，Vulkan 人像专项加 `DigitalHuman`，发布验证显式构建 ScenePlayer。检查实景进程退出码与 `logs.query(min_severity="error")`，期望均为 0。Vulkan 开启验证层，并核对 stdout、stderr 无 `Validation Error`。无 Agent 的独立播放器核对进程、报告和输出图。已知缺失的外部资产单列，确认零新增失败。

**图像与性能的判断方法。** 迁移前先在同设备、同后端、同画质重复采样，取得自然波动范围。固定步、固定机位，等待 P2 目标质量完成，再比较场景图、深度图和重点区域。单独记录首次可操作时间、稳态 CPU/GPU 时间、P95、绘制次数、读回、纹理与临时资源峰值。采集证据时的同步读回不要混入性能计时。对未预期的差异逐项归因，不以更少的 Draw Call 或更高的帧率掩盖漏绘。

**最终判据。** 新功能可以沿着“引擎实现 → 场景配置 → 人工体验与自动回归”交付，不需要再造一个查看器。开发者只启动 CharacterSample 就能验收主要系统及其组合行为。粒子能力有独立 GPU 断言和真实场景证据，构建与发布不再需要 ParticleViewer。其他宿主通过公共接口复用管线，新应用无需复制任何 Sample 的 DrawFrame。
