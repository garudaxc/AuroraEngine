# GaEngine Android

本目录为 **Gradle + CMake NDK** 工程：Java `SurfaceView` + JNI + **独立 Native 渲染/工作线程 (`AndroidHost`)** + 轻量系统抽象层 (`ga_platform_android`) + EGL/GLES3 后端，请求 **OpenGL ES 3.1** 上下文（失败时回退 ES 3.0）。

## 环境要求

- Android Studio（推荐 **Ladybug / Meerkat** 或更新版本）或已安装 **Android SDK + NDK + CMake**
- **JDK 17 或更高**（当前工程锁定 **AGP 8.13.0 + Gradle 8.13**，支持 Android Studio 自带 JBR 17/21）
- 环境变量或配置建议：`android/local.properties` 中的 `sdk.dir` 指向 SDK 根目录；`JAVA_HOME` 或 `android/gradle.properties` 中的 `org.gradle.java.home` 指向 JDK 17+

## 工具链版本（与当前仓库配置一致）

| 项 | 配置位置 | 当前值 |
|----|----------|--------|
| AGP | 根目录 `build.gradle.kts` | **8.13.0**（需 **JDK 17+**） |
| Gradle Wrapper | `gradle-wrapper.properties` | **8.13**（腾讯云镜像） |
| `compileSdk` / `targetSdk` | `app/build.gradle.kts` | **34**（需已安装 `platforms/android-34`） |
| `minSdk` | `app/build.gradle.kts` | **24** |
| NDK | `app/build.gradle.kts` `ndkVersion` | **25.2.9519653**（与 `Sdk/ndk/25.2.9519653` 一致） |
| CMake | `externalNativeBuild.cmake.version` | **3.22.1** |
| Java 字节码 | `compileOptions` | **17**（与 AGP 8.13 + JDK 17+ 一致） |
| STL | `externalNativeBuild.cmake.arguments` | **c++_shared**（C++17） |

自检（PowerShell）：

```powershell
.\tools\check_android_toolchain.ps1
```

根据环境变量生成 `android/local.properties`：

```powershell
.\tools\write_android_local_properties.ps1
```

## 命令行构建与验证

仓库根目录下提供了统一的 Android 构建脚本 `tools/build_android.ps1`：

```powershell
# 仅使用 NDK + Ninja 交叉编译原生库（无需启动 Android Studio）
.\tools\build_android.ps1 -Mode NativeOnly -Abi arm64-v8a

# 打包 Debug APK（自动定位 JDK 17+ 与 gradlew / 本地缓存 Gradle 8.13）
.\tools\build_android.ps1 -Mode Apk

# 同时执行 Native 校验与 Debug APK 打包
.\tools\build_android.ps1 -Mode All
```

## Gradle 分发（腾讯云镜像）

[`gradle/wrapper/gradle-wrapper.properties`](gradle/wrapper/gradle-wrapper.properties) 中的 `distributionUrl` 已指向 **腾讯云 Gradle 镜像**：  
[https://mirrors.cloud.tencent.com/gradle/](https://mirrors.cloud.tencent.com/gradle/)  
首次 Sync / 执行 `gradlew` 时会从该镜像下载 Gradle 发行包（当前为 **8.13** `*-bin.zip`，与 AGP 8.13.0 配套）。

## 首次使用 Android Studio 构建

1. 用 Android Studio 选择 **Open** → 打开本仓库下的 **`android`** 文件夹（不是仓库根目录）。
2. 等待 Gradle Sync。若提示缺少 `gradle-wrapper.jar`，可任选其一：
   - 在 Studio 中按提示使用内置 Gradle 修复；或
   - 在能联网的机器上运行仓库内脚本：  
     `powershell -ExecutionPolicy Bypass -File ..\tools\setup_android_gradle_wrapper.ps1`
   - 或本机已安装 Gradle 8.13 时：在 `android` 目录执行 `gradle wrapper`。
3. 若未自动生成 `local.properties`：可先运行 `..\tools\write_android_local_properties.ps1`，或手动复制 [`local.properties.example`](local.properties.example) 为 `local.properties` 并修改 `sdk.dir`。
4. 菜单 **Build → Build Bundle(s) / APK(s) → Build APK(s)**。  
   Debug 包路径一般为：  
   `android/app/build/outputs/apk/debug/app-debug.apk`
5. 安装：`adb install -r app\build\outputs\apk\debug\app-debug.apk`

`logcat` 过滤 `GaEngine` 可查看引擎核心、生命周期、路径与 GLES/EGL 日志。

## ABI

默认打包 **arm64-v8a、armeabi-v7a、x86_64**（可在 `app/build.gradle.kts` 的 `ndk.abiFilters` 中修改）。

## 代码与模块分层

- **`ga_android_build_config`**（`source/cmake/AndroidEngine.cmake`）：共享 C++17 编译选项、`GA_PLATFORM_ANDROID=1` 与头文件路径。
- **`ga_platform_android`**（`source/platform/android/`）：非 RHI 系统抽象实现，包括 `PlatformAndroid`（OS/路径）、`AndroidFileSystem`（`AAssetManager` + 内部存储）、`AndroidHost`（独立 Native 工作/渲染线程与三层生命周期调度）、`InputAndroid`、`ConsoleAndroid`、`GuiAndroid`、`LogBackendAndroid`。
- **`gaengine_core`**（`source/cmake/AndroidEngine.cmake`）：链接 `ga_platform_android`，打包 `EngineCoreSources.cmake` 中跨平台核心源码（`Log`、`Timer`、`Thread`、`Config`、`CmdSystem`、`CVar`、`Math`、`Scene`、`Animation`、`Shader`、`GltfMeshLoader` 等）以及 EGL/GLES 后端。
- **`gaengine_native`**（`android/app/src/main/cpp/CMakeLists.txt`）：薄 JNI 胶水层 `native_bridge.cpp` 与示例渲染回调，最终产出 `libgaengine_native.so`。

## 故障排除：`[CXX1104] NDK from ndk.dir ... disagrees with android.ndkVersion`

表示 **`local.properties` 里 `ndk.dir` 指向的 NDK 版本** 与 **`app/build.gradle.kts` 的 `ndkVersion`** 不一致。

- **推荐（本仓库默认 `ndkVersion = 25.2.9519653`）**  
  打开 `android/local.properties`，**删除整行 `ndk.dir=...`**，并在 **SDK Manager** 中安装 **NDK 25.2.9519653**，让 Gradle 使用 `sdk.dir\ndk\25.2.9519653`。
