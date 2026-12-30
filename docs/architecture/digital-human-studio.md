# DigitalHuman 交互棚拍

在 Windows 上双击 `Binaries/DigitalHuman-vk-release/DigitalHumanSample.exe`。默认加载科幻女孩，显示静态机位和对焦面板。主视图采用 Vulkan。

## 构建与启动

在工程根目录运行以下命令。

```powershell
.\build.bat -Modules DigitalHuman -Config Release -Backend Vulkan
$exe = ".\Binaries\DigitalHuman-vk-release\DigitalHumanSample.exe"
& $exe
```

默认入口按可执行文件位置查找工作树的 `dev/data/sample/digitalhuman/girl/girl.json`，也可从当前目录查找相同的相对路径。指定其他完整的棚拍配置可用 `--asset PROFILE.json`。角色包保存在 Git 忽略目录，发布只复制程序和着色器包。新克隆需要单独提供有使用权的本地资产。旧胸像配置、直接传入 GLB 以及旧版 `--camera`、`--preset` 参数已移除。

## 相机和对焦

| 操作 | 效果 |
|---|---|
| 数字键 1–6，或点击 Camera 下的编号 | 切换六个静态机位，立即应用该机位的构图与焦区。Lock lights 保留当前灯位。 |
| 左键拖动、中键拖动、滚轮 | 围绕角色旋转、平移、缩放。拖动控件时不移动相机。 |
| F，或 Autofocus / Manual | 自动模式在相机移动后跟随角色。手动模式固定当前对焦距离，拖动 Distance 或 Ctrl 加单击输入米数。 |
| Focus offset、Depth blur、Exposure | 自动对焦偏移 ±10 厘米，虚化倍率 0–2，曝光偏移 ±3 EV。虚化倍率为零时关闭景深。 |
| R / Reset view | 复位当前机位与对焦距离，保留镜头调节项。 |
| Reset lens | 复位当前机位，恢复自动对焦并清除偏移、虚化倍率和曝光的修改。 |
| H、面板右上角箭头 | 隐藏或显示面板，或将面板收为快切栏。小窗口默认显示快切栏，点击 Shot 可展开。 |
| Material controls | 调整皮肤、角膜、瞳孔和头发，检查材质通道。 |

[SurfaceFocus](../../source/engine/Render/PostProcess/SurfaceFocus.cpp) 为静态主体建立局部空间三角形 BVH。样例复用已加载的人像网格，加入衣甲几何，排除棚景、发片、眉睫和透明泪线。对焦使用相机前向深度。中心射线落空时向周围搜索，完全离开主体时保留上一次命中的局部点，尚无命中时使用轨道目标距离。相机姿态、视角、宽高比或根变换变化时重新探测。移动时平滑跟踪并限制焦点延迟，近距离适当压缩过渡区。切镜和复位清除跟踪历史，无操作时保留原配置。此实现面向刚性主体，独立运动的衣甲和变形网格需要更新加速结构。

Agent 用 `/PortraitSubject` 的 `DigitalHumanMaterial` 控制 `auto_focus`、`focus_distance`、`focus_offset`、`blur_scale`、`exposure_offset`。距离和偏移以米表示。自动模式每次渲染将结果写入 `focus_distance`，只读的 `tracking` 表示当前是否在跟踪。界面和 Agent 的调整只改变本次运行的状态。

## 角色与场景

- 角色配置文件要求 `model`、显式 `materials` 与 `studio`。`studio` 指向机位文件。模型、材质输入和镜面环境图相对角色配置文件解析。棚景、衣甲和漫反射环境图相对机位文件解析。配置使用 UTF-8。
- `model` 承载皮肤、口腔、眉睫、头发与眼部。启用棚拍时要求每个实际使用的材质有显式角色和有效纹理。单眼球模型在眼球内层计算角膜响应，也可指定独立角膜网格。皮肤漫反射采用预积分和可选的底色、遮蔽分级采样，双高光和毛孔使用细节法线。发片由深度核心与透明边缘组成，透明边缘沿用核心及其背后表面的深度进行景深处理。
- `costume` 挂在 `/PortraitSubject/Costume`，与角色共用已烘焙的坐标原点。各槽保留 glTF 材质，直接走引擎静态 PBR。遮蔽与金属粗糙度可指向同一 ORM，超出 1 的发光通过 `KHR_materials_emissive_strength` 表达。`backdrop` 是独立的棚景模型，可用 `backdropTint` 替换材质。
- `environmentHdr` 提供镜面反射，`studio.diffuse` 可单独提供漫反射。两种材质共享环境和场景灯。通用灯表、光照层、阴影图集和兼容路径详见[投影灯](projector-lights.md)。兼容路径最多四盏，不能覆盖完整五灯场景。
- 诊断时在 Agent 中设置 `/PortraitSubject` 节点的 `DigitalHumanMaterial.studio_shot` 和 `lock_lights`。皮肤诊断可将 `debug_view` 切换为 `albedo`、`normal`、`roughness`、`ao`、`thickness`、`sss`、`specular` 或 `shadow`，恢复用 `lit`。该开关影响人像着色器，衣甲保持标准材质。

## 机位文件

| 字段 | 约定 |
|---|---|
| `defaultShot`、`shots` | 编号从 1 开始。每项包含 `name`、`eye`、`forward`、`up`、`fov`、`distance`，可指定 `near`。世界坐标 Z 朝上，垂直视角用度，`distance` 为轨道目标距离。 |
| `lights`、`shots[].lights` | 固定灯与机位灯依次组成场景节点。不同机位保持相同总槽数，切镜重用节点。每灯给位置 `position`、方向 `forward`、`up`、线性 `color`、`intensity`、`range`。Box 指定正值 `width`、`height`，Spot 使用 `inner`、`outer`。 |
| `layers`、`backdropMask`、`lights[].mask` | 16 位物体与光源掩码。引擎单独存储受光与投影层，棚拍初始时对两者赋同值。每灯可设置 `shadow` 和 `bias`。顶层 `shadowSize` 为每盏局部阴影分辨率。 |
| `exposureEv`、`threshold`、`bloom`、`diffuseGain`、`specularGain` | 曝光、泛光阈值与强度、两路环境光倍率。Unity 物理光照单位需根据实际线性响应标定。 |
| `renderScale`、`aces`、`contrast`、`saturation`、`vignette`、`lift`、`gain` | 按[引擎视图成像](view-image-settings.md)设置。每机位可给出 `focus` 四个深度和 `blur` 最大模糊半径。 |
| `material` | 可选材质参数覆盖。由 [PortraitStudio.cpp](../../source/sample/DigitalHuman/PortraitStudio.cpp) 的 Mount 读取。 |

## 验证

```powershell
$env:GA_TEST_VK_VALIDATION = "1"
& $exe --headless --shot 6 --width 1920 --height 1080 --render tools/out/portrait/front.png
python -B tools/agent/verify_portrait.py --exe $exe --check-focus --out-dir tools/out/portrait --check-lamp 5 --frames 32
```

`--check-focus` 开启面板并检验各机位的跟踪、手动锁定、偏移与复位。`--smoke` 在本机缺少默认配置时返回 77，CTest 将其标记为跳过。显式指定无效配置、缺少依赖或渲染失败仍会报错。

单张捕获另写 `front.png.report.json`。自动化使用独立的无界面会话，检查切镜首帧与稳定帧、实际 Forward+ 灯与阴影数量、切回原机位和开关指定灯后的像素、日志和退出状态。第五灯参数适合默认机位存在五盏可见灯的资源包。脚本按配置期望全部灯都进入视锥。

关闭 Profiler 时读取精确的 GPU 簇统计。启用后使用异步回读，避免时间戳区间被同步提交截断。`frame_time_ms` 包括引擎调用和等待，`gpu_frame_ms` 来自连续帧的 GPU 查询，`gpu_ms`、`clusters_gpu_ms`、`shadows_gpu_ms` 来自单独刷新的视图。各组独立取样，不应直接相减推导单个材质的耗时。主机支持情况、验证层、遮罩及完整样本都应随报告保存。
