# ParticleViewer

ParticleViewer 在 Windows 上演示 GaEngine 的 GPU 粒子模块。星尘沿单中心引力轨道运行。气体共享同一引力模型，并受到空间扰动和微弱阻力。进入吸收半径的气体在外圈重新生成。

## 构建和运行

在配置了 MSVC、Ninja 和 Vulkan SDK 的 x64 开发者终端中执行。

```powershell
cmake -S source -B build/particles -G Ninja -DCMAKE_BUILD_TYPE=Release -DUSE_DX11=ON -DUSE_VULKAN=ON -DBUILD_TESTING=ON
cmake --build build/particles --target ParticleViewerPublish
& .\build\particles\ParticleViewer.exe --renderer dx11
& .\build\particles\ParticleViewer.exe --renderer vulkan
```

`ParticleViewerPublish` 将程序、两个后端的着色器包和 `particle-clouds.json` 集中到构建目录下的 `particleviewer-publish`。着色器与 HDR、Bloom 共用现有发布流程。TextureGen 在初始化时按固定种子生成共享的气体密度图。着色器从红色通道读取密度，星尘亮点在着色器中计算。

场景中按住鼠标左键拖动旋转视角，右键拖动平移，滚轮缩放。面板可暂停、重置、改变时间倍率和调整引力、扰动、内旋阻力及外观。调整总数或气体比例后，松开滑块会重建场景。窗口面板显示 GPU 分阶段耗时，以及已交给呈现队列的帧率和跳过帧数。

## 性能测试

```powershell
ctest --test-dir build/particles -R "ParticleViewer_" --output-on-failure
& .\build\particles\ParticleViewer.exe --renderer dx11 --benchmark --count 1000000 --csv dx11.csv
& .\build\particles\ParticleViewer.exe --renderer vulkan --benchmark --count 1000000 --csv vulkan.csv
& .\build\particles\ParticleViewer.exe --renderer vulkan --count 1000000 --png galaxy.png
```

默认使用 1920 × 1080、种子 42、20% 气体、HDR 与 Bloom。基准先预热 5 秒，然后用同一初始状态开始计时，持续至少 30 秒。每个提交都等待完整离屏帧完成，因此平均 FPS 包含 CPU 提交、GPU 计算、渲染和后处理。结果同时包含 P95 帧耗时、GPU 阶段耗时和粒子缓冲区字节数。`-1` 表示 GPU 计时不可用。

可以重复传入 `--count` 进行分档测试。省略时测试 10 万、100 万和 200 万。`--seconds` 和 `--warmup` 可缩短试跑。100 万粒子以正式时长和分辨率运行时，平均 FPS 低于 60 会返回非零退出码。其他规模输出测量结果。

## 引擎接口

`GPUParticleSystem` 接收调用方提供的计算着色器、常量数据和状态步长。模拟着色器从 `t0` 读取上一状态，在 `u0` 写入下一状态，在 `u1` 写入实例数据。每条实例数据是两个连续的 `float4`，依次保存中心与尺寸、颜色与强度。模拟应在进入渲染通道前提交。调用方需要保留资源到当前帧完成。

`ParticleRenderer` 读取实例缓冲，按批次绘制面向相机的面片。星际模拟用固定步长积分，CPU 每步仅提交参数。状态回读用于诊断和测试。默认百万粒子使用约 91.6 MiB 的粒子缓冲区，另外还需要 HDR、Bloom 和纹理资源。
