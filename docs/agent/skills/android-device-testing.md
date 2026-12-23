# Android 真机 Agent 调试与自动验收指南

本文档说明如何构建、安装并通过统一的 `AgentServer` 控制平面与 `tools/agent/` Python SDK/CLI 连接 Android 真机。

## 1. 架构与传输通道

- Android 端（`source/platform/android/AndroidHost.cpp` + `android/app/src/main/cpp/AndroidFbxViewerApp.cpp`）与 Windows 端共享同一套 `AgentServer`、`SimulationControl`、`InspectHub`、`CheckpointRegistry`、`InputInjector`（含触控注入）与 `RhiDebugTracker`。
- **首选低延迟通道**：Linux Abstract Unix Domain Socket（默认 `localabstract:aurora_agent`），无需 `INTERNET` 权限，不受 `am broadcast` 长度与引号转义限制；通过 `adb forward tcp:<port> localabstract:aurora_agent` 转发，支持单行 JSON 无损通信。
- **兼容广播通道**：保留 `com.gaengine.app.ADB_MESSAGE`（`tools/android_adb_msg.ps1`），支持原有 `ping`/`get_state`/`open_model`/`open_sample`/`set_wireframe`/`set_surface`/`set_sidebar`/`align_view`/`fit_view`/`console`/`help`，并新增 `cmd="agent"` 透传完整 JSON 信封。
- **PNG 读回**：`source/platform/android/FrameReadbackAndroid.cpp` 使用 NDK 内置 `zlib` 写出标准 8-bit RGBA PNG 至应用私有目录（`<cacheDir>/agent_out/`），再经 `adb exec-out run-as com.gaengine.app cat <path>` 拉回主机。

## 2. 构建与安装

```powershell
# 构建arm64-v8a Debug APK（自动编译 Android Vulkan 着色器资产）
powershell -ExecutionPolicy Bypass -File .\tools\build_android.ps1 -Mode Apk -Abi arm64-v8a -Config Debug

# 安装至已连接真机
adb -s <serial> install -r .\android\app\build\outputs\apk\debug\app-debug.apk
```

启动参数（通过 `am start` Intent extras 传入）：

- `--es agent_mode dev|readonly`（默认 `dev`）
- `--es agent_socket <name>`（默认 `aurora_agent`）

## 3. 常用验证命令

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

## 4. 验收检查项

- `host.platform == "android"`、`host.renderer == "vulkan"`、`host.surface_ready == true`
- 触控拖拽验证前先调用 `fbxviewer.set_sidebar({"collapsed": true})` 收起移动端侧边栏
- `logs.query(min_severity="error")` 为 0 且 `logcat` 无 `Validation Error`
- 若真机设置锁屏密码导致 `surface_ready == false`，请手动解锁屏幕后重试
