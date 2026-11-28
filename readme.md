# GaEngine

## Windows DX11

在仓库根目录执行以下命令。需要 Visual Studio 2019 的 C++ 桌面开发工具、Windows SDK 和 CMake。

```powershell
cmake -S source -B build/dx11 -G "Visual Studio 16 2019" -A x64 -DUSE_DX11=ON
cmake --build build/dx11 --config Debug --target SampleDX11 --parallel
.\Binaries\SampleDX11.exe
```

`SampleDX11` 默认显示深色背景上的青色三角形。几何和 HLSL 都随源码提供。
拖动窗口边缘，随后最小化并恢复，确认三角形仍可见。关闭窗口后，构建和运行期间的 DX11 错误可分别在构建输出和启动目录下的 `GaEngine.log` 中查看。
安装 Windows 的 Graphics Tools 可在 Debug 构建中启用 DX11 调试层，存活对象报告会输出到调试器。

## Android 构建

见 [android/README.md](android/README.md)：用 Android Studio 打开 `android` 目录即可同步并打出 Debug APK（阶段 0：EGL + OpenGL ES 3.1 清屏演示）。
