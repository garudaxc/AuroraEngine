# HarmonyOS 真机 Agent 调试与自动验收指南

本文档说明如何构建、安装并通过统一的 `AgentServer` 控制平面与 `tools/agent/` Python SDK/CLI 连接 HarmonyOS 真机。

## 1. 架构与共享复用

- HarmonyOS 端（`source/platform/ohos/HarmonyHost.cpp` + `harmonyos/entry/src/main/cpp/ViewerBridge.cpp`）与 Android 端共享 `source/platform/mobile/` 下的公共基础设施：
  - `MobileFrameReadback.cpp`：基于 NDK/OHOS `zlib` 的无损 RGBA8 PNG 编码器（写入应用私有目录 `<cacheDir>/agent_out/`）。
  - `MobileAgentSocket.h/.cpp`：支持 `localabstract:<name>` 与 `tcp:<port>`（严格绑定 `127.0.0.1`）双模式 POSIX Socket 服务端。
  - `MobileFbxViewer`：统一注册 `fbxviewer.*` 领域命令、`"fbxviewer"` 自省节点与检查点域。
- **传输通道**：HarmonyOS 真机（API 26）首选 `hdc fport tcp:<local> tcp:19801`（严格绑定 `127.0.0.1`，实测延迟 16–31 ms，`module.json5` 已声明普通权限 `ohos.permission.INTERNET`）；同时保留 `localabstract:<name>` 支持。
- **截图拉回**：通过 `hdc file recv -b com.gaengine.fbxviewer <rel_sandbox_path> <local_path>` 将 `<cacheDir>/agent_out/` 下的 PNG 拉回主机。

## 2. 构建与安装

```powershell
$env:DEVECO_HOME = 'E:\Program Files\DevEco Studio'
$env:VULKAN_SDK = 'E:\VulkanSDK\1.4.363.1'

# 仅交叉编译 Native 库
powershell -ExecutionPolicy Bypass -File .\tools\build_harmonyos.ps1 -Mode NativeOnly -Config Debug

# 编译着色器并打包签名 HAP
powershell -ExecutionPolicy Bypass -File .\tools\build_harmonyos.ps1 -Mode Hap -Config Debug

# 安装至已连接华为真机
hdc -t <serial> install -r .\harmonyos\entry\build\default\outputs\default\entry-default-signed.hap
```

启动参数（通过 `aa start --ps` 传入）：

- `--ps agent_mode dev|readonly`（默认 `dev`）
- `--ps agent_socket localabstract:aurora_agent|tcp:19801`（默认 `localabstract:aurora_agent`）

## 3. 常用验证命令

```powershell
# 交互式 CLI 直连真机
python .\tools\agent\aurora_cli.py status --harmonyos --serial <serial>
python .\tools\agent\aurora_cli.py capabilities --harmonyos --serial <serial> --detail full
python .\tools\agent\aurora_cli.py screenshot --harmonyos --serial <serial> --output .\tools\out\agent_harmonyos\shot.png
python .\tools\agent\aurora_cli.py input --harmonyos --serial <serial> touch-drag --from 0.55 0.50 --to 0.70 0.45 --frames 10 --normalized
python .\tools\agent\aurora_cli.py rhi --harmonyos --serial <serial> capture --detail summary

# 一键运行 HarmonyOS 真机端到端验收套件（Dev 全链路 + ReadOnly 权限隔离）
python .\tools\agent\aurora_cli.py verify --suite harmonyos --serial <serial> --out-dir .\tools\out\agent_harmonyos
```

## 4. 验收检查项

- `host.platform == "harmonyos"`、`host.renderer == "vulkan"`、`host.surface_ready == true`
- 触控验证采用立体 `Cube` 模型（`touch_drag` 旋转 + `touch_pinch` 缩放）
- `logs.query(min_severity="error")` 为 0 且 `hilog -x -T GaEngine` 无 Vulkan `Validation Error`
- 若真机设置锁屏密码导致 `surface_ready == false`，请手动解锁屏幕后重试
