# 白冠与残沫的同帧验证

本轮在 `feature/ocean` 工作树中用改动前已生成的 V2 运行包作对照。原版副本保存在 `intermediate/whitecaps/reference/player/`，对应的文件摘要和旧源码在其上级目录。新版使用 `Binaries/Character-vk-release/`。运行包和实录都是本地生成物，未提交。

[开源实现调研](whitecap-references.md) · [外海渲染与调试](ocean.md)

## 怎么看

在本工作树打开 `tools/out/whitecaps/index.html`。视频 `whitecaps.mp4` 左边是原版，右边是新版，上排为近景，下排为俯视。前 10 秒为强风，后 10 秒为交叉浪。每组从同一模拟时刻重新开始。可在对照页单独查看每个机位的原片、静帧和诊断通道。

- 先看强风 9.00 s 的俯视画面。白冠在弧形浪脊上向前推进，下方残沫覆盖区域较宽。
- 保持俯视，切换到分层图。新版红色为白冠，青色为残沫。比较 9、10、11 s 中央区域，白冠移走后还能看到残沫断开和变淡。
- 近景检查浪脊亮边和泡沫孔隙。微风和长涌作为低破碎率对照，均只拍摄 8.33 s 静帧。
- `before/` 和 `after/` 下的 MP4 为无叠字原片。对应的场景、每帧模拟时刻、渲染序号、原始 PNG SHA-256、关键帧和调试图摘要保存在各自 JSON 中。对照视频由 FFmpeg 并排缩放编码，像素核对只用引擎无损 PNG。

## 锁定条件

Windows Vulkan Release，GeForce RTX 3060，完整版，1600 × 900。使用同一份 `ocean.json`，种子 431，FOV 55°，曝光 −0.1 EV，沿用场景太阳。相机选择同一片海面，两机位各自从头回放。

| 机位 | 相机坐标（米） | 目标点（米） |
| --- | --- | --- |
| 近景 | (11, −95, 5.4) | (20, −98, 1.5) |
| 俯视 | (20, −98, 40) | (20, −97.9, 0) |

模拟步长为 1/30 s。强风和交叉浪各录两机位，步号为 180 至 479，包含起止帧。四组前后录像共 2400 帧，每段 10 秒，30 fps。截取第 250、270、300、330 步对应的无损实帧，另有微风和长涌各两机位，共 20 对。除正常着色外，每次暂停采集浪高、着色法线、泡沫和关闭泡沫着色四个视图。对比前后版本时，原有泡沫调试通道表达覆盖和最终着色，新通道表达白冠和残沫，二者语义不同。

## 实测结果

- [校验脚本](../../tools/agent/verify_whitecaps.py)通过。20 组机位、海况、种子、太阳、曝光及模拟时间匹配。每个原片均解码出 300 帧，全部显示时间戳与 30 Hz 时间轴一致，录制时各段内的 300 个输入帧摘要互异。每段的首帧为模拟 6.000 s，末帧约 15.967 s。四段单机位对照和 600 帧总览亦已完整解码。
- 20 对高度图、20 对法线图、20 对关闭泡沫着色的图，在 RGB8 上**每一对差异像素都是 0**。另核对了 8 项修改前后的 SHA-256，包括波谱源码和头文件、FFT 着色器、顶点着色器、光学函数、细节纹理和配方、场景文件，全部一致。验证范围为这些输入与采样帧。
- 微风和长涌在抽查时刻的正常着色也与原版逐像素一致。在强风和交叉浪下，新版能把亮白的破碎前沿和浪后较淡、逐渐断开的残沫区分开。
- 以下为新版俯视中央 400 × 200 像素的白冠/残沫调试通道均值。它们是色调映射后的 R 和 min(G,B)，量程 0 至 255，反映固定画面区域中的显示响应。它们不代表物理覆盖率，也没有跟踪单个水质点。原始数据在 `tools/out/whitecaps/verification.json` 中的 `center_debug`。

| 海况 | 8.33 s | 9.00 s | 10.00 s | 11.00 s |
| --- | --- | --- | --- | --- |
| 强风 | 20.35 / 16.87 | 23.34 / 58.24 | 0.00 / 49.59 | 0.00 / 23.73 |
| 交叉浪 | 12.99 / 18.35 | 12.27 / 28.80 | 0.00 / 18.91 | 0.00 / 5.84 |

## 工程验证

| 项目 | 结果 |
| --- | --- |
| Release 构建 | Vulkan 和 DX11 的 CharacterSample、OceanTests、SceneRendererGpuTests 均通过，测试与发布目录的着色器包摘要一致 |
| CPU | 两个 Release 目录的 CTest CPU 标签分别通过 Vulkan 10/10、DX11 9/9，包含 OceanTests |
| GPU 读回 | 两端 SceneRendererGpuTests 通过，两档均验证双层分离、漂移有限值、末级 mip、暂停复用、相机重投影、时间回退和关闭清空。Vulkan 开启验证层，CTest 和引擎日志无验证错误 |
| 实景 | 两端海洋专项各 21 个观测点，`logs.query` 错误数均为 0。录制进程正常退出，验证层未报告错误 |
| Android | CharacterSample arm64-v8a Profile APK 构建成功，7 项离线检查通过，核对 64 份 shader manifest 和 105 个 SPIR-V 阶段。未安装到手机，未测性能 |

本轮同时修正了 GPU 测试中故意触发绘制失败后直接 Reset 的时序。该场景在无海洋的旧版中也会触发 Vulkan 验证错误。现在先检查 FinishFrame 成功再销毁测试用渲染器，保留原来的失败断言。日志位于 `intermediate/foamtests_{vk,dx}_final_*.log`、`intermediate/whitecaps-{vk,dx}-cpu.log`、`intermediate/foamAndroid.log`。实景报告位于 `tools/out/whitecaps/demo-{vk,dx11}/report.json`。

## 复拍

在工作树根目录运行以下 PowerShell 命令。另选输出目录以保留本轮原始数据。拍摄依赖 FFmpeg，校验另用 ffprobe、NumPy 和 Pillow。

```powershell
$root = "tools/out/whitecaps-replay"
$players = @{
    before = "intermediate/whitecaps/reference/player/CharacterSample.exe"
    after  = "Binaries/Character-vk-release/CharacterSample.exe"
}
foreach ($name in $players.Keys) {
    $exe = $players[$name]
    foreach ($sea in "storm","crossing") {
        python -B tools/agent/capture_whitecaps.py --exe $exe --out-dir "$root/$name" --seas $sea --views near aerial --movie --frames 250 270 300 330 --debug-stills
        if ($LASTEXITCODE) { throw "Movie capture failed" }
    }
    python -B tools/agent/capture_whitecaps.py --exe $exe --out-dir "$root/$name" --seas breeze swell --views near aerial --frames 250 --debug-stills
    if ($LASTEXITCODE) { throw "Still capture failed" }
}
python -B tools/agent/verify_whitecaps.py --before "$root/before" --after "$root/after" --output "$root/verification.json"
```

## 适用范围

近场在 256 m 见方的窗口中演化，距相机约 77 至 113 m 渐变到按频带过滤的瞬时破碎信号。远处没有独立的残沫历史。破碎方向是由主压缩轴和风向估算的，交叉波系下可能偏离实际传播方向。大幅跳时或跨窗口跳转无法恢复完整历史。泡沫贴在位移海面上，不包含离面飞沫或卷浪几何。
