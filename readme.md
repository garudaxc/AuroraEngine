# GaEngine

## Windows 构建

在仓库根目录执行以下命令。需要 Visual Studio 的 C++ 桌面工具、Windows SDK，以及 PATH 中的 CMake 和 Ninja。脚本会初始化 MSVC x64 环境。

运行 `build.bat` 打开项目构建菜单。按模块对应的字母勾选或取消，按 `A` 全选或清空，按 `B` 确认开始。接着按 `D` 或 `R` 选择 Debug 或 Release，再按 `D` 或 `V` 选择 DX11 或 Vulkan（两者独立构建，互不依赖）。每一步只需按一个键，无需回车。编译成功或失败后，按任意键退出。

| 按键 | 模块 | 目录前缀 | 产物 |
|---|---|---|---|
| E | Engine | Engine | 引擎静态库及其依赖库 |
| F | FBXViewer | FBX | FBX 查看器和对应后端的着色器包 |
| C | CharacterSample | Character | 综合验收 Demo，含第三人称角色、四足巡检机、货场、地形、实例、材质和粒子 |
| D | DigitalHuman | DigitalHuman | Vulkan 数字人专项 |
| I | AssetIngest | AssetIngest | 离线资产摄入工具 |
| T | TextureGen | TexGen | 程序化纹理着色器包 |
| S | ShaderTools | Shader | 对应后端的着色器打包工具 |
| O | AudioProbe | Audio | 离线音频摄入与打包所用的解码检查工具 |
| U | Tests | Tests | 单元测试和 GPU 验证程序 |

自动化构建可直接传入模块名，使用 `-Modules All` 可以构建全部模块。此模式完成后直接返回退出码。

```powershell
.\build.bat
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend Vulkan
.\build.bat -Modules "Engine,Tests" -Config Debug -Backend DX11
```

各模块发布到 `Binaries/<模块>-<后端>-<配置>`。后端缩写为 `dx11` 或 `vk`，配置为 `debug` 或 `release`。例如 Vulkan Release 会生成 `Binaries/FBX-vk-release/FBXViewer.exe` 和 `Binaries/Character-vk-release/CharacterSample.exe`。增量编译缓存位于 `intermediate/windows`，CTest 也从相应构建目录运行。DX11 全选自动跳过 Vulkan 专用的 DigitalHuman。

`build_engine.bat` 和 `build_fbxviewer.bat` 的命令行参数和已有发布路径仍可使用。通过旧菜单构建时，同样会等待按键退出。

```powershell
.\build_engine.bat --debug
```

clangd 使用 `intermediate/windows/Debug` 下的 `compile_commands.json`。

Windows MSVC Release 使用 `/O1 /GL` 和 `/LTCG` 优化二进制体积，并通过 `/MD` 动态链接 C/C++ 运行库。运行发布产物的机器需安装相应架构的 Microsoft Visual C++ Redistributable。

## 程序化纹理

[TextureGen 使用说明和 12 份配方](dev/data/texturegen/README.md) 展示如何用 C++ 或 JSON 描述一张纹理，在 DX11 或 Vulkan 上通过预编译的 Compute Shader 按需生成。构建目标为 `TextureGenPublish`，验证目标为 `TextureGenTest`。

## Windows FBXViewer

DX11 构建的 `FBXViewer` 支持模型与骨骼动画预览。Vulkan 构建与 DX11 解耦（`USE_DX11=OFF`）且默认使用 Vulkan，完整支持 `FBXViewer` 的全部渲染与交互能力（Unlit / Lit / Forward PBR、HDR 工作室天空与色调映射、方向光与遮罩阴影、FXAA、GPU Compute 骨骼蒙皮、线框叠加、脚本化 PBR 纹理路由、法线/切线空间方向线与完整面板）。引擎在设备创建成功后将实际后端写入启动目录下 `GaEngine.log` 的 `Active RHI` 行。ufbx 和 ImGuizmo 随仓库提供，可离线构建。

```powershell
.\build_fbxviewer.bat --dx11
$viewer = '.\Binaries\FBXViewer\Release\FBXViewer.exe'
$model = '.\tests\assets\fbx\material-uv.fbx'
New-Item -ItemType Directory -Force .\tools\out\fbx | Out-Null
& $viewer $model
& $viewer --inspect $model --output .\tools\out\fbx\model.json
& $viewer --render $model --output .\tools\out\fbx\solid.png
& $viewer --render $model --output .\tools\out\fbx\wireframe.png --mode wireframe
& $viewer --render $model --output .\tools\out\fbx\material.png --mode material
& $viewer --render $model --output .\tools\out\fbx\material-wireframe.png --mode material-wireframe
& $viewer --render $model --output .\tools\out\fbx\checker.png --mode checker
& $viewer --render .\tests\assets\fbx\vertex-attributes.fbx --output .\tools\out\fbx\vertex-color.png --mode vertex-color
.\tools\verify_fbx.ps1
```

### Vulkan 着色器编译与打包

启用 Vulkan 的构建需要 Windows x64、CMake 3.19 或更新版本，以及包含 DXC、SPIRV-Tools 和 SPIRV-Reflect 源码的 LunarG Vulkan SDK。将 `VULKAN_SDK` 指向 SDK 根目录。目标规范为 Vulkan 1.1 / SPIR-V 1.3。D3D11 与 Vulkan 共用 `dev/data/shader/dx11` 下的全部 HLSL 着色器清单；Vulkan 构建（`-DUSE_DX11=OFF -DUSE_VULKAN=ON`）不依赖 DX11，构建时将 SPIR-V 产物放在 EXE 旁的 `fbxviewer.vulkan` 目录；运行 `--publish-shaders` 还会通过 `ShaderPackVulkan` 生成单文件 `fbxviewer.vulkan.shaderpack`。

```powershell
.\build_fbxviewer.bat --vulkan
.\build_fbxviewer.bat --vulkan --publish-shaders
$viewer = '.\Binaries\FBXViewer\Vulkan\Publish\FBXViewer.exe'
$model = '.\tests\assets\fbx\material-uv.fbx'
New-Item -ItemType Directory -Force .\tools\out\fbx | Out-Null
& $viewer $model
& $viewer --render $model --mode material --output .\tools\out\fbx\pbr-vulkan.png
```

复制非发布版 Vulkan Viewer 时，将 `fbxviewer.vulkan` 目录与 EXE 一起复制；发布版将 `fbxviewer.vulkan.shaderpack` 与 EXE 放在同一目录即可。运行需要提供 Vulkan 1.1 的显卡驱动。

双击 EXE 可进入空窗口，再用「Open FBX…」、`Ctrl+O` 或拖放打开模型。新模型加载成功后会在同一窗口重新取景，打开失败时保留当前模型、相机和节点选择。
打开带线性蒙皮的模型后，`Animations` 标签页会从模型同目录和 `animations/` 的直接子文件中列出完整匹配蒙皮骨架的 FBX 动画片段。选中片段可查看来源、时长和时间，再用视口底部的 `Play`、`Play from start` 和 `Loop` 控制播放。仓库中的 `tests/assets/fbx/animation/model.fbx` 可用于预览。
左侧模型总览和选中网格的详情显示源顶点数、UV 集数和包围盒的 X、Y、Z 尺寸，尺寸以米为单位。模型总览按独立网格汇总顶点和 UV 集，共享网格只计一次。节点详情还显示父节点、网格、三角面数及材质槽。

在右侧 3D 视口用左键拖动旋转模型，右键拖动环绕取景中心，`Ctrl` + 左键拖动旋转方向光，中键拖动平移相机，滚轮缩放。`Home` 在当前朝向重新居中取景。

`F`、`B`、`T`、`D`、`L`、`R` 分别切换前、后、顶、底、左、右视图。轴向视图使用当前缩放和透视投影，同时把模型旋转复位到导入朝向。右上角显示世界坐标轴和只读光向标。箭头表示光线传播方向，点表示朝向观察者，叉表示远离观察者。

交互窗口的 DX11 backbuffer 与客户区的屏幕物理像素一一对应。Windows 显示缩放用于布置控件和生成对应 DPI 的字体，拖到不同缩放的显示器时会重新生成字体。

Viewer 默认使用 18 px 基准字号和 1.10 的字形覆盖率倍率。字号以 100% Windows 缩放为基准。启动时可以用 `--cvar` 设置 `fbxviewer.FontSize`（12–32）和 `fbxviewer.FontRasterizerMultiply`（0.5–2）。

```powershell
& $viewer $model --cvar fbxviewer.FontSize=16 --cvar fbxviewer.FontRasterizerMultiply=1.20
```

`Surface` 可选 `Material`、`Solid`、`UV Checker` 或 `Vertex Color`。`Wireframe` 可选 `Off`、`Overlay` 或 `Only`。默认以 `Material` 绘制表面。选择 `Material` 和 `Overlay` 可在带贴图的模型上叠加线框。按 `Tab` 进入纯线框，再按一次恢复切换前的显示状态。

选中网格后勾选 `Vertex normals` 或 `Tangent space`，即可叠加方向线。蓝色为法线，红色为切线，绿色为副切线。切线和副切线取自当前选中的 UV 集，缺失项在节点详情显示。`Clear selection` 清除选择和方向线。`Vertex Color` 使用第一个顶点色集的 RGB 以不透明方式绘制，缺色处显示为灰色。

选择网格节点后，可通过 `UV set` 切换命名 UV 集。棋盘按所选节点的 UV 集绘制，其他节点用各自的第一套。勾选 `UV Space` 查看所选节点的二维三角网格、U/V 轴和 0–1 方框，方框外的 UV 也会显示。拖动鼠标左键平移，滚轮缩放，`Fit UV` 或视口内的 `F` 重新取景。

默认 FBX 导入预设显示不透明基础色和外部 PNG、JPEG、TGA 贴图。先从 FBX 文件所在目录解析引用中的相对路径，找不到再依次从同目录、`textures/` 和 `materials/` 按文件名查找。原始绝对路径只用于提取文件名。找到的贴图无法读取或解码时，受影响的面使用材质基础色。材质贴图统一采样模型的第一套 UV（UV0）。某个绘制范围的 UV0 缺失或角点数据无效时，该范围使用材质默认值。材质槽详情提供路径和回退原因。

选中网格节点，在 `Material slots` 展开材质槽，把单张图片从资源管理器拖入对应的基础色、法线、金属度或粗糙度区域。TGA 支持未压缩和 RLE 压缩的 24/32 位真彩色与 8 位灰度图。图像加载后立即更新当前槽位的预览，重新打开模型时从 FBX 重新读取材质。法线、金属度和粗糙度贴图在 `PBR` 预设中生效。

`--inspect` 无需创建窗口或 DX11 设备。它以右手 Z-up、米制坐标输出包围盒，并报告整模型和节点统计、命名 UV 集及其范围、顶点色与切线覆盖、每段三角面的材质槽和贴图诊断。`source_vertex_count` 是 FBX 控制点数。`vertex_count` 是按位置和法线去重后的预览顶点数。
`--render` 使用同一绘制路径，由当前后端读回 1280×720 PNG 后退出。省略 `--mode` 时，普通 DX11 渲染使用灰模，Vulkan 使用材质模式。棋盘模式按各网格的第一套 UV 绘制。两个命令都支持带空格和中文的路径。

命令返回 `0` 表示成功，`2` 表示参数错误，`3` 表示导入失败，`4` 表示预览启动或绘制失败，`5` 表示输出失败。运行日志写入启动目录的 `GaEngine.log`。
验证脚本从独立工作目录启动程序，检查模型数据、贴图回退和各预览模式。传入 `-SwitchTest` 还会验证模型切换以及 DX11 设备重建。结果保存在 `tools/out/fbx`。

### 屏幕内 Console

在交互窗口按反引号键（通常在 `Esc` 下方）打开或收起 Console。按 `Tab` 补全命令或参数名，用 `↑` 和 `↓` 查找命令历史。

- `cvar.list fbxviewer.` 列出 Viewer 参数和当前值。
- `fbxviewer.FontSize` 查看参数详情，`fbxviewer.FontSize 24` 在本次运行中调整字号。
- `cmd.list` 列出命令，`help fbxviewer.model` 查询命令用法。

C++ 可以在文件作用域声明 `Aurora::ConsoleCommand`，也可以用 `GetCommandSystem().RegisterCommand` 注册实例命令并持有返回的句柄。普通 `CVar::Set(value)` 的优先级低于 Console，需要覆盖时可显式使用 `Set(value, CVarPriority::OverrideConsole)`。

### PBR 纹理路由预设

在 PBR 材质模式下，把预设 JSON 拖入窗口即可加载。`Texture routing` 切换已加载的预设和 `FBX import`。展开材质槽可以查看匹配到的贴图、UV 和缺图诊断，也可以调整参数或恢复预设值。参数只在当前会话保留。

交互启动支持重复传入 `--texture-preset`，命令行渲染使用 `--mode material --texture-preset <路径>`。例如，把下面的配置保存为 `mask-route.json`，在模型目录、`textures/` 或 `materials/` 中放置名称为「材质名加 `_Mask.png`」的图。`{material}` 自动替换为材质名。如果意外匹配到多张图，查看器显示诊断并填充相应输出的默认值。

材质名和文件名前缀不同时，可用 `"materialAliases": {"BP_Up_Zeus": "T_HSH_Zeus_Up"}` 指定 `{material}` 的替换文本。

```json
{
  "version": 1,
  "name": "Metallic and cutout mask",
  "inputs": {
    "Mask": {"fileRegex": "^{material}_Mask[.]png$", "sample": "linear"},
    "Base": {"fbx": "baseColor", "sample": "srgb"}
  },
  "script": [
    "metallic = Mask.r",
    "roughness = 1 - Mask.a",
    "opacity = Base.a",
    "emissive = rgb(1, .4, .2) * Mask.g * $glow"
  ],
  "surface": {"mode": "mask", "cutoff": 0.5},
  "parameters": {"glow": {"default": 1, "min": 0, "max": 8}}
}
```

脚本支持 `+`、`-`、`*`、`/`、括号、RGBA 取值以及 `rgb`、`clamp01`、`normalize`、`decodeNormal` 等函数。可写入 `baseColor`、`normal`、`metallic`、`roughness`、`opacity`、`emissive` 和 `ao`。AO 为线性标量，缺图时使用 `1`，只影响间接光照。FBX 输入支持 `baseColor`、`normal`、`metallic` 和 `roughness`。CPU 生成并缓存标准纹理，固定 Shader 统一用模型 UV0 采样，并执行光照和遮罩裁剪。缺少有效 UV0 的绘制范围使用纹理相关输出的默认值，常量脚本仍可生效。

### 通过 Agent CLI 在运行中搭景

在 Windows 仓库根目录使用 Python 3.10+ 和已发布的 Vulkan Release。以下命令复用同一进程，应用[夜间信标示例](tools/agent/examples/beacon.json)，输出 PNG 并检查新增错误。去掉 `--headless` 可实时查看场景。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
python $cli session start --name night --app CharacterSample --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }
try {
    python $cli scene batch --session night --file .\tools\agent\examples\beacon.json `
      --settle-frames 6 --capture .\tools\out\beacon.png --check-errors
    if ($LASTEXITCODE -ne 0) { throw 'Check batch status before retrying' }
    python $cli scene query --session night --component Light --fields path,components.Light.intensity
    python $cli scene undo --session night
} finally {
    python $cli session stop night
}
```

成功时 `applied_count` 为 32，四盏灯包含原有主光和三盏新增点光源。一次撤销还原整批改动。若 `ok=false` 且 `result.committed=true`，编辑已生效，先检查失败的预览步骤。更多细节见[运行时与 SDK 指南](docs/agent/skills/runtime-inspect-and-play.md)、[FBXViewer 加载模型和线框验证](docs/agent/skills/fbxviewer-and-character-playthrough.md)与[分层测试](docs/agent/skills/build-and-test.md)。

### 组合物件与渲染诊断

[月下庭院](tools/agent/examples/moon_court.json)引用[灯笼模板](tools/agent/examples/lantern.json)，包含线性、网格、环形、镜像、路径及固定种子散布。运行下列命令会生成可检查的普通节点批次，不需要启动引擎。

```powershell
python .\tools\agent\aurora_cli.py scene expand --file .\tools\agent\examples\moon_court.json `
  --output .\tools\out\court.batch.json
```

参照[模板与阵列指南](docs/agent/skills/scene-templates.md)直接提交源文件、保存场景或导出子树。用[场景诊断与相机指南](docs/agent/skills/scene-diagnostics.md)查询实际灯光槽位、材质截断、绘制通道和屏幕投影。模板展开后仍可独立编辑，不改变现有场景文件格式或网格绘制方式。

### Agent 回归测试

在仓库根目录运行 [Python 测试](tools/agent/tests/)。未指定应用路径时，依赖真实应用的用例会跳过。按[构建和测试指南](docs/agent/skills/build-and-test.md)配置 CharacterSample、FBXViewer 和渲染后端后，使用相同命令验证[示例场景](tools/agent/examples/)、渲染诊断和 Windows 命名管道。

```powershell
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
```

### DX11 Shader 开发与发布

开发时从 `dev/data/shader/dx11` 读取 `.shader` 清单和 HLSL，按需编译。修改资产后重启 `FBXViewer` 即可读取改动。EXE 旁有 `fbxviewer.shaderpack` 时默认读取发布包。用 `--shader-root` 可显式选择源码。

```powershell
$shaderRoot = '.\dev\data\shader\dx11'
& $viewer --render $model --output .\tools\out\fbx\unlit.png --shader-root $shaderRoot --shader preview-unlit
& $viewer --render $model --output .\tools\out\fbx\lit.png --shader-root $shaderRoot --shader preview-lit --light-direction '0.5,-0.7,1'
& $viewer --render $model --output .\tools\out\fbx\pbr.png --shader-root $shaderRoot --shader forward-pbr
```

新增 Forward Shader 可参考 `preview-unlit.shader`。给清单分配唯一的小写 ID，填写 VS、PS、入口和材质默认值。共享顶点输出结构可以保持 VS 与 PS 的签名一致。引擎提供 `ViewParams` 中的相机和灯光，以及 `DrawParams` 中的变换。`MaterialParams` 中的值可在清单中声明默认值。通过 `--shader <ID>` 选择资产。交互预览和材质截图默认使用 `PBR`。交互窗口的 `Material preset` 可切换 `Unlit`、`Lit` 和 `PBR`。展开 `Directional light` 可调节光照方向、颜色和强度。

Viewer 从每个 FBX 材质槽读取基础色、RGB 法线贴图、金属度和粗糙度及其外部 PNG、JPEG、TGA 贴图。PBR、Lit、Unlit 与遮罩投影都从模型 UV0 采样。基础色贴图以 sRGB 采样，其余贴图使用线性值。独立的金属度和粗糙度灰度图取 R 通道。FBX 的 glTF 材质将两项连到同一张图时，分别读取 B 和 G。贴图缺失时使用材质的标量或 Shader 默认值。

法线贴图的绿色轴对应模型 UV0 的 +V。Viewer 优先使用匹配的导入切线，缺少切线时调用引擎补算。无法建立有效切线空间的三角形使用几何法线。用 `Normal maps` 开关可在同一视角对比法线贴图效果。材质槽会显示当前采样的 UV0 或回退原因。`--inspect` 的贴图 `uv_set` 保留 FBX 原始标签，`draw_ranges` 报告实际使用的 UV0 与贴图状态。

默认构建使用源码 Shader。发布时运行 `.uild_fbxviewer.bat --publish-shaders`，在 `Binaries/FBXViewer/Publish` 取得 `FBXViewer.exe` 和 `fbxviewer.shaderpack`。分发时将两个文件放在同一目录。可用 `--shader-pack <路径>` 指定其他发布包。

交互窗口的 Lit 和 PBR 默认开启方向光阴影，可在 `Directional light` 下关闭 `Shadows`。命令行截图默认关闭，使用 `--mode material --shadows on` 可开启。两个入口都接受 `--shadows on|off`。单张 1024×1024 阴影图覆盖当前模型，随模型旋转和动画姿态更新。请为当前版本重新构建配套 Shader 包，其中的 `forward-pbr` 和 `directional-shadow-caster-mask` 使用精简后的顶点布局。

引擎调用方将场景世界包围盒、方向光朝向和不透明几何交给 `DirectionalShadowPassDX11`，再把返回的本帧结果交给 `DirectionalShadowReceiverDX11`。骨骼动画模型通过 `SkinnedGeometry` 与 `SkinningPassDX11`（`Compute` Pass，`skinning-linear` / `skinning.cs.hlsl`）在 GPU Compute Shader 中完成顶点位置、法线和切线蒙皮，并原地写入可绑定为顶点缓冲的 GPU 缓冲；渲染管线按蒙皮、阴影深度、前向材质、叠加层的顺序显式执行，后续阴影、前向和线框叠加 Pass 直接复用同一份蒙皮结果。`fbxviewer.shaderpack` 已升级至 v2 格式以包含 Compute Shader，发布时需使用 `.\build_fbxviewer.bat --publish-shaders` 重新打包。结果中的纹理由 Pass 持有，应在下一次执行或重置前消费。渲染功能可声明自己的 `ViewParams_*` 常量缓冲，继续使用现有的视图参数反射和上传接口。

### 程序化天空和 HDR

Viewer 启动时根据暖色主光、冷色补光和轮廓光生成工作室天空。背景采样原始 HDR 立方贴图。灰模、Lit 和 PBR 用同一环境的三波段球谐系数计算漫反射，每个 RGB 通道 9 项。CPU 在生成天空 mip 0 时按纹素立体角投影，并乘 Lambert 波段权重 `1`、`2/3`、`1/4`。Shader 用世界空间法线重建归一化辐照度 `E/π`。PBR 仍根据粗糙度采样预过滤反射。方向光单独提供直接光照和阴影，强度默认是 `2.5`。

仍读取漫反射立方贴图的 HDR Shader 包需要用新版源码重新打包。

天空、灰模、Lit 和 PBR 先写入线性 `RGBA16F`，在线性空间通过渐进式降采样/上采样生成 HDR Bloom（支持 13-tap Karis 防闪烁滤波、软阈值和能量守恒散射），再由全屏 Pass 按 EV 调整曝光并合成 Bloom，随后执行 ACES Filmic 色调映射和 sRGB 编码。Unlit、顶点色和调试叠加层直接绘制到显示缓冲。自定义材质可把清单的 `pass` 设为 `ForwardHDR`，并输出线性 RGB 和 `1.0` alpha。

交互窗口在 `Environment` 中设置 `Exposure`、开关 `Studio sky` 或调节关键 Bloom 参数（`Bloom intensity`、`Bloom threshold`、`Bloom scatter`），侧栏顶部的 `Bloom` 复选框和 `fbxviewer.Bloom` CVar 控制开关。命令行使用 `--exposure <EV>`、`--sky on|off` 与 `--bloom on|off`，曝光范围为 `-8` 到 `+8`。

```powershell
& $viewer --render $model --mode material --exposure -1 --output .\tools\out\fbx\studio.png
```

### FXAA

FBXViewer 默认对 3D 预览和 PNG 截图启用 FXAA。取消侧栏的 `FXAA` 勾选可立即对比效果，本次更改只在当前会话生效。FXAA 处理色调映射后的场景颜色，界面、骨骼和线框叠加层随后绘制。

要在启动时关闭，在可执行文件旁的 `FBXViewer.cfg` 的 `[ConsoleVariables]` 中设置 `fbxviewer.FXAA=false`。窗口和 `--render` 均支持 `--config <路径.cfg>` 选择配置文件。旧 Shader 包若缺少 FXAA，仍可预览和导出，并在日志中提示。重新发布 Shader 包即可启用。

需要运行包含模型切换的完整发布验证时，从仓库根目录运行以下命令。

```powershell
.\build_fbxviewer.bat --publish-shaders
$build = '.\intermediate\windows\Release'
$publish = '.\Binaries\FBXViewer\Publish'
.\tools\build_windows.bat Release verify
.\tools\verify_fbx.ps1 -Viewer "$publish\FBXViewer.exe" -ShaderPack "$publish\fbxviewer.shaderpack" -ShaderPackTool "$build\ShaderPackDX11.exe" -SwitchTest "$build\FBXViewerSwitchTest.exe"
```

发布验证会比较源码与包的截图，并检查方向光响应、PBR 因子与贴图、镜像 UV、法线回退、只新增资产的 Shader，以及发布失败时旧包仍可用。

## 清理构建中间文件

构建结束后，可运行仓库根目录的 `.clean.bat` 清理 Windows CMake/Ninja 中间文件、旧工程生成文件，以及 Android 的项目级 Gradle 和 NDK 中间文件。脚本保留 EXE、Shader 发布包、Android `outputs/`、本地配置和验证报告。

## Android 构建

见 [android/README.md](android/README.md)。Android 版 FBXViewer 使用 Vulkan 1.1。

## HarmonyOS 构建

鸿蒙版 FBXViewer 的平台接口、ARM64 原生构建、HAP 打包和设备验证见 [harmonyos/README.md](harmonyos/README.md)。

## 综合 Demo 与回归

普通启动 [CharacterSample](source/sample/CharacterSample) 进入 `station`。用 WASD 移动、Shift 冲刺、空格跳跃、滚轮缩放、右键旋转。单击视口锁定鼠标，Esc 或 Alt 释放。左上角先选场景组，再选模式和机位。R 重置角色，Reload 重载场景，F1 隐藏面板。

无界面、Agent、冒烟测试、姿态或截图、指定地形及自定义角色资源的启动默认沿用 `baseline`。显式传 `--demo` 可覆盖默认选择。每次只加载选中的[场景配方](dev/data/sample/character/demos)。可从空工作目录使用整个发布包。

| 入口 | 模式与 `--demo` ID | 主要验收点 |
|---|---|---|
| Freight yard | Standard · `station` | 角色穿行货场、地形碰撞、货箱换色、信标粒子与遮挡 |
| | Daylight · [`outdoor-lighting`](dev/data/sample/character/demos/outdoor-lighting.json) | 太阳级联阴影、物理天空、静态云与动态天光 |
| | Inspection · [`inspection`](dev/data/sample/character/demos/inspection.json) | 四足巡检机、货箱门、脚步与伺服音效、运动中恢复检查点 |
| Character | Standard · `baseline` | 原始角色、相机、输入和检查点 |
| | Ray tracing · `rt-flat` | 支持时使用 RTAO 和光追阴影，其他设备回退到阴影贴图 |
| Stress tests | Ridge · `ridge` | 10.2 万实例，Hi-Z、LOD 与 CPU/GPU 切换 |
| | Depot · `depot` | 1,000 组货箱布置、材质烘焙与几何复用 |
| Particles | `particles` | 20 万 GPU 粒子，固定步、暂停、重置及重放 |
| Night lighting | [`night-lighting`](dev/data/sample/character/demos/night-lighting.json) | 64 盏彩色点光和 64 盏聚光的分簇照明、光斑叠加和材质响应 |

进入 **Night lighting** 后，可分别勾选 **Point lights** 和 **Spotlights**。开关只影响实际照明，灯具本身仍可见。选 **All 128 lights** 俯视全部灯，或切到 **Pool edges** 比较光斑边缘。逐灯像素测试和热力图见[光照验收](docs/architecture/m3-validation.md)。

从 **Freight yard** 选择 **Inspection** 或用下面的启动命令进入巡检场景。开场控制人物，在货箱旁按 E 开关箱门。按 Tab 切换到巡检机，用 W/S 前进或后退，A/D 转向，再按 Tab 切回人物。相机会跟随当前操控对象。也可选 `Door and latch` 近看门锁，或选 `Ramp and gap` 观察巡检机上坡和临边停步。

CharacterSample 发布包自带[动作配方](tools/agent/examples/p4_motion.json)和[程序化音效目录](dev/data/audio/catalog.json)。播放内置音效无需另装音频工具。导入外部声音或制作音频包时可构建 AudioProbe，详见[动作与音频接入](docs/architecture/p4-runtime.md)。

```powershell
.\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan
.\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan --demo inspection
.\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan --demo particles
.\Binaries\Character-vk-release\CharacterSample.exe --demo night-lighting --width 1920 --height 1080
python .\tools\agent\aurora_cli.py verify --suite demo --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\demo_vk
python .\tools\agent\aurora_cli.py verify --suite demo --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --scenario inspection --out-dir .\tools\out\demo_vk_inspection
python .\tools\agent\aurora_cli.py verify --suite demo --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --scenario ridge --out-dir .\tools\out\demo_dx11_ridge
```

`demo` 默认依次验收 baseline、station、particles。用 `--scenario` 指定任一场景单跑。输出含 `report.json`、固定机位截图和运行日志。实景修改仍须按[分层验证指南](docs/agent/skills/build-and-test.md)补充 CPU、GPU 和相关专项。FBXViewer 保留模型预览工具，DigitalHuman 负责数字人材质，ScenePlayer 用于关闭 Agent 的独立场景发布。公共渲染入口见 [SceneRenderer](source/engine/Render/Pipeline/SceneRenderer.h)。
