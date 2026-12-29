# Android 真机 Agent 调试与自动验收指南

本文档说明如何构建、安装并通过统一的 `AgentServer` 控制平面与 `tools/agent/` Python SDK/CLI 连接 Android 真机。

## 1. 架构与传输通道

- Android 端（`source/platform/android/AndroidHost.cpp` + `android/app/src/main/cpp/AndroidFbxViewerApp.cpp` 或 `AndroidCharacterApp.cpp`）与 Windows 端共享同一套 `AgentServer`、`SimulationControl`、`InspectHub`、`CheckpointRegistry`、`InputInjector`（含触控注入）与 `RhiDebugTracker`。
- **首选低延迟通道**：Linux Abstract Unix Domain Socket（FBXViewer 使用 `localabstract:aurora_agent`，CharacterSample 使用 `localabstract:aurora_character`），无需 `INTERNET` 权限，不受 `am broadcast` 长度与引号转义限制；通过 `adb forward tcp:<port> localabstract:aurora_agent` 转发，支持单行 JSON 无损通信。
- **FBXViewer 兼容广播通道**保留 `com.gaengine.app.ADB_MESSAGE`（`tools/android_adb_msg.ps1`），支持原有 `ping`/`get_state`/`open_model`/`open_sample`/`set_wireframe`/`set_surface`/`set_sidebar`/`align_view`/`fit_view`/`console`/`help`，并新增 `cmd="agent"` 透传完整 JSON 信封。
- **PNG 读回**由 `source/platform/mobile/MobileFrameReadback.cpp` 使用 NDK 内置 `zlib` 写出标准 8-bit RGBA PNG 至应用私有目录（`<cacheDir>/agent_out/`），再经 `adb exec-out run-as <package> cat <path>` 拉回主机。请使用可调试的 APK，并指定对应包名。

## 2. FBXViewer 构建与安装

两个应用共用 Android 工具链。首次检出时若缺少 `android/gradle/wrapper/gradle-wrapper.jar` 且本机未缓存 Gradle 8.x，可先运行 `.\tools\setup_android_gradle_wrapper.ps1`，此步骤需要网络。构建脚本也支持直接使用已缓存的发行版。

```powershell
# 构建arm64-v8a Debug APK（自动编译 Android Vulkan 着色器资产）
powershell -ExecutionPolicy Bypass -File .\tools\build_android.ps1 -Mode Apk -Abi arm64-v8a -Config Debug

# 安装至已连接真机
adb -s <serial> install -r .\android\app\build\outputs\apk\debug\app-debug.apk
```

启动参数（通过 `am start` Intent extras 传入）：

- `--es agent_mode dev|readonly`（默认 `dev`）
- `--es agent_socket <name>`（默认 `aurora_agent`）

## 3. FBXViewer 常用验证命令

```powershell
# 既有 ADB_MESSAGE 广播回归
adb -s <serial> shell input keyevent KEYCODE_WAKEUP
adb -s <serial> shell am start -W -n com.gaengine.app/.MainActivity
powershell -ExecutionPolicy Bypass -File .\tools\android_adb_msg.ps1 -Serial <serial> ping
powershell -ExecutionPolicy Bypass -File .\tools\android_adb_msg.ps1 -Serial <serial> get_state

# 交互式 CLI 直连真机
python .\tools\agent\aurora_cli.py status --android --serial <serial>
python .\tools\agent\aurora_cli.py capabilities --android --serial <serial> --detail full
python .\tools\agent\aurora_cli.py screenshot --android --serial <serial> --output .\tools\out\agent_android\shot.png
python .\tools\agent\aurora_cli.py input --android --serial <serial> touch-drag --from 0.55 0.50 --to 0.78 0.50 --frames 10 --normalized
python .\tools\agent\aurora_cli.py rhi --android --serial <serial> capture --detail summary

# 一键运行 Android 真机端到端验收套件（Dev 全链路 + ReadOnly 权限隔离）
python .\tools\agent\aurora_cli.py verify --suite android --serial <serial> --out-dir .\tools\out\agent_android
```

## 4. CharacterSample 构建与真机运行

从仓库根目录执行以下命令。CharacterSample 和 FBXViewer 的包名、Agent Socket 相互独立，可同时安装。两者的 Gradle 调试 APK 输出路径相同，请先安装或另存所需 APK 再切换构建目标。

```powershell
# 准备桌面烘焙程序，首次运行或材质资源变化时执行
.\build.bat -Modules "CharacterSample" -Config Release -Backend Vulkan
python -B .\tools\prepare_android_character.py --exe .\Binaries\Character-vk-release\CharacterSample.exe

# 仅编译原生库可将 Apk 改为 NativeOnly
powershell -ExecutionPolicy Bypass -File .\tools\build_android.ps1 -Sample CharacterSample -Mode Apk -Abi arm64-v8a -Config Debug
adb -s <serial> install -r .\android\app\build\outputs\apk\debug\app-debug.apk
adb -s <serial> shell am start -W -n com.gaengine.character/.MainActivity --es demo station --es agent_mode dev
```

- 普通启动默认进入 `station`。指定 `--es demo baseline` 可单独核对角色、动画和相机。首次启动会在工作线程按资源版本释放文件。先检查 `surface_ready`，再发送场景命令。
- 使用 Gradle 直接打包时传入 `-PgaSample=CharacterSample -PgaAbi=arm64-v8a`。两种打包入口都会核对 `intermediate/android/character-assets.json` 和 `character-assets/` 下的资源。修改 `dev/data/sample/character/mobile.cfg` 后重新打 APK 即可。烘焙依赖变化或产物损坏会重新调用桌面程序，也可主动使用上方命令指定烘焙程序。
- CharacterSample 使用 Socket，无需 FBXViewer 广播接收器。连接现有进程时同时传入包名和 Socket。指定 `--es agent_mode readonly` 可检查写操作被拒绝。

```powershell
python .\tools\agent\aurora_cli.py status --android --serial <serial> --package com.gaengine.character --socket aurora_character
python .\tools\agent\aurora_cli.py screenshot --android --serial <serial> --package com.gaengine.character --socket aurora_character --output .\tools\out\agent_android_character\shot.png
python .\tools\agent\aurora_cli.py verify --suite android-character --serial <serial> --out-dir .\tools\out\agent_android_character
```

默认套件依次启动 baseline、station、particles、inspection、outdoor-lighting 和 night-lighting。运行前会停止独立的 CharacterSample 包，运行后会结束本次实例。使用当前工作树对应的 APK，脚本会对照 [mobile.cfg](../../../dev/data/sample/character/mobile.cfg) 校验实际生效的参数。夜景逐一开关 128 盏灯并拉回图片，完整测试需要数分钟。

```powershell
foreach ($scene in 'projectors','ridge','depot','rt-flat') {
    python -B .\tools\agent\aurora_cli.py verify --suite android-character --serial <serial> --scenario $scene --out-dir .\tools\out\agent_android_character
}
python -B .\tools\agent\verify_android_lifecycle.py --serial <serial> --out-dir .\tools\out\android_lifecycle
```

夜景逐灯检查后保持模拟暂停，在同一帧将紧凑索引切到位掩码再恢复。检查 `encoding_words` 中的 `bitmask` 为 9、`compact` 为 2，且两次读回的 RGB 均与 `restored.png` 一致。

`projectors` 在默认移动配置下检查 5 盏局部灯和 5 个局部阴影槽。逐次关闭和恢复第 5 盏投影灯，比较两球的红色通道，验证分层接收、四灯回退及恢复后的像素一致性。视图灯表和每簇 4 盏上限分别检查。

人工复核时同时使用左侧摇杆、右侧视角和跳跃。按 Home 键再返回，检查触点已释放、角色位置和场景恢复、画面持续更新。暂停模拟后执行截图或诊断刷新，检查模拟帧号保持不变。

### 真机性能测量

需要同帧 GPU 与 CPU 关联、Vulkan 物理通道、变体对照或离线交互报告时，使用[移动性能采集指南](../../architecture/android-performance-capture.md)。下方基础脚本继续支持旧的帧统计和实际呈现测试。

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\build_android.ps1 -Sample CharacterSample -Mode Apk -Abi arm64-v8a -Config Profile
adb -s <serial> install -r .\android\app\build\outputs\apk\profile\app-profile.apk
```

`Profile` 仅支持 `-Mode Apk`。此变体以 `-O2 -DNDEBUG` 编译原生代码，关闭 Jolt 调试断言，保留调试签名和 `debuggable` 以便 `run-as` 拉取截图。与 Debug 使用相同包名，同一调试签名下可覆盖安装。Profile 输出独立于 Debug 和 Release，供真机测量使用。比较性能时固定 APK、设备、分辨率和镜头，并注明使用的构建配置。

同一 Profile APK 下用下面的命令依次测移动参数、引擎默认值和恢复后的移动参数。默认测试户外固定镜头和夜景 128 灯俯视镜头。每轮预热 12 帧，随后记录 60 帧，生成逐帧数据、截图、进程内存快照和统计。截图和深度导出在计时段之外。夜景逐灯验证另用上方验收命令。参数含义见[移动渲染参数](../../architecture/mobile-rendering.md)。

```powershell
python -B .\tools\agent\benchmark_android_character.py --serial <serial> --out-dir .\tools\out\android_ab
```

使用 `--breakdown` 依次测试默认预算、每簇 8 盏、9 次 PCF、64 像素分块和恢复后的默认预算。三个对照都只改一个画质参数，视图始终能容纳 128 盏局部灯。每次测量保留帧耗、截图、内存和电池温度。只有画质预算相同时才要求像素相同。比较两个 APK 时请分别保存两份采样结果，用[性能报告工具](../../architecture/android-performance-capture.md)按默认预算对照。

```powershell
python -B .\tools\agent\benchmark_android_character.py --serial <serial> --breakdown --frames 20 --out-dir .\tools\out\android_breakdown
python -B .\tools\agent\benchmark_android_present.py --serial <serial> --seconds 20 --out-dir .\tools\out\android_present
python -B .\tools\agent\benchmark_android_present.py --serial <serial> --seconds 12 --orbit --out-dir .\tools\out\android_present
```

呈现测试在进入实时模式前关闭分析器，预热 4 秒，轮询已连接设备上本应用的 SurfaceView 图层。使用 SurfaceFlinger 的 `--latency` 第二列，去重并剔除未呈现标记，检查相邻采样窗口重叠。平均 FPS 按实际显示间隔计算，同时记录引擎计数、间隔 P50/P95、最慢间隔和超过 34 ms 的次数。图层不提供时间戳、轮询丢帧或窗口切换会中止该次测试。固定镜头包括户外 1、4 与夜景 2、1，可通过 `--scenario` 限制场景。`--orbit` 由视角 0 的触摸拖拽驱动，记录转角。拖拽持续 300 帧，更快的设备或更长的采样窗口可能包含转动结束后的静止帧。两种工具都会独立启动和停止样例。

以下离线命令在临时目录验证烘焙缓存，核对 APK 中的 ARM64 库、资源清单、KTX2、粒子遮罩和 SPIR-V 描述符。可选参数 `--desktop-spirv` 用于比较同版本桌面 Vulkan 构建的公共绑定和存储图像格式。两份移动专用纯色 PS 单独检查与原 PS 的差集，要求无四类材质图且保留聚簇灯表。运行时无需连接手机。

```powershell
python -B .\tools\agent\tests\test_android_character_assets.py --apk .\android\app\build\outputs\apk\profile\app-profile.apk --desktop-spirv .\intermediate\windows\Vulkan\Debug\fbxviewer-vulkan-spirv -v
```

在开发会话测量帧耗时时，先通过 SDK 调用 `client.cvar_set("prof.Enabled", True)` 并预热，再读取 `client.step(120, 1 / 60, timings=True)["result"]["frame_timings"]`。其中 `frame_time_ms` 包含更新、渲染、UI 和呈现的宿主时间，`gpu_stages` 中的 `Frame` 来自场景 GPU 时间戳，可能延迟返回。设备不支持时间戳或结果尚未就绪时数组为空，统计时记录有效样本量，避免将缺失值计为 0。结束后恢复原有分析开关和模拟状态。

## 5. 验收检查项

- `host.platform == "android"`、`host.renderer == "vulkan"`、`host.surface_ready == true`
- FBXViewer 触控拖拽验证前先调用 `fbxviewer.set_sidebar({"collapsed": true})` 收起移动端侧边栏
- `logs.query(min_severity="error")` 为 0 且 `logcat` 无 `Validation Error`
- 若真机设置锁屏密码导致 `surface_ready == false`，请手动解锁屏幕后重试
