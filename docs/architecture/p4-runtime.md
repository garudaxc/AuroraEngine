# P4 动作和音频接入

[技术选择](p4-design-review.md) · [动作接口](../../source/engine/Motion/Motion.h) · [音频接口](../../source/engine/Audio/Audio.h) · [综合用例](../../tests/P4Tests.cpp)

P4 从 `d9c9b3c` 独立开发，在临时程序完成验收后移除了该程序。合入主线后，使用综合 Demo 的 [inspection 场景](../../dev/data/sample/character/demos/inspection.json) 体验功能。只有该场景挂载 [InspectionSession](../../source/sample/CharacterSample/InspectionSession.cpp)，由它共用宿主物理世界，驱动动作、角色、相机和声音。离开场景时注销命令、释放设备和运行时。

## 在 CharacterSample 试玩

在左上角场景菜单选择 `inspection`，也可启动时指定 `--demo inspection`，或在 dev 会话调用 `demo.select`。从人形开始，靠近箱门按 **E** 开关门，移动中可反向。按 **Tab** 切换到四足，**W / S** 前进或后退，**A / D** 转向。沿初始方向可走过金属坡道并在断沿停下。**R** 重载本场景。相机下拉菜单包含跟随视角、全景、箱门、巡检机和坡道机位。

`demo.status` 可查询当前操控对象、模拟 tick 以及人形右手和左脚 IK 权重。检查点同时保存演示场景及机位、角色运动与动画混合、巡检运行时、IK 和音频游标。原有交互默认场景仍为 `station`，Agent 和无界面默认场景仍为 `baseline`。

## 先运行基本验收

Windows 上从仓库根目录构建，DX11 将后端改为 `DX11`，构建路径去掉 `Vulkan\`。

```powershell
.\build.bat -Modules "CharacterSample,Tests,AudioProbe" -Config Debug -Backend Vulkan
ctest --test-dir intermediate\windows\Vulkan\Debug -R '^P4Tests$' --output-on-failure
python -B tools\agent\aurora_cli.py verify --suite demo --scenario inspection --renderer vulkan --character-sample .\Binaries\Character-vk-debug\CharacterSample.exe --out-dir tools\out\inspection_vk
python -B tools\agent\aurora_cli.py scene expand --file tools\agent\examples\p4_motion.json --output tools\out\p4.batch.json
```

P4Tests 从仓库读取配方和合成音效，默认无需 GPU 窗口、外部音频文件或声卡。Python 只用于外部编排。`GA_ENABLE_AUDIO=OFF` 关闭混音器、设备与 AudioProbe，场景仍可读写 AudioSource，仍产生逻辑动作事件。Agent 开关独立。

## 给一个场景接入动作

1. 用已有的 `Scene` 和初始化后的 `PhysicsWorld` 构造 `Motion::Runtime motion(scene, physics, seed)`。按地形需要配置地面。测试缺口时要关闭默认无限地面，避免填平断沿。不要为每个关节创建世界。
2. 挂好下表中的回调，场景加载后调用 `motion.Sync(error)`。每次模拟更新仅调用一次 `motion.Advance(dt, explicitStep, error)`，传入已经换算过时间倍率的模拟秒数。检查返回值和错误串。固定 60 Hz，普通帧最多追赶 8 步，超额秒数见 `dropped_s`。显式步进处理完整时间。零时长只同步场景，无脚步或锁扣。
3. 以 `motion.Anchor(id, "", transform)` 读机身最终世界姿态，用关节路径或插槽名代替空字符串读局部件的世界姿态。场景根记录作者放置点，巡检机移动时以运行时姿态作为相机跟随目标。每个渲染帧消费最近提交的变换和骨架矩阵，截图或刷新时不再推进。
4. 需要 Agent 的宿主在服务器存活期间持有 `Motion::Commands(server, motion)` 和可选的 `Audio::Commands(server, sound.mixer)`。销毁时先注销命令和检查点，再释放场景音频、动作、物理世界及场景。命令头文件为 [MotionAgent.h](../../source/engine/Motion/MotionAgent.h) 和 [AudioAgent.h](../../source/engine/Audio/AudioAgent.h)。

| `motion.hooks` | 宿主工作 |
|---|---|
| `collectActors` | 每步开始提供外部角色的节点 ID、胶囊底点、半径、总高。Jolt 虚拟角色不会自动成为箱门扫掠的障碍。 |
| `manualInput` | 仅在没有生效的 Agent 指令时采集所选对象。键盘焦点有效时，用 `input = Motion::KeyboardDrive(keys)` 读取 W/S 前后和 A/D 转向，也支持方向键。切换对象时释放旧输入。 |
| `updateActors` | 门和四足完成移动后推进宿主控制器、基础动画与 IK，再更新相机。回调给出当前胶囊，外部角色也要拒绝向四足胶囊内部移动。 |
| `servo`、`onEvent` | 将伺服参数转发给 `sound.Servo`，将提交后的事件转给 `sound.Event`。不要再轮询事件历史播放同一个声音。 |
| `afterTick` | 用最终相机计算 `Audio::Listener` 的位置、前向、右向和速度。调用 `sound.Tick(listener, offline, error, &motion)` 一次。场景切换或相机跳变时重置速度。 |

### 装配、驱动和场景操作

[工业箱](../../tools/agent/examples/p2_cargo.json) 提供 `cargo_box` 和单件 `/Cargo`。[P4 配方](../../tools/agent/examples/p4_motion.json) 提供原创巡检机、`cargo_motion` 和 `patrol_motion`，自身不创建场景。下面的 Python 片段假设宿主已接入运行时，`client` 是已暂停的 dev 会话，`/Walker` 初始位置下有约一米见方的静态地面。

```python
from pathlib import Path
from aurora_client import scene_operations

assets = Path("tools/agent/examples")
ops = scene_operations(assets / "p2_cargo.json") + scene_operations(assets / "p4_motion.json")
ops += [
    {"op": "bind_motion", "node": "/Cargo", "motion": "cargo_motion"},
    {"op": "spawn_prefab", "asset": "patrol_unit", "name": "Walker", "position": [0, 0, 0]},
    {"op": "bind_motion", "node": "/Walker", "motion": "patrol_motion",
     "values": {"look": 0.3, "extend": 1}},
    {"op": "set_motion_controls", "node": "/Cargo", "values": {"open": 1}},
]
client.scene_batch(ops)
client.step(1, 1 / 60)
status = client.motion_status()["result"]
walker = next(x["instance_id"] for x in status["instances"] if x["asset"] == "patrol_motion")
client.motion_input(walker, forward=0.65, turn=0.2, ticks=90, epoch=status["epoch"])
client.step(90, 1 / 60)
print(client.motion_inspect(walker, detail="full")["result"]["gait"])
```

- `define_motion` 接收 `name` 与 `definition`。控制量按 `range` 归一化，`curve` 的横坐标从 0 到 1 递增，再应用 `map_deg` 或 `map_m`。响应为 `linear`、`smooth`、`spring`。场景目标通过 `set_motion_controls` 编辑，可撤销。临时输入使用 `motion.input`，按 tick 生效，重叠时取最后提交的有效命令，`motion.release` 清除该实例的排队输入。
- 仅给单件或从阵列抽出的单件绑定动作。只允许正的均匀缩放，机器人出生姿态要求单位缩放和 Z 向上。绑定期间直接改角度、滑轨位移或实例分布会失败，先 `unbind_motion`。`motion.validate` 单独检查定义，绑定时再核对实体关节、限位、锚点、碰撞形状和重复写入。
- 箱门须有独立的实心盒代理。扫掠对自身装配过滤，保留其他物件与外部角色胶囊。受阻停在已确认的安全角并保留目标，可以反向。`settled_closed` 在离开关门阈值后布防，回到静止区连续稳定才发一次。多级传动碰撞链、运动平台与刚体推挤不在首版范围。
- 四足机身由 Jolt 虚拟角色推动。先探测移动前缘与落点，按支撑范围收步。每次抬一腿，支撑点锁在世界空间，机身拟合支撑面。每条腿为 Y 轴髋关节和三段 X 轴铰链，两段骨长沿局部负 Z。腿负责视觉接地，不承重。碰撞体可设置 `surface_id` 选择脚步变体。
- `motion.inspect` 给出控制目标、门角、阻塞体和步态。`detail=full` 附关节、锚点、足锁、滑移和穿透。`motion.preview` 在副本上采样驱动曲线，不包含扫掠。`motion.events` 使用 `epoch`、`cursor` 读取，出现 `gap` 时重新建立基线。事件顺序与种子来自实例、来源和逻辑序号。

### 人形适配

使用 [HumanoidPose](../../source/engine/Motion/HumanoidPose.h) 绑定同一骨架上的右上臂、前臂、手和左大腿、小腿、脚，按父子顺序提供精确名字或完整骨骼路径。每个模拟步先更新 `AnimationBlender`，再用角色真实世界矩阵、世界手目标、肘部极向量、朝向、接地状态和权重调用 `HumanoidPose::Update`。渲染把 `Matrices(blender)` 交给现有蒙皮通道。权重为零时使用基础动画。

通用 [MotionPose](../../source/engine/Motion/MotionPose.h) 也提供有限位的 `Aim` 和 `TwoBone`。可达性、残差及极向量回退可从 `Limb` 取得。根运动、动画选择和玩家交互由宿主控制。

## 独立音频和发布

[音频目录](../../dev/data/audio/catalog.json) 直接提供 `metal_latch`、`servo`、`footstep`。`Audio::Mixer` 可以单独使用。需要自动声源、动作事件和遮挡时，创建 [SceneAudio](../../source/engine/Audio/SceneAudio.h) 并使用其 `mixer`。一次只挂载一个目录，外部声音和程序化配方可合并在同一份清单中。

### 内容导入

下例中的 `room.flac` 和 `line.wav` 由项目提供，发布路径需尚未存在。将引擎的程序化配方复制到工作库之后继续摄入，可避免修改内置目录。

```powershell
New-Item -ItemType Directory -Force tools\out\soundlib\audio
Copy-Item dev\data\audio\catalog.json tools\out\soundlib\audio\catalog.json
python -B tools\agent\aurora_cli.py audio ingest --src room.flac --library tools\out\soundlib --id room --load stream
python -B tools\agent\aurora_cli.py audio ingest --src line.wav --library tools\out\soundlib --id line --load resident
python -B tools\agent\aurora_cli.py audio package --library tools\out\soundlib --out tools\out\sound.zip
```

- [摄入工具](../../tools/agent/audio_library.py) 调用 AudioProbe 实际解码、核对帧数和跳转能力，记录格式、源采样率、峰值和内容摘要。支持 WAV、FLAC、MP3，单声道或双声道，8–192 kHz。`--loop-frames BEGIN END` 指定源 PCM 帧的左闭右开区间。默认使用与剪辑同名的 Cue。`--replace` 允许替换已有 ID。
- `Mixer::Mount` 接收本地 `audio/catalog.json`、发布目录中的同名文件或 ZIP 文件。`audio package` 输出路径以 `.zip` 结尾时直接发布 ZIP，其他路径输出目录。重复的 `--cue` 限定入口。`tools/package_scene.py --audio-library <库>` 收集场景中 AudioSource、绑定动作的事件、伺服和脚步依赖。用 `--audio-cue` 补充动态播放的 ID。
- ZIP 中的 `audio/` 条目使用 STORE。挂载时 MiniZip 读取目录和清单，解码器使用有边界的 64 位文件区间。整条压缩或加密的音频需重新打包。内容文件保留原编码，无需解压整个发布包。输入文件在使用期间应保持不变。更新内容可通过 `Reload` 挂载新版本，检查点要求资产版本相符。
- `auto` 在解码后立体声 float PCM 不超过 512 KiB 时常驻。`resident` 强制常驻，单个目录预算 64 MiB。常驻剪辑和程序化图在挂载时准备，宜在加载阶段完成。`stream` 每个活动流一条解码线程，每个窗口约 250 ms，至少 4096 源帧。每个混音器最多 64 个声源、8 条流，超出时按优先级、当前电平和句柄选择替换对象。
- 程序化配方为有向无环图，支持 `sine`、`noise`、`gain`、`envelope`、`lowpass`、`pitch`、`delay`、`mix`。每图最多 48 节点、5 秒，并受总工作量限制。短循环由预合成 PCM 和游标实现。相同种子及表面类型选择相同变体。

### 播放与空间化

`Audio::Request` 指定 Cue、可选标签、源位置、朝向、速度、增益、变调、延时和循环。`Play` 成功后返回非零句柄。`Seek` 使用源 PCM 帧。`Crossfade` 返回新句柄，时长使用 48 kHz 输出帧。`Pause`、`Stop` 和 `Change` 操作单个声源。`SetBus` 支持 Master、SFX、Music、Dialogue、Ambience、UI。用稳定标签和 `Find` 在恢复后获取新句柄。

把 `AudioSource` 加到普通节点可自动播放。挂在运动件根节点时，可以把 `anchor` 设为 `sensor.head` 一类的插槽。单声道空间声采用距离衰减、等功率声像、方向锥和径向速度多普勒，立体声空间化须显式设置 `downmix: true`。提供物理世界时每 6 步最多进行 4 次遮挡射线查询，跳过听者、自身代理及触发器，遮挡平滑地降低增益和高频。

| 场合 | 约定 |
|---|---|
| 交互播放 | `OpenDevice` 请求 Windows WASAPI。宿主按模拟时钟推进，`SetOutputRate` 同步倍率，`PauseOutput` 通知暂停与恢复，包括不调模拟更新的暂停帧。设备消失后空输出继续，宿主可再次调用 `OpenDevice`。 |
| Headless、显式步进 | 不打开设备，`Tick(true, error)` 每步处理 800 个立体声帧。严格模式等待流送，有超时和解码错误报告。实时模式遇到欠载时记数、补静音，随后从当前逻辑时间淡入。 |
| 离线输出 | `Render` 在副本中渲染单个 Cue。要录制整个混音，使用 `Mix(frames, dst, true, false, error)` 代替该时段的 `Tick`，再调 `WriteWav`。`audio.preview` 返回电平，`audio.export` 写 WAV，`audio.audition` 走独立的短试听输出。 |

[设备和解码适配](../../source/engine/Audio/AudioBackend.cpp) 采用 [miniaudio 0.11.26](../../source/ThirdParty/miniaudio/README.md)。静态编入设备与解码部分，保留上游授权。总线、重采样、混音、声源调度和流送由引擎负责。解码线程不读 Scene，设备回调只消费预混 PCM 并按设备速率输出，回调内不访问文件、不查询物理世界。

## 保存与恢复

场景文件保存装配、动作定义、绑定、控制目标和音源配置。编辑撤销使用作者状态。需要从运动中途继续时，通过 `CheckpointRegistry` 保存模拟状态。

1. 场景、模拟设置由 Primary 域还原。建议把互相依赖的角色和 P4 状态放进同一 Dependent 回调，避免依赖域名字典序。无额外依赖时也可以直接注册 `Runtime::Checkpoint()` 和 `Mixer::Checkpoint()`。
2. 先恢复 `motion.Capture()` 对应的 `Restore`，它会核对关节和代理、重建运动学门、再刷新四足接触。宿主随后恢复角色控制器、动画状态机、[BlendCheckpoint](../../source/engine/Animation/BlendCheckpoint.h)、`HumanoidPose` 和相机。动画剪辑用稳定的 `ClipTable` 键，IK 在恢复后以零增量重新求姿态。
3. 使用 `SceneAudio` 时要保存和恢复它的完整状态，包含节点跟踪和混音器。独立混音器只需 `Mixer::Capture/Restore`。流重新定位和预读，保留分数游标、渐变、过滤器、空间与总线状态。设备缓冲和旧句柄作废。清除未记录的实时键盘输入，刷新 Agent 代次。
4. 注册表在修改前捕获参与恢复的域，任一域失败时先回滚主域，再按依赖顺序回滚其他域。若回滚也失败，宿主应保持暂停并显示错误。

回放适用范围为同构建、相同资产、确定性物理设置、相同固定步长与输入序列。交互模式的渲染帧号、设备延时、线程完成时刻、生成节点和物理句柄不参与逻辑比对。

## 首轮验收边界

- 综合用例覆盖箱门遇人停转、反向、清障续行、锁扣去重、滑轨曲线、四足边缘停步、IK、动画交叉混合及恢复失败回滚。音频开启时还覆盖程序化声音、空间参数和 PCM 恢复。
- 独立巡检程序验收覆盖键盘注入、Agent 转向、障碍物、15° 斜坡、缺口、机身挡板、声源跟随、真实人形右手和左脚、运动中的检查点。临时宿主和启动脚本不随引擎交付。
- 外部三格式流送使用独立生成的非音乐测试信号，在目录和直接 ZIP 挂载下检查定位、循环与双流过渡。WASAPI 只验证打开设备和提交，不代表主观听感评审。并发压力、设备热拔插和移动平台留待后续。

本机 MSVC 19.29 的 DX11 Release 对照关闭了 Agent。相同测试目标关闭音频为 3,092,480 字节，开启音频为 3,459,584 字节，相差 367,104 字节。差值包含额外的测试代码。独立 AudioProbe 为 467,968 字节。实际应用以链接到的功能和构建选项为准。
