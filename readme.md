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

## Windows FBXViewer

`FBXViewer` 是独立的 DX11 静态模型预览工具。它使用仓库内固定版本的 ufbx，构建时可离线完成。在仓库根目录运行：

```powershell
cmake -S source -B build/fbxviewer -G "Visual Studio 16 2019" -A x64 -DUSE_DX11=ON '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>'
cmake --build build/fbxviewer --config Release --target FBXViewer FBXViewerSwitchTest --parallel
$viewer = '.\build\fbxviewer\Release\FBXViewer.exe'
$model = '.\tests\assets\fbx\cube.fbx'
& $viewer $model
& $viewer --inspect $model --output .\build\model.json
& $viewer --render $model --output .\build\solid.png
& $viewer --render $model --output .\build\wireframe.png --mode wireframe
.\tools\verify_fbx.ps1 -SwitchTest .\build\fbxviewer\Release\FBXViewerSwitchTest.exe
```

双击 EXE 可进入空窗口，再用「Open FBX…」、`Ctrl+O` 或拖放打开模型。新模型加载成功后会在同一窗口重新取景，打开失败时保留当前模型、相机和节点选择。
左侧节点树支持展开和选择，属性面板显示父节点、网格和三角面数。在右侧视口拖动鼠标左键可环绕，滚轮缩放，`F` 重新取景，`Tab` 切换实体和三角网格线框。

`--inspect` 无需创建窗口或 DX11 设备。它将包围盒输出为右手 Z-up、米制坐标，并分别报告唯一网格数、实例数及按实例计算的三角面数。每个节点带有场景内 ID、父节点 ID、网格 ID 和三角面数。
`--render` 使用同一绘制路径，由 DX11 读回 1280×720 PNG 后退出。省略 `--mode` 时使用实体模式。两个命令都支持带空格和中文的路径。

命令返回 `0` 表示成功，`2` 表示参数错误，`3` 表示导入失败，`4` 表示 DX11 初始化或绘制失败，`5` 表示输出失败。DX11 运行日志写入启动目录的 `GaEngine.log`。
验证脚本会从只放置 EXE 的子目录启动程序，检查模型统计、节点层级、实体与线框图像及失败诊断。传入 `-SwitchTest` 时还会验证连续打开两个模型以及失败后保留当前状态。结果保存在 `tools/out/fbx`。

## Android 构建

见 [android/README.md](android/README.md)：用 Android Studio 打开 `android` 目录即可同步并打出 Debug APK（阶段 0：EGL + OpenGL ES 3.1 清屏演示）。
