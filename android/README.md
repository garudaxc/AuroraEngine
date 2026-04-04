# GaEngine Android（阶段 0）

本目录为 **Gradle + CMake NDK** 最小可运行工程：Java `SurfaceView` + JNI + **EGL**，请求 **OpenGL ES 3.1** 上下文（失败时回退 ES 3.0），每帧清屏为深绿色。

## 环境要求

- Android Studio（推荐 **Hedgehog 2023.1.1+**）或已安装 **Android SDK + NDK + CMake**
- **JDK 11 或更高**（当前锁定 **AGP 7.4.2**，可与 **Unity / 旧环境自带的 OpenJDK 11** 一起用）
- 若升级到 **AGP 8.x**，需 **JDK 17+**，并同步把 `compileOptions` 改为 17、Gradle/Wrapper 升到 8.x
- 环境变量建议：`ANDROID_SDK_ROOT`（或 `ANDROID_HOME`）指向 SDK 根目录；`JAVA_HOME` 指向用于 Gradle 的 JDK

## 工具链版本（与当前仓库配置一致）

| 项 | 配置位置 | 当前值 |
|----|----------|--------|
| AGP | 根目录 `build.gradle.kts` | **7.4.2**（需 **JDK 11+**） |
| Gradle Wrapper | `gradle-wrapper.properties` | **7.6.4**（腾讯云镜像） |
| `compileSdk` / `targetSdk` | `app/build.gradle.kts` | **34**（需已安装 `platforms/android-34`） |
| NDK | `android { ndkVersion = ... }` | **25.2.9519653**（与 `Sdk/ndk/25.2.9519653` 一致；本机不同请改此字段） |
| CMake | `externalNativeBuild.cmake.version` | **3.22.1** |
| Java 字节码 | `compileOptions` | **11**（与 AGP 7.4 + JDK 11 一致） |

自检（PowerShell）：

```powershell
.\tools\check_android_toolchain.ps1
```

根据环境变量生成 `android/local.properties`：

```powershell
.\tools\write_android_local_properties.ps1
```

## Gradle 分发（腾讯云镜像）

[`gradle/wrapper/gradle-wrapper.properties`](gradle/wrapper/gradle-wrapper.properties) 中的 `distributionUrl` 已指向 **腾讯云 Gradle 镜像**：  
[https://mirrors.cloud.tencent.com/gradle/](https://mirrors.cloud.tencent.com/gradle/)  
首次 Sync / 执行 `gradlew` 时会从该镜像下载 Gradle 发行包（当前为 **7.6.4** `*-bin.zip`，与 AGP 7.4.x 配套；若镜像缺文件可改版本号或改回 `https\://services.gradle.org/distributions/...`）。

## 首次构建（推荐）

1. 用 Android Studio 选择 **Open** → 打开本仓库下的 **`android`** 文件夹（不是仓库根目录）。
2. 等待 Gradle Sync。若提示缺少 `gradle-wrapper.jar`，可任选其一：
   - 在 Studio 中按提示使用内置 Gradle 修复；或
   - 在能联网的机器上运行仓库内脚本：  
     `powershell -ExecutionPolicy Bypass -File ..\tools\setup_android_gradle_wrapper.ps1`
   - 或本机已安装 Gradle 时：在 `android` 目录执行 `gradle wrapper`。
3. 若未自动生成 `local.properties`：可先运行 `..\tools\write_android_local_properties.ps1`（读取 `ANDROID_SDK_ROOT` / `ANDROID_HOME`），或手动复制 [`local.properties.example`](local.properties.example) 为 `local.properties` 并修改 `sdk.dir`。

4. 菜单 **Build → Build Bundle(s) / APK(s) → Build APK(s)**。  
   Debug 包路径一般为：  
   `android/app/build/outputs/apk/debug/app-debug.apk`

5. 安装：`adb install -r app\build\outputs\apk\debug\app-debug.apk`

启动后应看到全屏深绿背景；`logcat` 过滤 `GaEngineNative` 可查看 EGL/GL 版本日志。

## 命令行（需先有 `gradle-wrapper.jar`）

```bat
cd android
gradlew.bat assembleDebug
```

## ABI

默认打包 **arm64-v8a、armeabi-v7a、x86_64**（可在 `app/build.gradle.kts` 的 `ndk.abiFilters` 中修改）。

## 与主引擎的关系

当前 **未链接** `source/engine` 静态库，仅验证 NDK 与 GLES 链路。Windows 主工程已将 **`IRenderDevice::CreateDevice`** 迁入 [`source/engine/RenderDeviceFactory.cpp`](../../source/engine/RenderDeviceFactory.cpp)（含 `__ANDROID__` 占位分支）。下一步：在 `app` 的 CMake 中增加 `engine` 静态库、实现 **EGL + GLES** 的 `CreateOpenGLDevice`，并拆分 `OpenGLRenderDevice` 中的 WGL 代码。

## 故障排除：`ComponentSelectionReason.getDescription()` / Unable to find method

多为 **Gradle 8.x 与 AGP 7.4.x 混用**：Gradle 8 调整了依赖解析 API，AGP 7.4 仍按旧 API 调用，同步阶段就会报错。

按顺序尝试：

1. **强制使用 Wrapper 中的 Gradle 7.6.x**  
   Android Studio：**Settings → Build, Execution, Deployment → Build Tools → Gradle**  
   - **Gradle distribution** 选 **Gradle Wrapper**（不要选本机 Gradle 8+ 或「Download 8.x」覆盖工程）。  
   - 或在仓库根执行：  
     `powershell -ExecutionPolicy Bypass -File ..\tools\write_android_studio_gradle_wrapper.ps1`  
     会在 `android/.idea/gradle.xml` 写入 `distributionType=WRAPPER`（该目录通常被 gitignore，仅本机生效）。

2. **停掉守护进程并清工程缓存**  
   `powershell -ExecutionPolicy Bypass -File ..\tools\fix_gradle_sync_cache.ps1`  
   然后 Studio：**File → Invalidate Caches → Invalidate and Restart**。

3. **仍异常时** 再删用户级缓存（较激进）：关闭 Studio 后删除 `%USERPROFILE%\.gradle\caches`，下次 Sync 会重新下载依赖。

若你希望长期使用 **Android Studio 新版默认的 Gradle 8+**，需把工程升级到 **AGP 8.x + JDK 17**，而不是继续停留在 AGP 7.4 + JDK 11。

## 故障排除：`[CXX1104] NDK from ndk.dir ... disagrees with android.ndkVersion`

表示 **`local.properties` 里 `ndk.dir` 指向的 NDK 版本** 与 **`app/build.gradle.kts` 的 `ndkVersion`** 不一致。

- **推荐（本仓库默认 `ndkVersion = 25.2.9519653`）**  
  打开 `android/local.properties`，**删除整行 `ndk.dir=...`**（Unity 升级常会写入 Unity 自带 NDK）。  
  在 **SDK Manager** 中安装 **NDK 25.2.9519653**（或你 `Sdk\ndk\` 下已有同名目录），让 Gradle 使用 `sdk.dir\ndk\25.2.9519653`。

- **若坚持用 Unity 自带 NDK（多为 23.1.x）**  
  保留 `ndk.dir` 指向 Unity，并把 `app/build.gradle.kts` 里的 `ndkVersion` 改成与 Unity 目录名一致，例如 **`"23.1.7779620"`**。
