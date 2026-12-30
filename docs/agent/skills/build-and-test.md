# Skill: 构建矩阵与测试运行

## 1. Windows 构建命令

使用仓库根目录的 `build.bat`（支持单后端解耦构建）：

```powershell
# 可选模块包括 Engine, FBXViewer, CharacterSample, DigitalHuman (Vulkan), HairSample (Vulkan), TextureGen, ShaderTools, AudioProbe, AssetIngest, Tests
.\build.bat -Modules "Engine,FBXViewer,CharacterSample,Tests" -Config Debug -Backend Vulkan
.\build.bat -Modules HairSample -Config Release -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend DX11
```

## 2. 产物与缓存路径

Windows Vulkan 的 CharacterSample 可显式加 `-MobilePreview`，发布与 Android 共用的移动资源并用 `--render-profile mobile` 启动。构建、可选 Shader 行号、APK 校验和双端实帧对照见 [Mobile Preview](../../architecture/mobile-preview.md)。

| 后端 | 配置 | CMake/CTest 目录 | 发布目录前缀 |
| :--- | :--- | :--- | :--- |
| Vulkan | Debug | `intermediate\windows\Vulkan\Debug` | `Binaries\<模块>-vk-debug` |
| Vulkan | Release | `intermediate\windows\Vulkan\Release` | `Binaries\<模块>-vk-release` |
| DX11 | Debug | `intermediate\windows\Debug` | `Binaries\<模块>-dx11-debug` |
| DX11 | Release | `intermediate\windows\Release` | `Binaries\<模块>-dx11-release` |

## 3. 分层测试

静态 glTF 的 CPU 测试在临时目录导出多材质几何，覆盖法线、切线和 LOD 摄入，不依赖本地角色包。

DigitalHuman 构建和发布只提供可执行文件与 Vulkan 着色器包。[棚拍示例](../../architecture/digital-human-studio.md)默认读取当前工作树中的 `dev/data/sample/digitalhuman/girl/girl.json`。该目录由 Git 忽略。缺少默认配置时，`DigitalHumanSample_vulkan` 以退出码 77 跳过，Agent 人像用例也会跳过。已提供配置但资源不完整时仍视为失败。

HairSample 复用同一份本地棚拍资源，发布到 `Binaries/Hair-vk-release`。Vulkan 的 `Tests` 模块也会构建该程序，`HairSample_groom` 运行 `--check-groom` 检查静态发丝数据，无需模型和 GPU。`HairSample_vulkan` 运行 `--smoke`，缺少默认棚拍配置时以退出码 77 跳过。

```powershell
# CPU 单元测试（不依赖 GPU 窗口）
ctest --test-dir intermediate\windows\Vulkan\Debug -L cpu --output-on-failure

# GPU 验证测试
ctest --test-dir intermediate\windows\Vulkan\Debug -L gpu --output-on-failure
```

### 综合 Demo

影棚反射专项使用 `--scenario studio-reflections`。四个机位、动态开关及移动端差异见[实时反射](../../architecture/reflections.md)。

普通窗口默认 `station`。无界面、Agent、截图和自定义模型默认 `baseline`。单独发布 CharacterSample 即可运行主套件。日常验收覆盖 `baseline`、`station`、`particles`。用 `--scenario` 单跑巡检交互（`inspection`）、实例压力（`ridge`）、材质（`depot`）、光追（`rt-flat`）、[室外光照或夜间灯阵](../../architecture/m3-validation.md)（`outdoor-lighting`、`night-lighting`）。夜景专项逐盏关闭 128 个局部光并读取实帧，给每个后端单独指定输出目录。CLI 的 `--suite all` 还需要 FBXViewer。

```powershell
$env:GA_TEST_VK_VALIDATION = '1'
python .\tools\agent\aurora_cli.py verify --suite demo --renderer vulkan --character-sample .\Binaries\Character-vk-debug\CharacterSample.exe --out-dir .\tools\out\demo_vk
python .\tools\agent\aurora_cli.py verify --suite demo --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\demo_dx11
```

`GaUnitTests` 只链接引擎。FBX 脚本、贴图路由与载入测试独立为 `FBXViewerCoreTests`。GPU 组包含独立的 `ParticleGpuTests` 和 `SceneRendererGpuTests`。运行整个 Vulkan GPU 组时需构建 DigitalHuman。完整测试可用 `-Modules All` 分后端构建。

### 巡检专项

`Tests` 模块中的 [P4Tests](../../../tests/P4Tests.cpp) 属于 CPU 组，覆盖关节驱动、箱门阻挡、四足步态、姿态与检查点，开启音频时还检查混音恢复。以下命令沿用上面的 Vulkan Debug 和 DX11 Release 构建。

```powershell
ctest --test-dir intermediate\windows\Vulkan\Debug -R '^P4Tests$' --output-on-failure
python .\tools\agent\aurora_cli.py verify --suite demo --scenario inspection --renderer vulkan --character-sample .\Binaries\Character-vk-debug\CharacterSample.exe --out-dir .\tools\out\demo_vk_inspection
python .\tools\agent\aurora_cli.py verify --suite demo --scenario inspection --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\demo_dx11_inspection
```

专项从空工作目录加载发布包，检查 E 开门、Tab 切换、巡检机行走与转向、落脚事件和运动中恢复。查看 `report.json` 中的 `cases.inspection`，对照 `inspection/follow.png` 和 `inspection/overview.png`。`audio_enabled` 为真时还检查混音时钟与恢复位置。Headless 验收不检查扬声器听感。手动排查见[巡检场景](runtime-inspect-and-play.md#巡检场景)。

CMake 默认开启 `GA_ENABLE_AUDIO`。关闭后仍可验证动作和逻辑事件。摄入外部音频时，使用启用音频的构建单独运行 `.\build.bat -Modules AudioProbe -Config Release -Backend Vulkan`，发布到 `Binaries\Audio-vk-release`，详见[音频接入](../../architecture/p4-runtime.md)。

### Windows Agent 验证

在仓库根目录用 Python 3.10+ 运行 [tools/agent/tests/](../../../tools/agent/tests/) 下的测试。未设置可执行文件时跳过需要真实应用的用例。指定路径后会新建 Headless 进程，运行边界测试和[夜间信标实景](runtime-inspect-and-play.md)，不会连接已有会话。

```powershell
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
$env:AURORA_AGENT_TEST_EXE = (Resolve-Path .\Binaries\Character-vk-debug\CharacterSample.exe).Path
$env:AURORA_AGENT_TEST_FBX = (Resolve-Path .\Binaries\FBX-vk-debug\FBXViewer.exe).Path
$env:AURORA_AGENT_TEST_RENDERER = 'vulkan'
# 已构建 Vulkan 数字人并安装本地角色包时，额外验证五灯、实例、投影与透明绘制
$env:AURORA_AGENT_TEST_HUMAN = (Resolve-Path .\Binaries\DigitalHuman-vk-debug\DigitalHumanSample.exe).Path
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
```

验证 DX11 时，将两条路径分别换成 `Character-dx11-release` 和 `FBX-dx11-release` 下的可执行文件，将 `AURORA_AGENT_TEST_RENDERER` 设为 `dx11` 后再运行。单独运行一个文件时，例如 `python -B tools/agent/tests/test_scene_templates.py -v`，无需设置 `PYTHONPATH`。

| 测试文件 | 验证内容 |
| --- | --- |
| [test_agent_sessions.py](../../../tools/agent/tests/test_agent_sessions.py) | 会话身份、附加与分离、传输重试和超时 |
| [test_scene_cli.py](../../../tools/agent/tests/test_scene_cli.py) | 批量编辑、截图、输入校验和失败恢复 |
| [test_scene_templates.py](../../../tools/agent/tests/test_scene_templates.py) | 模板展开、阵列、导出及 SDK 与 CLI 的一致性 |
| [test_windows_pipe.py](../../../tools/agent/tests/test_windows_pipe.py) | 4 MiB 和多 1 字节的请求、超限后重连、跨进程会话、分页、过期写入、原子回滚及退出 |
| [test_scene_diagnostics.py](../../../tools/agent/tests/test_scene_diagnostics.py) | 实景材质、灯光、视口、像素和坐标往返，导出、复制并重载月下庭院 |
| [test_procedural_mesh.py](../../../tools/agent/tests/test_procedural_mesh.py) | 离线检查 MeshGen、TextureGen、实例查询的 SDK 和 CLI 分发与模板简写 |
| [test_procedural_runtime.py](../../../tools/agent/tests/test_procedural_runtime.py) | CharacterSample 北欧山坡，PNG 与 UV 读回、96 个实例逐点贴地、撤销重做、场景重载、相机拖动、命令系统、烘焙 GLB、材质覆盖与缺失纹理输入回退 |

程序化场景改动应一起构建 `Engine,FBXViewer,CharacterSample,Tests,TextureGen`。CPU 套件中 `GaUnitTests` 覆盖算子示例、批量采样、散布和权限，`TextureGraphCPU` 覆盖纹理图与预览参数。运行 `ctest --test-dir intermediate\windows\Vulkan\Release -R '^TextureGen_vulkan$' --output-on-failure` 验证真实 GPU 纹理计算，再用对应 Release 环境变量执行 `python -B tools/agent/tests/test_procedural_runtime.py -v`。用例刻意请求缺少 metal 输入的 rust 配方，预期产生可查询的警告，error 数仍应为 0。

`GaUnitTests` 另覆盖子树深拷贝、循环保护和相机数学边界。测试用的截图和场景存档写入临时目录，结束后删除。命名会话的日志保留在 `tools/out/agent_sessions/`。

继续运行[双应用试玩](fbxviewer-and-character-playthrough.md)。将其中的 `--suite playthrough` 换成 `--suite smoke` 可验证 FBXViewer 基础能力和只读权限。Vulkan 要求 `logs.query(min_severity="error")` 计数为 0，stdout 和 stderr 中无 `Validation Error`。遇到第三方 Vulkan 隐式层干扰时，保留原始错误，仅对测试进程隔离可疑层并对照复测，保留 Khronos 验证层。

若 Windows Debug 启动时同时报 `vkCreateSampler` 的 `compareEnable` 值非法和 `vkCreateRenderPass` 的 `flags` 非法，可检查是否启用了 `VK_LAYER_bandicam_helper`。仅当本机该层的 manifest 声明了下列禁用变量时，在同一 EXE 上进行对照。两次均应确认 `r.Vulkan.ValidationLayer` 为真，分别记录错误计数，避免把隔离后的结果误报为默认环境已通过。

```powershell
$previous = $env:VK_LAYER_bandicam_helper_DEBUG_1
try {
    $env:VK_LAYER_bandicam_helper_DEBUG_1 = '1'
    python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
} finally {
    $env:VK_LAYER_bandicam_helper_DEBUG_1 = $previous
}
```

## 4. 常见坑点

- **发布文件被占用**：先用 `python .\tools\agent\aurora_cli.py session list` 检查是否有自己启动的测试会话仍使用目标 EXE，结束该会话后再发布。
- **MSVC `/W4`**：`ga_fbxviewer_core`、`FBXViewer`、`GaUnitTests` 开启 `/W4`，新增 C++ 代码须消除未用参数、有符号/无符号比较和窄化转换告警。
- **临时 `LNK1168`**：偶尔因系统实时扫描占用刚生成的 EXE，直接重跑增量构建即可。
