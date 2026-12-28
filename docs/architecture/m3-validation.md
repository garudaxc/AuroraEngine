# M3 室外光照验收

基线 `995a907`。实现与[技术方案](m3-outdoor-lighting.md)位于同一个工作树。两个 Windows Release 包使用相同的场景和 HLSL 源。测试资源和报告在工作树的 `tools/out/m3/` 下，不随引擎发布。

## 启动与对照

```powershell
.\build.bat -Modules "Engine,CharacterSample,FBXViewer,Tests" -Config Release -Backend DX11
.\build.bat -Modules "Engine,CharacterSample,FBXViewer,DigitalHuman,Tests" -Config Release -Backend Vulkan
.\Binaries\Character-dx11-release\CharacterSample.exe --demo outdoor-lighting --width 1920 --height 1080
.\Binaries\Character-vk-release\CharacterSample.exe --demo outdoor-lighting --width 1920 --height 1080
```

[综合场景](../../dev/data/sample/character/demos/outdoor-lighting.json)继承 station 的货场和地形。两球分别使用 18% 线性灰和低粗糙度金属。128 盏工作灯按行列编号为 `/WorkLight0` 到 `/WorkLight127`，其中点光和聚光各半。手动控制 `/SunLight`。用 `demo.view` 选择机位。

| 序号 | 检查对象 |
| --- | --- |
| 0 | 跟随角色行走 |
| 1 | 货场入口、吊机、近景接收物 |
| 2 | 朝太阳仰视，观察云体明暗和逆光边缘 |
| 3 | 漫反射、镜面、局部灯高光 |
| 4 | 山脊、分割过渡与远端淡出 |
| 5 | 上半球与天顶接缝 |
| 6 | 山坡远眺 |

### 诊断与复现

- `render stats --detail full` 的 `pipeline` 返回实际灯数、各级拟合、回退原因、大气及云图版本、重算次数和允许导出的目标。检查 `render_serial` 与 `stale`，用一次 `render.refresh` 获取暂停态编辑的首帧。
- `PostProcess.visualization_mode` 可选 `csm-level`、`csm-blend`、`shadow`、`light-count`、`indirect`。恢复 `lit` 后再检查天空。
- `rhi.export_target` 支持 `csm0` 至 `csm3`、`cluster_heatmap`、`sky_view`、`sky_transmittance`、`sky_sh`、`sky_mip0` 至 `sky_mip6`、`aerial_transmittance0` 至 `aerial_transmittance31`、`cloud_rgb` 和 `cloud_transmittance`。以实际档位与当前激活的列表为准。预览 PNG 为钳制后的 8 位图，范围统计取自源纹素。SH/GGX 数值校验使用测试中的 FP16 读回。
- 加法粒子只受大气透射影响。B2 云仅合成到可见天空。相机平移没有云视差，金属表面仍反射晴空。没有云影、云飘动、局部光阴影或场景反射。专用宿主材质保持原有路径。
- 按 `r.GpuDriven.ReadbackMode=auto` 做无窗口精确诊断。性能脚本将实例统计切到 `async`，确认 `pipeline.exact_gpu_stats=false`，避免每帧同步读回整张分簇纹理。GPU 时间用异步时间戳并记录来源请求号，缺失时为 null。基准脚本传入 `--no-vsync`，检查 `r.Present.VSync` 和实际呈现模式。普通启动仍使用 DX11 间隔 1 和 Vulkan FIFO。

```powershell
python -B tools/agent/aurora_cli.py verify --suite demo --scenario outdoor-lighting --renderer dx11 --character-sample Binaries/Character-dx11-release/CharacterSample.exe --out-dir tools/out/m3/replay/dx11
python -B tools/agent/aurora_cli.py verify --suite demo --scenario outdoor-lighting --renderer vulkan --character-sample Binaries/Character-vk-release/CharacterSample.exe --out-dir tools/out/m3/replay/vk
python -B tools/agent/benchmark_outdoor_lighting.py --renderer dx11 --character-sample Binaries/Character-dx11-release/CharacterSample.exe --out-dir tools/out/m3/bench/dx11
python -B tools/agent/benchmark_outdoor_lighting.py --renderer vulkan --character-sample Binaries/Character-vk-release/CharacterSample.exe --out-dir tools/out/m3/bench/vk
```

给上面两条基准命令追加 `--motion --edits 0` 并将输出目录中的 `bench` 替换成 `motion`，可单独重跑连续移动路线。

## 夜间 Forward+ 专项

选择 **Night lighting**，或用 `--demo night-lighting` 独立启动。[夜景配方](../../dev/data/sample/character/demos/night-lighting.json)使用固定曝光和低强度冷色方向光。[灯阵](../../source/sample/CharacterSample/NightLighting.cpp)按 16 列、8 行布置，间距 3 米，点光球灯和斜向下照射的聚光灯交错排列，每列一种颜色。材质球展示局部漫反射和镜面高光。灯具、拱门和背景楼宇的自发光不会随局部光开关改变。

| `demo.view` | 用途 |
|---|---|
| 0 · Follow | 跟随人物穿行灯阵 |
| 1 · The arcade | 默认正面视角，对比冷暖光和材质响应 |
| 2 · All 128 lights | 俯视全部接收面，用于逐灯开关和分簇检查 |
| 3 · Pool edges | 近看光斑边缘 |
| 4 · Across the plaza | 观察灯阵空间分布 |

```powershell
python -B tools/agent/aurora_cli.py verify --suite demo --scenario night-lighting --renderer dx11 --character-sample Binaries/Character-dx11-release/CharacterSample.exe --out-dir tools/out/night-forward-plus/replay/dx11
python -B tools/agent/aurora_cli.py verify --suite demo --scenario night-lighting --renderer vulkan --character-sample Binaries/Character-vk-release/CharacterSample.exe --out-dir tools/out/night-forward-plus/replay/vulkan
```

- [场景测试](../../tools/agent/verify_night_lighting.py)暂停仿真，在俯视机位检查 128 个唯一灯槽、零截断、分簇热力图和灯数视图。保存全开、只开聚光、全关、只开点光、恢复后的截图。其他机位可能正常剔除视野外的灯。
- 每次仅关一盏灯，将接收面半径 0.65 至 1.15 米内的环带与全开图比较。同排 24 米外的环带作对照。8 位 RGB 平均增量至少高于远处对照绝对值 1 级，至少 10% 的采样点有一个通道增加 6 级且总增量为正。配方中最强通道的平均增量应比最弱通道至少高 6 级。逐灯明细保存在 `report.json` 的 `cases.night-lighting.per_light`。
- 复原全部灯、切换到 `baseline` 后恢复检查点时，分别核对像素与初始全开图完全一致。逐灯检查衡量最终画面的局部变化，不用于推断线性辐照度。
- [渲染器测试](../../tests/SceneRendererGpuTests.cpp)另在中性接收面上用三盏等效参考灯核对 17、65、128、256 盏彩灯的重叠结果，单独改变槽位 255。用已知功率点光核对聚光内锥、三个半影点和外锥。连续 13 帧移动相机与灯光，跨越 XYZ 簇边界，对比旧路径参考帧和帧差。

## 验证环境

- NVIDIA GeForce RTX 3060，驱动 610.60，Windows，MSVC + Ninja。当时的新工作树没有 DigitalHuman 样例目录，使用现已退役的胸像生成器生成测试模型与纹理。当前验收改用[本地棚拍资源](digital-human-studio.md)。
- 在 `intermediate/b0/` 单独展开基线并生成两端 CharacterSample。DX11 七场景通过。Vulkan 默认环境出现启动时的 `vkCreateSampler` 参数验证错误，记录在 `tools/out/m3/baseline/`。对测试进程隔离隐式层后七场景通过，保留 Khronos 验证层。该机器的 Bandicam 清单提供进程开关 `$env:VK_LAYER_bandicam_helper_DEBUG_1='1'`。未更改注册表或全局配置。
- [场景专项](../../tools/agent/verify_demo.py)检查真实 GPU 输出及场景切换。CPU 数学与输入测试见 [CsmTests](../../tests/CsmTests.cpp)、[ClusteredLightingTests](../../tests/ClusteredLightingTests.cpp)、[AtmosphereTests](../../tests/AtmosphereTests.cpp)。[渲染器 GPU 测试](../../tests/SceneRendererGpuTests.cpp)另对比灯掩码和 CPU 暴力求交，验证旧路径回退、空簇、截断，并运行[大气读回测试](../../tests/AtmosphereGpuCases.h)。

## 功能与画面对照

两端使用 Release 发布包。实景功能回归使用 1280×720，基准测试单独使用 1920×1080。场景与打包着色器的 SHA-256 由验证脚本记录。

- 每端运行 `baseline`、`station`、`particles`、`inspection`、`ridge`、`depot`、`rt-flat`、`outdoor-lighting`，另做 FBXViewer 和 CharacterSample 联合试玩。Vulkan 功能验收保留 Khronos 验证，仅对测试进程设置 Bandicam 的禁用开关。检查 `logs.query` 的 error 计数、进程输出和退出码。
- 货场首帧四级远界为 19.32、41.62、86.66、300.00 m。逐级检查深度图有内容。128 盏工作灯经过视锥剔除后有 127 盏进入分簇，最大单簇 37 盏。切低档后有 64 盏入表、63 盏截断，阴影切到两级，云图缩至 1024×256。
- 同一暂停会话中改云量，灰球和金属球各自 24×24 内部区域的 RGB 完全相同，天空变化。四级阴影、SH、全部七级 GGX 和第 15 片空气透射导出的 PNG 摘要及原始范围一致。固定种子仅改太阳时，云透射率图不变。云量为 0 和关闭云的截图相同。还检查了同批改日与云、重播、隐藏天空、无效太阳和检查点恢复。
- 旧地形在掠射角有零散暗点，关阴影和 FXAA 后仍可复现。高程法线叠加法线贴图后可能背向相机，触发直接光的背面剔除。M3 仅校正着色法线的视线分量，保留阴影偏移与旧光照路径。DX11 的 800×450 对照见 `slopetest/original0.png` 与 `slopetest/shot0.png`，底部 55 行中三个通道均小于 43 的像素由 30 降至 0。
- 每端 M3 专项保留 54 张图，其中 38 张为导出目标。以 8 位 RGB 逐通道绝对差统计，54 对图中单图平均误差最大 0.352。货场图平均 0.290，P95 为 2，山坡图平均 0.020。第三级深度图有 1 个像素的差值超过 8，最大为 207。每端另对比七个旧场景共 21 张基线图，DX11 和 Vulkan 的单图平均误差最大分别为 0.256 和 0.056，都来自 `station/follow.png`。该对照使用显示图与导出预览，不能据此推断线性 HDR 或全部浮点资源逐位一致。

## 性能测量方法

[基准脚本](../../tools/agent/benchmark_outdoor_lighting.py)在无窗口模式下暂停场景，用 `sim.step(timings=true)` 按每帧 1/60 秒的仿真步长推进，统计引擎实际耗时。两个后端顺序运行，关闭垂直同步、验证层、截图和同步精确读回，性能进程额外屏蔽 Vulkan 隐式层。每条路线预热后测 5 轮，每轮 600 帧。

- 固定机位路线依次使用 1 至 6 号镜头，每段 100 帧，计入切镜首帧。移动路线复位角色后持续前进，右键往返转向，逐段核对相机位置和方向、角色位移、天光版本和云图重算次数。
- 整帧为引擎墙钟时间，含更新、渲染和呈现等待，不含客户端指令往返。GPU 时间为渲染器从天空准备至合成结束之间分段时间戳之和，不包含之前的准备或最终 Present，也不能与整帧相加。GPU 查询异步读取，丢失的样本不计入统计。P95 按最近秩计算。
- 固定货场机位分别交替修改太阳方向、颜色、强度、气溶胶、地表反照率、云量、云底高度和种子，再测同批修改太阳与云量。每组 20 次，先修改再调用一次 `render.refresh`，检查首次刷新已发布，后续刷新只取回同请求号的 GPU 时间。编辑的提交到刷新耗时含 IPC，渲染帧本身不推进仿真。
- 显存为 Windows GPU Process Memory 的 Dedicated Usage，按进程汇总各适配器，采样点为预热后、每轮结束及每次编辑后，报告观察到的最大值。未覆盖分配过程中的瞬时峰值。固定路线的统计也包含编辑后的显存样本。

### 最终发布包

| 后端 | CTest CPU | CTest GPU | Demo | 联合试玩 | Python SDK 和 CLI |
| --- | ---: | ---: | ---: | --- | --- |
| DX11 | 8/8 | 9/9 | 8/8 | 通过 | 84 通过，跳过 Vulkan 专属人像测试 |
| Vulkan | 9/9 | 16/16 | 8/8 | 通过 | 85/85，含 DigitalHuman |

本次功能验收的 Vulkan 实景与试玩未报告引擎 error，stdout 和 stderr 没有 `Validation Error`。每端新场景的 `report.json` 给出快照、图像与哈希。CPU 和 GPU CTest 的分组以各自构建目录的 CTest 标签为准。

### 帧耗与显存

表内时间均为毫秒，GPU 样本数为有效异步回读数量。每行整帧样本数均为 3000。

| 后端与路线 | 整帧中位数 | 整帧 P95 | 整帧最大 | GPU 中位数 | GPU P95 | GPU 样本 | 采样显存上限 MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| DX11 固定 | 4.13 | 6.07 | 7.80 | 3.01 | 4.73 | 2470 | 193.9 |
| DX11 移动 | 6.02 | 7.24 | 8.30 | 4.61 | 5.81 | 3000 | 181.6 |
| Vulkan 固定 | 10.03 | 11.76 | 16.95 | 5.70 | 6.99 | 3000 | 260.7 |
| Vulkan 移动 | 12.24 | 13.19 | 14.72 | 7.22 | 8.03 | 3000 | 252.6 |

四组整帧 P95 均低于 16.67 ms。Vulkan 固定机位有 2 帧超过该值，其他三组没有。两端移动路线的 30 个采样节点均记录到空气透视重建，云图生成次数及天光卷积版本始终不变。移动路线覆盖货场内行走和转向，山坡采用固定机位，未测连续登山。该结果只覆盖上述硬件、场景和采样路线，窗口合成、其他分辨率和压力场景的帧率另测。

### 同步编辑

下表每格为中位数 / P95 / 最大值，单位毫秒。编辑延迟从客户端提交计时到首次匹配的刷新响应。重算引起的慢帧另外统计，不计入常规帧目标。

| 变更项 | DX11 提交到刷新 | Vulkan 提交到刷新 | DX11 整帧 | Vulkan 整帧 |
| --- | --- | --- | --- | --- |
| 太阳方向 | 48.70 / 59.03 / 79.73 | 30.56 / 31.53 / 31.79 | 16.86 / 27.98 / 48.21 | 17.86 / 18.59 / 18.80 |
| 太阳颜色 | 64.26 / 67.04 / 67.13 | 29.54 / 30.63 / 30.68 | 33.24 / 35.69 / 36.01 | 18.40 / 18.82 / 18.85 |
| 太阳强度 | 65.79 / 69.78 / 70.30 | 30.30 / 31.40 / 31.74 | 34.38 / 38.06 / 39.48 | 18.92 / 19.46 / 19.71 |
| 气溶胶 | 67.58 / 70.82 / 73.87 | 32.63 / 33.60 / 33.61 | 36.46 / 39.92 / 41.97 | 20.22 / 20.74 / 20.82 |
| 地面反照率 | 63.42 / 67.85 / 70.82 | 31.35 / 32.85 / 33.37 | 32.15 / 36.77 / 39.46 | 19.85 / 20.17 / 20.40 |
| 云量 | 67.62 / 73.91 / 75.10 | 30.49 / 32.27 / 32.39 | 36.65 / 42.02 / 43.01 | 19.04 / 20.33 / 20.39 |
| 云底高度 | 65.12 / 71.47 / 71.96 | 29.09 / 29.91 / 30.11 | 34.61 / 40.41 / 41.41 | 17.80 / 18.35 / 18.64 |
| 云种子 | 67.34 / 70.99 / 74.61 | 31.43 / 31.95 / 32.10 | 35.58 / 40.39 / 43.70 | 19.69 / 20.24 / 20.81 |
| 太阳与云量 | 64.76 / 67.90 / 69.84 | 31.66 / 32.98 / 33.45 | 33.23 / 36.90 / 38.81 | 19.97 / 21.01 / 21.44 |

同批修改太阳与云量时，分段 GPU 时间如下。天光卷积包括 SH 与镜面预滤，云图重算只计 `CloudBake` 派发。未触发的分段不填 0。

| 后端 | 天光卷积 | 云图重算 | 阴影 | 分簇 | 有效帧 |
| --- | --- | --- | --- | --- | ---: |
| DX11 | 0.50 / 0.54 / 0.55 | 14.93 / 17.30 / 17.84 | 2.24 / 3.09 / 3.37 | 0.70 / 0.74 / 0.74 | 20 |
| Vulkan | 0.26 / 0.27 / 0.27 | 6.17 / 6.97 / 7.01 | 2.24 / 2.65 / 2.89 | 0.29 / 0.30 / 0.89 | 20 |


### 同一货场逐项启用

在基准命令中添加 `--compare --runs 2 --frames 300` 并改用 `compare` 输出目录。固定 1 号机位，场景内始终保留 128 盏工作灯。先按下表从上到下、再从下到上测一轮。每次切换后先预热 60 帧，每档累计 600 帧。旧路径使用相同发布包的传统四灯、单张阴影与原有室外天空。这组对照用于估计增量，场景可见灯数和光照结果会随路径变化。

| 光照路径 | DX11 整帧中位数 / P95 | Vulkan 整帧中位数 / P95 | DX11 GPU 中位数 / P95 | Vulkan GPU 中位数 / P95 |
| --- | --- | --- | --- | --- |
| 旧路径 | 3.48 / 4.02 | 7.40 / 8.15 | 2.36 / 2.77 | 3.30 / 3.83 |
| 开启太阳 CSM | 4.21 / 4.76 | 9.49 / 10.08 | 2.98 / 3.35 | 4.94 / 5.49 |
| 再开启分簇照明 | 5.52 / 6.10 | 11.11 / 11.68 | 4.27 / 4.87 | 6.53 / 7.16 |
| 再开启大气、动态环境光与 B2 云 | 5.56 / 6.23 | 11.07 / 11.63 | 4.27 / 4.90 | 6.45 / 7.13 |

全开相对旧路径的 GPU 中位数差值为 DX11 +1.92 ms、Vulkan +3.15 ms。各步骤包含调度与共享着色器开销，差值不能当成单个 GPU pass 的独立耗时。原始报告位于 `compare/{dx11,vk}/report.json`。

### 证据路径

相对工作树的 `tools/out/m3/` 查看以下目录。测试产物仅保留在本机。

- `package-*.log`、`recheck/{dx11,vk}/status.log`、`ctest.log`、`agent.log` 和 `play.log` 对应最终构建与功能验收。
- `recheck/{dx11,vk}/outdoor-lighting/report.json` 和同目录下的 `outdoor-lighting/` 保存实帧与导出目标。
- `summary.json`、`comparison.json` 是验收汇总和图像差异统计。基线分别在 `baseline/dx11/` 和 `baseline-isolated/vk/`。
- `bench/{dx11,vk}/report.json`、`motion/{dx11,vk}/report.json` 包含启动到 Agent 就绪耗时、程序摘要、逐帧数据、编辑记录和进程显存采样。其余临时目录用于排查环境、构建重试及拍摄机位选择。
