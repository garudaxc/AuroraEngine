# GaEngine Android（Vulkan 1.1、FBXViewer 和 CharacterSample）

本目录为 **Gradle + CMake NDK** 工程：Java `SurfaceView` + JNI + **独立 Native 渲染/工作线程 (`AndroidHost`)** + **Vulkan 1.1 RHI (`ga_vulkan`)**。默认构建 FBXViewer（`ga_fbxviewer_core`）。加入 `-Sample CharacterSample` 即可构建独立的角色示例（`ga_character_core`）。

CharacterSample 使用短边 1080 的移动性能档，最多 128 盏局部灯入表、每簇 4 盏。详见[参数](../docs/architecture/mobile-rendering.md)、[验收数据](../docs/architecture/android-character-performance.md)和[复跑命令](../docs/agent/skills/android-device-testing.md)。

> **关于 Android GLES 支持的说明**：
> 本构建链路已移除 Android OpenGL ES / EGL（`OpenGLContextEGL`、`GLESRenderDeviceAndroid`、`AndroidOpenGLTestApp`、`GLESv3` / `EGL`），统一切换为 **Vulkan 1.1**。原有 GLES 源码仍完整保留在仓库（`source/platform/android/` 与 `android/app/src/main/cpp/`）中作为历史参考，未被删除。

## 环境要求

- Android Studio（推荐 **Ladybug / Meerkat** 或更新版本）或已安装 **Android SDK + NDK + CMake**
- **JDK 17 或更高**（当前工程锁定 **AGP 8.13.0 + Gradle 8.13**，支持 Android Studio 自带 JBR 17/21）
- **LunarG Vulkan SDK**（需设置环境变量 `VULKAN_SDK`，用于构建期自动编译 `dev/data/shader/dx11/*.shader` 为 Vulkan 1.1 SPIR-V 以及提供 `Source/SPIRV-Reflect/spirv_reflect.c`）
- 环境变量或配置建议：`android/local.properties` 中的 `sdk.dir` 指向 SDK 根目录；`JAVA_HOME` 或 `android/gradle.properties` 中的 `org.gradle.java.home` 指向 JDK 17+

## 工具链版本（与当前仓库配置一致）

| 项 | 配置位置 | 当前值 |
|----|----------|--------|
| AGP | 根目录 `build.gradle.kts` | **8.13.0**（需 **JDK 17+**） |
| Gradle Wrapper | `gradle-wrapper.properties` | **8.13**（腾讯云镜像） |
| `compileSdk` / `targetSdk` | `app/build.gradle.kts` | **34**（需已安装 `platforms/android-34`） |
| `minSdk` | `app/build.gradle.kts` | **24**（Android 7.0，Vulkan 硬件要求 1.1：`0x401000`） |
| NDK | `app/build.gradle.kts` `ndkVersion` | **25.2.9519653**（与 `Sdk/ndk/25.2.9519653` 一致） |
| CMake | `externalNativeBuild.cmake.version` | **3.22.1** |
| Java 字节码 | `compileOptions` | **17**（与 AGP 8.13 + JDK 17+ 一致） |
| STL | `externalNativeBuild.cmake.arguments` | **c++_shared**（C++17） |

自检（PowerShell）：

```powershell
.\tools\check_android_toolchain.ps1
```

## 命令行构建与验证

仓库根目录下提供了统一的 Android 构建脚本 `tools/build_android.ps1`：

```powershell
# 仅使用 NDK + Ninja 交叉编译原生库（需已设置 VULKAN_SDK）
.\tools\build_android.ps1 -Mode NativeOnly -Abi arm64-v8a

# 自动编译 SPIR-V Shader + 打包示例 FBX + 生成 Debug APK
.\tools\build_android.ps1 -Mode Apk

# 同时执行 Native 校验与 Debug APK 打包
.\tools\build_android.ps1 -Mode All
```

## CharacterSample

先准备桌面 Vulkan 版 CharacterSample 用于烘焙材质和粒子密度图，再从仓库根目录执行 `.\tools\build_android.ps1 -Sample CharacterSample -Mode Apk -Abi arm64-v8a`。应用包名为 `com.gaengine.character`，默认场景为 `station`，Agent 使用 `aurora_character`。完整步骤见[真机测试指南](../docs/agent/skills/android-device-testing.md#4-charactersample-构建与真机运行)。

## FBXViewer 内置资产与真机功能

构建期间 `prepareVulkanAssets` 任务会调用 [`tools/compile_android_vulkan_shaders.ps1`](../tools/compile_android_vulkan_shaders.ps1) 自动生成并打包到 `android/app/build/generated/ga_assets/`：

- **`assets/fbxviewer.vulkan/`**：由 `dev/data/shader/dx11/*.shader` 编译并通过 `spirv-val` 校验的 Vulkan 1.1 SPIR-V 着色器。
- **`assets/sample/`**：内置示例 FBX 模型（`material-uv.fbx`、`cube.fbx`、`vertex-attributes.fbx`、`animation/model.fbx`、`animation/motions.fbx`），首次启动自动同步至应用私有目录 `filesDir/sample/`。

真机交互：
- **默认沉浸式全屏**：启动与恢复时自动隐藏状态栏与导航栏，支持刘海/挖孔屏区域延伸（`shortEdges`），从屏幕边缘滑动可临时呼出系统栏。
- **单指拖动**：旋转模型
- **双指捏合 / 拖动**：缩放与平移视图
- **Inspector 侧边栏**（支持 `Hide` / `Inspector` 折叠切换）：切换 Unlit / Lit / PBR 材质、FXAA、环境与光照、骨骼动画播放、UV 空间视图、内置 `Sample` 切换，以及 **`Open FBX...`** 调起 Android 系统文件选择器（`ACTION_OPEN_DOCUMENT`）加载本机 `.fbx` 模型。

## 通过 ADB 向 App 发送消息

`MainActivity` 动态注册了 `com.gaengine.app.ADB_MESSAGE` 广播接收器，通过 `adb shell am broadcast` 将消息投递到 `AndroidHost` 工作线程执行，并同步返回单行 JSON 结果（`{"ok":true,"result":...}` 或 `{"ok":false,"error":...}`）。

### 使用 PowerShell 封装脚本（推荐）

```powershell
# 探活与查询渲染分辨率 / 生命周期状态
.\tools\android_adb_msg.ps1 -Command ping

# 查看全部可用指令
.\tools\android_adb_msg.ps1 -Command help

# 执行引擎控制台命令 / 读写 CVar
.\tools\android_adb_msg.ps1 -Console "cvar.list"
.\tools\android_adb_msg.ps1 -Console "fbxviewer.model"
.\tools\android_adb_msg.ps1 -Console "fbxviewer.FontSize 22"

# 控制 FBXViewer
.\tools\android_adb_msg.ps1 -Command get_state
.\tools\android_adb_msg.ps1 -Command open_sample -Parameters @{ name = "Cube" }
.\tools\android_adb_msg.ps1 -Command open_model -Parameters @{ path = "sample/cube.fbx" }
.\tools\android_adb_msg.ps1 -Command set_wireframe -Parameters @{ mode = "overlay" }
.\tools\android_adb_msg.ps1 -Command set_sidebar -Parameters @{ collapsed = $true }
.\tools\android_adb_msg.ps1 -Command align_view -Parameters @{ axis = "top" }
.\tools\android_adb_msg.ps1 -Command fit_view
```

### 直接使用 `adb shell am broadcast`

```powershell
adb shell am broadcast -p com.gaengine.app -a com.gaengine.app.ADB_MESSAGE --es cmd ping
adb shell am broadcast -p com.gaengine.app -a com.gaengine.app.ADB_MESSAGE --es console "fbxviewer.model"
adb shell am broadcast -p com.gaengine.app -a com.gaengine.app.ADB_MESSAGE --es cmd set_wireframe --es mode overlay
```

## 代码与模块分层

- **`ga_android_build_config`**（`source/cmake/AndroidEngine.cmake`）：共享 C++17 编译选项、`GA_PLATFORM_ANDROID=1`、`USE_VULKAN=1`、`VK_USE_PLATFORM_ANDROID_KHR=1`。
- **`ga_platform_android`**：非 RHI 系统抽象实现（`PlatformAndroid`、`AndroidFileSystem`、`AndroidHost`、`InputAndroid`、`ConsoleAndroid`、`GuiAndroid`、`LogBackendAndroid`）。
- **`ga_vulkan`**：跨平台 Vulkan 1.1 RHI（`RendererVulkan`、`VulkanShaderAssets`），在 Android 上使用 `VK_KHR_android_surface` 与 `ImGuiAndroid`。
- **`ga_fbxviewer_core`**：与 Windows 桌面端共享的跨平台 FBXViewer 核心（`FbxScene`、`FbxAnimation`、`FbxTextureRouting`、`TextureChannelScript`、`FbxPreviewView`、`FbxPreviewSession`、`FbxPreviewRenderer`、`FbxPreviewUi`、`FbxPreviewController`）。
- **`gaengine_native`**：Android 宿主入口（`native_bridge.cpp`、`AndroidFbxViewerApp.cpp`），产出 `libgaengine_native.so`。
