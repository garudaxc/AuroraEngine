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

`FBXViewer` 是独立的 DX11 静态模型预览工具。ufbx 和 ImGuizmo 随仓库提供，可离线构建。在仓库根目录运行：

```powershell
cmake -S source -B build/fbxviewer -G "Visual Studio 16 2019" -A x64 -DUSE_DX11=ON '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>'
cmake --build build/fbxviewer --config Release --target FBXViewer FBXViewerSwitchTest --parallel
$viewer = '.\build\fbxviewer\Release\FBXViewer.exe'
$model = '.\tests\assets\fbx\material-uv.fbx'
& $viewer $model
& $viewer --inspect $model --output .\build\model.json
& $viewer --render $model --output .\build\solid.png
& $viewer --render $model --output .\build\wireframe.png --mode wireframe
& $viewer --render $model --output .\build\material.png --mode material
& $viewer --render $model --output .\build\material-wireframe.png --mode material-wireframe
& $viewer --render $model --output .\build\checker.png --mode checker
& $viewer --render .\tests\assets\fbx\vertex-attributes.fbx --output .\build\vertex-color.png --mode vertex-color
.\tools\verify_fbx.ps1 -SwitchTest .\build\fbxviewer\Release\FBXViewerSwitchTest.exe
```

双击 EXE 可进入空窗口，再用「Open FBX…」、`Ctrl+O` 或拖放打开模型。新模型加载成功后会在同一窗口重新取景，打开失败时保留当前模型、相机和节点选择。
左侧模型总览和选中网格的详情显示源顶点数、UV 集数和包围盒的 X、Y、Z 尺寸，尺寸以米为单位。模型总览按独立网格汇总顶点和 UV 集，共享网格只计一次。节点详情还显示父节点、网格、三角面数及材质槽。

在右侧 3D 视口拖动鼠标左键可环绕，滚轮缩放，`F` 重新取景。右上角 X/Y/Z 方向标随视角旋转。

`Surface` 可选 `Material`、`Solid`、`UV Checker` 或 `Vertex Color`。`Wireframe` 可选 `Off`、`Overlay` 或 `Only`。默认以 `Material` 绘制表面。选择 `Material` 和 `Overlay` 可在带贴图的模型上叠加线框。按 `Tab` 进入纯线框，再按一次恢复切换前的显示状态。

选中网格后勾选 `Vertex normals` 或 `Tangent space`，即可叠加方向线。蓝色为法线，红色为切线，绿色为副切线。切线和副切线取自当前选中的 UV 集，缺失项在节点详情显示。`Clear selection` 清除选择和方向线。`Vertex Color` 使用第一个顶点色集的 RGB 以不透明方式绘制，缺色处显示为灰色。

选择网格节点后，可通过 `UV set` 切换命名 UV 集。棋盘按所选节点的 UV 集绘制，其他节点用各自的第一套。勾选 `UV Space` 查看所选节点的二维三角网格、U/V 轴和 0–1 方框，方框外的 UV 也会显示。拖动鼠标左键平移，滚轮缩放，`Fit UV` 或视口内的 `F` 重新取景。

材质模式显示不透明基础色和外部 PNG、JPEG 贴图。先从 FBX 文件所在目录解析引用中的相对路径，找不到再从同一目录按文件名查找。原始绝对路径只用于提取文件名。找到的贴图无法读取或解码时，受影响的面使用材质基础色。贴图按其指定的 UV 集采样，未指定时用第一套。指定的 UV 集缺失、重名或角点数据无效时也回退到基础色。材质槽详情提供路径和回退原因。

`--inspect` 无需创建窗口或 DX11 设备。它以右手 Z-up、米制坐标输出包围盒，并报告整模型和节点统计、命名 UV 集及其范围、顶点色与切线覆盖、每段三角面的材质槽和贴图诊断。`source_vertex_count` 是 FBX 控制点数。`vertex_count` 是按位置和法线去重后的预览顶点数。
`--render` 使用同一绘制路径，由 DX11 读回 1280×720 PNG 后退出。省略 `--mode` 时使用灰模，棋盘模式按各网格的第一套 UV 绘制。两个命令都支持带空格和中文的路径。

命令返回 `0` 表示成功，`2` 表示参数错误，`3` 表示导入失败，`4` 表示 DX11 初始化或绘制失败，`5` 表示输出失败。DX11 运行日志写入启动目录的 `GaEngine.log`。
验证脚本会从只放置 EXE 的子目录启动程序，检查模型统计、节点层级、贴图优先级和回退、命名 UV 集、切线缺失以及包括材质叠加线框在内的渲染模式。传入 `-SwitchTest` 时还会验证模型切换、打开失败后的状态保留，以及同一进程中重建 DX11 设备前后的纹理、采样和光栅化输出。结果保存在 `tools/out/fbx`。

## Android 构建

见 [android/README.md](android/README.md)：用 Android Studio 打开 `android` 目录即可同步并打出 Debug APK（阶段 0：EGL + OpenGL ES 3.1 清屏演示）。
