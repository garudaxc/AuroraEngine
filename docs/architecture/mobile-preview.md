# 在 Windows 上调试 Android Vulkan 渲染

CharacterSample 的同一个 Vulkan EXE 提供 Desktop 与 Mobile Preview。默认继续用 Desktop，DX11 也保留桌面路径。Mobile Preview 使用 Android CharacterSample 的 Vulkan 1.1 渲染策略、离线资源和 `mobile.cfg`。窗口、键鼠、ImGui、命名管道、GPU 和驱动仍属于 Windows。

## 构建与启动

在仓库根目录运行。首次构建需要 Windows Vulkan 构建环境、DXC、Python 和 Android 资源烘焙工具。只做 PC 预览无需连接手机。

```powershell
.\build.bat -Modules CharacterSample -Config Release -Backend Vulkan -MobilePreview
$exe = (Resolve-Path .\Binaries\Character-vk-release\CharacterSample.exe).Path
& $exe --renderer vulkan --render-profile mobile --demo night-lighting --view 2 --width 2280 --height 1080
& $exe --renderer vulkan --demo night-lighting --view 2 --width 2280 --height 1080
```

未指定尺寸时预览请求 1920×1080。真机对照应按实际渲染缓冲设置宽高。交互默认 station，Agent 默认 baseline。可在 ImGui 的 **Rendering and capture** 下选择另一档并确认重启。切换会重载已发布的 Demo，传递机位、窗口渲染尺寸和自由相机的位置、方向、FOV。进程退出时未保存的编辑、模拟进度、运行时 CVar 和 Agent 会话均会丢失。启动时可用 `--camera-pose eyeX eyeY eyeZ dirX dirY dirZ fov` 恢复自由相机。

预览支持 Android 包内的 13 个 Demo，包括 particles。桌面专属 vfx、自定义模型、场景文件、地形预设和外部资产库请在 Desktop 使用。预览保留场景检查与运行时调试，无法使用仅在桌面提供的 Shader 或即时程序化纹理烘焙。

## 资源与配置

- 引擎在设备创建前选择并锁定 [RenderProfile](../../source/engine/Render/RHI/RenderProfile.h)。Android CharacterSample 自动使用移动档，FBXViewer 的 Shader 契约独立。平台窗口、输入、设备生命周期保持原有实现。
- PC 的 `mobile/assets` 与 `mobile/fbxviewer.vulkan` 分别复用 Android 资源烘焙与 Shader 编译脚本。启动逐项校验 `mobile/manifest.json` 记录的文件集合和摘要。缺件、混入旧文件、内容被修改时会报错退出。请修改源资源后重新发布，不要直接覆盖包内文件。
- 修改 [mobile.cfg](../../dev/data/sample/character/mobile.cfg)、材质、场景或 HLSL 后，已有 Release 包可单独运行 `python -B tools/mobile_preview.py publish --config Release`。常规桌面构建不会刷新移动资源。C++ 变更需要重新构建 EXE。
- 移动档保留 Compute、Indirect、Hi-Z，采用预烘焙表面、移动反射与海洋路径，禁用桌面硬件光追、SSR 和 BC 纹理路径。地形程序化图层在两个移动目标上使用相同的稳定种子，旧 Android 的局部纹理分布可能改变。桌面继续沿用原有种子。
- 实例散布、旋转和非均匀缩放显式按 Android 的 XYZ 顺序取随机数。Windows 桌面档保留原来的 ZYX 顺序。检查跨平台布局时，以 `ridge` 的前景石块为例，相机和 Draw 数相同仍需核对石块轮廓。
- 画质预算由[移动渲染说明](mobile-rendering.md)和同一份配置控制。夜景的 128 盏局部灯入表，每簇最多 4 盏。入表、进入特定簇、实际影响屏幕像素是三项独立结论。不要用 PC 帧时间推测手机帧率。
- Agent 的 `render.profile` 显示档位、配置来源和覆盖值。PC 预览还提供 `content_id`、`shader_id`、`asset_id`、`shader_source_id`、`shader_debug`、校验文件数和配置加载计数。运行时改过的配置项会转入 `overrides`。同时核对 `render.capabilities` 和最近一帧的 `render.stats`。

## RenderDoc 抓帧

Windows 安装 64 位 RenderDoc，确认 Vulkan 隐式层可用。程序可使用已加载的 RenderDoc，或用 `--renderdoc` 在设备创建前加载本机安装。自定义位置可设 `RENDERDOC_PATH` 为安装目录或 DLL 的绝对路径。程序不改系统注册表。常规启动无需安装 RenderDoc。

```powershell
$env:AURORA_RENDERDOC_DIR = Join-Path $PWD 'tools\out\interactive'
& $exe --renderer vulkan --render-profile mobile --renderdoc --demo night-lighting --view 2
```

按 **F12** 请求一帧，也可展开 **RenderDoc** 设置跳过帧数和连续帧数，点击 **Capture**。完成后可打开最新捕获或所在目录。未指定目录时，应用主动加载的 RenderDoc 默认写入工作目录下的 `RenderDoc`。从 qrenderdoc 启动时也可沿用其捕获设置。桌面 Vulkan、DX11 可使用相同方式截帧。

自动化复现首帧重建、下一帧复用，需为每次截帧选用新的输出目录。

```powershell
python -B tools/agent/capture_renderdoc.py --character-sample $exe --demo night-lighting --frames 2 --delay 2 --rebuild --out-dir tools/out/rdc-night
$env:AURORA_RDC_DIR = (Resolve-Path tools/out/rdc-night).Path
& 'C:\Program Files\RenderDoc\qrenderdoc.exe' --python (Resolve-Path tools/agent/replay_renderdoc.py).Path
```

将 qrenderdoc 路径换成本机安装位置。捕获脚本默认用隐藏窗口正常呈现，生成 RDC、抓帧报告、配置和帧统计，能找到 renderdoccmd 时还会导出预览图。回放脚本生成同名 `.replay.json`，列出标记、Draw、Dispatch、资源和 Shader。检查夜景 2280×1080 下的 `ClusterBuild.Output` 应为 144×544 R32_FLOAT。第二帧相机和灯光未变时 `forward_plus.reused` 为真，跳过 ClusterBuild。

从仓库根目录执行回放，保留 RDC 旁的 `shader_manifest.json`。对 Vulkan 捕获，`shader_verification` 单独统计匹配发布清单的模块、匹配 ImGui 内嵌字节码的模块和未知模块。核对 `shader_verification.ok`，仅凭回放成功不能证明使用了相同 Shader。同一份字节码对应多个文件时，`manifest_matches` 列出全部候选。

已启动的 Windows 命名会话可使用以下命令。只读会话允许查询，写入 RDC 需要 dev 权限。

```powershell
python -B tools/agent/aurora_cli.py render profile --session mp
python -B tools/agent/aurora_cli.py renderdoc capture --session mp --delay 2 --frames 2
python -B tools/agent/aurora_cli.py renderdoc status --session mp
```

`renderdoc.capture` 只排队。暂停时通过 SDK 的 `client.step(4, 1/60)` 驱动上述请求，或恢复实时运行。支持 1–16 帧、延迟 0–3600 帧。等待状态变成 `completed` 并检查 `captures`，重复排队返回 `capture_busy`。未挂接时状态为 `unavailable`。诊断刷新、PNG 读回和引擎内置 `rhi.capture_frame` 各有用途，均不会替代 RDC 回放验证。

默认两端使用正式 SPIR-V。需要行号时，在 **两端** 的构建命令中都加 `-MobileShaderDebug`，或在单独发布时加 `--shader-debug`。这会改变 Shader 字节。调试行号不保证内嵌源文件或支持所有指令的单步调试。恢复常规构建后重新校验。

## 真机验收

打包与离线资源比对使用 Android CharacterSample Release 包（`app-release.apk`，调试签名）。涉及 `run-as` 拉回截图的真机验收与双端对照（`compare_mobile_preview.py`）需使用可调试的 Debug APK。先比对资源，再安装对应包。脚本会重启该测试应用，需保持屏幕解锁。

```powershell
powershell -ExecutionPolicy Bypass -File tools/build_android.ps1 -Sample CharacterSample -Mode Apk -Abi arm64-v8a -Config Release
$apk = '.\android\app\build\outputs\apk\release\app-release.apk'
python -B tools/mobile_preview.py verify --config Release --apk $apk
python -B tools/agent/aurora_cli.py verify --suite mobile-preview --renderer vulkan --character-sample $exe --out-dir tools/out/preview
adb devices -l
$serial = '<设备序列号>'
adb -s $serial install -r $apk
python -B tools/agent/aurora_cli.py verify --suite android-character --serial $serial --scenario night-lighting --out-dir tools/out/android
python -B tools/agent/compare_mobile_preview.py --character-sample $exe --serial $serial --out-dir tools/out/pairs
```

对照默认覆盖站台、户外、夜景、棚拍反射、山谷、粒子与外海。可指定 `--scenario night-lighting` 单独检查，或用 `--scenario all` 覆盖所有移动场景。双端暂停后重置场景、机位和模拟步数，在相同尺寸下读回无 UI 的画面。检查 `report.json` 的相机矩阵、渲染路径、Draw、像素差异和原图。驱动、浮点精度、异步加载、剔除和光栅化都可能影响结果，脚本成功仍需审查差异。真机日志、生命周期和性能验收参见 [Android 测试指南](../agent/skills/android-device-testing.md)。
