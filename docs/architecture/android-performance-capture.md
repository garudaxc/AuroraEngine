# CharacterSample 移动端性能采集与优化

## 使用范围

CharacterSample 的 Android Profile 包使用 [mobile.cfg](../../dev/data/sample/character/mobile.cfg)。保留短边 1080、HDR、PBR 的 GGX 高光、物理天空、体积云、移动阴影、128 个局部灯槽和每簇最多 4 个局部光源。每簇选灯依然按空间范围、深度和优先级排序。128 个灯槽、128 盏灯入表、128 盏灯在画面上分别有贡献是三个不同的条件。后一个条件要在夜景视角 2 做逐灯关开验证。

构建与安装见 [Android 真机指南](../agent/skills/android-device-testing.md)。先用 `adb devices -l` 确认设备，启动脚本会独立占用所选设备上的 CharacterSample 进程。不要并发运行两组真机脚本。每批结果使用新的目录。

```powershell
python -B tools/agent/profile_android_character.py --serial <serial> --variants default,lights8,pcf9,default,default,default --warmup 12 --frames 60 --out-dir tools/out/bench/final-ab
python -B tools/agent/profile_android_character.py --serial <serial> --mode frame --variants default,default --warmup 12 --frames 60 --out-dir tools/out/bench/framing
python -B tools/agent/benchmark_android_present.py --serial <serial> --seconds 20 --out-dir tools/out/bench/present
python -B tools/agent/benchmark_android_present.py --serial <serial> --seconds 12 --orbit --out-dir tools/out/bench/orbit
python -B tools/agent/android_profile_report.py --root tools/out/bench --output tools/out/bench/index.html
```

加 `--probe-check` 可在首个变体采样前，用相同检查点比较关闭新采集器、frame、passes、frame、关闭新采集器五个窗口。原有 profiler 始终开启，`report.json` 的 `probe` 保存逐帧宿主时间。该对照不能测得完整 profiler 自身的成本。

默认测户外 1 和夜景 2。可传 `--scenario outdoor-lighting --view 4`、`--scenario night-lighting --view 1` 或 `--scenario projectors`。固定检查点、先拍无 UI 实帧、再预热和步进，采完后导出逐帧 JSON、日志和进程 meminfo。脚本核对设备配置与仓库配置，恢复原 CVar，结束本次进程。APK 哈希仅在设备允许读取 base.apk 时记录。分析页离线打开，链接使用相对路径，移动报告时保留完整目录。每个报告的 `passed` 和覆盖统计均应先检查，失败途中也会保留部分记录。

比较两个 APK 时，使用同一设备、相同机位和画质预算。新包数据用当前测试目录，旧包数据用上次保留的目录，例如在报告命令后追加 `--reference tools/out/previous/final-ab`。两次采集之间不要覆盖旧报告及截图。旧 APK 和新 APK 的时间差包含各自的编译结果和运行环境差异。

## 画质对照和自动回退

`--variants` 接受以逗号分隔的预算名称。每个名称都从应用实际加载的移动配置开始。删除的实验性实现不再支持按运行时开关对照。可多次重复 default 判断漂移。

| 名称 | 唯一变化 | 验证意图 |
| --- | --- | --- |
| default | 采用安装包移动预算 | 128 槽、每簇 4 灯、32 像素分块、16 层、四次 PCF |
| lights8 | 每簇预算变为 8 | 自动从两字紧凑索引切换为九字位掩码 |
| pcf9 | 阴影 PCF 采样数变为 9 | 保留紧凑列表，自动转入支持通用阴影滤波的 PS |
| tile64 | 分块边长变为 64 像素 | 观察网格资源变化和重建 |

- 移动端在视图容量大于 16 且每簇预算 1–4 时使用紧凑列表，只有全部构簇输入一致才复用上轮结果。对无局部阴影的点光和聚光提前计算视空间边界和方向。投影灯、局部阴影或可选计算着色器缺失时保留普通构簇路径。
- 四次 PCF 且满足紧凑普通光照条件时，按网格布局和材质自动选贴图、纯色、顶点遮罩及地形变体。保留真正的 alpha 裁剪和完整材质回退。移动快速循环直接跳过零辐射，先计算与灯无关的视线余弦与 F0，保留受光热图语义。
- Bloom 有计算支持、着色器与资源可用、至少两层 mip、全尺寸视口且首级精确 2∶1 时自动复用采样。8×8 输出只需 100+81 个取样位置。保留 13 点 Karis 权重和上采样合成，条件不满足或计算调度失败时走像素预滤波。
- Android 移动 Vulkan 提交后借助渲染完成信号量先排队呈现，再等待原 fence 回收单帧资源。其他平台沿用原有顺序。
- 天空和物体保持分通道绘制。清除、蒙皮沿用原实现。已移除无裁剪贴图实验变体和提前背面拒绝分支。

2280×1080 时 Bloom 新增中间 RGBA16F 图像的逻辑大小为 1140×540×8 B，约 4.70 MiB，实际对齐和驱动分配另计。采样坐标和浮点运算顺序会产生小范围差异。实帧对比需量化每通道误差和变化区域，另测关掉该开关的精确对照。PSS 包含驱动、缓存与临时导出，不能用进程 PSS 差直接推算图像大小。

## 采集协议

- `profiler.capture.start` 需要 dev 权限、`prof.Enabled=true` 且分析器没有暂停。模拟可以暂停。`frames` 取 1–256，`warmup` 取 0–120，`mode` 取 `frame` 或 `passes`，返回唯一的当前 `capture_id`。采满自动停止。已有采集进行时拒绝覆盖。
- `profiler.capture.stop` 需要 dev 权限，传 `capture_id` 冻结已完成的窗口。`profiler.capture.read` 为只读命令，传同一 ID，summary 返回样本覆盖，full 按 `offset` 和 `limit` 分页，单页最多 16 帧。新采集使旧 ID 失效。SDK 对应 `capture_start`、`capture_stop`、`capture_read`。旧 `sim.step(timings=true)` 仍可用。
- 空闲时不会为采集提交 GPU 工作。窗口按需预分配，最多保留 256 帧，每帧 128 个 GPU 区间、80 个 CPU 区间、24 个材质桶。重复标签保留序号。`gpu_dropped`、`cpu_dropped` 和 `material_dropped` 分别表示溢出或丢弃。切勿把不完整区间和缺失结果统计为零。
- `host_frame_id` 按启用且未暂停的 profiler 帧递增。`simulation_frame_before` 是开始时模拟计数。`kind` 区分步进、实时、刷新与截图。`profiler_frame_index` 与 `request_id` 分别对应分析帧和视图请求。按设备代次和时间戳令牌关联 `scene_gpu_ms` 与原始帧。`resolved_at_frame` 表示观察到结果的帧。单帧多视图、时间戳不可用、设备变化或查询无效均不借用旧结果。禁止额外 step 补齐尾部。
- `frame` 记录宿主帧、场景 GPU、提交与等待、簇复用、绘制和派发计数。`passes` 增加 Vulkan 物理区间及材质绑定。两个模式均沿用引擎原有的提交和等待。CPU 事件保留线程 ID，手工记录的 Vk.* 来自主渲染线程并标 0。材质绑定计数不代表实际覆盖像素。场景 GPU 区间从视图准备中途至合成，未包括先前的蒙皮、粒子准备、后续 UI、最终 blit 和显示。CPU、GPU 区间可重叠，同名区间只在同帧同类内求和。
- 硬件计数器、频率、带宽和寄存器占用需要外部工具单独测量。不能从 SPIR-V 字节数推断瓶颈。平均帧率和超预算比例使用关分析器后的 SurfaceFlinger 实际呈现时间戳。30 FPS 对应每帧 33.33 ms，在约 60 Hz 屏可另报超过 34 ms 的实际间隔数。固定机位和转动机位分开统计。

参考 [Vulkan 着色器特化](https://docs.vulkan.org/samples/latest/samples/performance/specialization_constants/README.html)、[分块渲染与附件](https://docs.vulkan.org/guide/latest/tile_based_rendering_best_practices.html)、[Android 帧节奏](https://developer.android.com/games/sdk/frame-pacing) 和 [Android 着色器分析](https://developer.android.com/agi/frame-trace/shader-performance)。

## 自动选路版本的真机回归

2026-12-29，SM-G9730、Android 12、Adreno 640，2280×1080，arm64-v8a Profile。安装包 SHA-256 为 `24cc52fc9adc6a6a348ccd3529d11b41303002be0752f8ea29cbeea08b8fdb25`。设备与本地包摘要相同。对照为下方历史记录中的实验包，取其默认优化配置。清理后安装包内着色器清单从 63 减到 59，SPIR-V 阶段从 107 减到 99。移动配置仅剩 18 个数值预算。

两个版本都用相同固定检查点，每窗预热 12 帧、测 60 帧。每个机位每包取四个 default 窗口，共 240 帧，表中时间为 P50 / P95，单位 ms。新包另测一次 lights8 和一次 pcf9，不混入默认配置统计。新包所有 720 个来源帧的 GPU 结果有效，CPU、GPU 和材质记录丢弃数均为 0。新旧包分时测量，电池温度范围分别为 26.4–27.8 °C 和 25.0–26.4 °C，未锁频，适合检查回归。

| 机位 | 上轮场景 GPU | 当前场景 GPU | 当前 HdrOpaque | 当前宿主帧 | 默认实帧对照 |
| --- | ---: | ---: | ---: | ---: | --- |
| 户外 1 | 68.26 / 77.34 | 67.01 / 68.49 | 53.09 / 54.57 | 91.06 / 100.08 | RGB 完全一致 |
| 夜景 2 | 40.72 / 57.62 | 39.80 / 56.43 | 29.19 / 40.84 | 73.10 / 89.60 | RGB 完全一致 |

- 户外默认每帧的 35 次普通、30 次顶点遮罩、22 次纯色绑定以及夜景每帧的 70 次纯色绑定均使用专用路径。两处都自动执行计算预滤波和构簇复用。
- lights8 产生九字位掩码并回到通用程序。pcf9 保留两字索引并回到支持通用 PCF 的程序。恢复默认值后，绑定和截图恢复。夜景无方向阴影，pcf9 的 RGB 与原始四次 PCF 也完全一致。
- 关闭分析器，各固定机位实跑 20 秒。户外 1、户外 4、夜景 2、夜景 1 分别为 11.08、12.47、13.29、13.42 FPS。997 个实际呈现间隔均超过 34 ms，仍未达到 30 FPS。户外 HdrOpaque 单独超过整帧 33.33 ms 预算。夜景 SceneRenderer::Prepare 的 CPU P50 仍有 13.67 ms。

- 转动镜头各 12 秒，户外实显 9.27 FPS，夜景 15.10 FPS。两个固定机位另测 frame 档，均为 30 个有效 GPU 样本，未添加物理区间。按同一检查点走 off、frame、passes、frame、off，各窗口 30 帧，passes 相对首个 off 的宿主 P50 增幅为户外 1.4%、夜景 1.2%。
- Android 10 个场景、触摸和前后台恢复、只读权限检查通过。夜景 128/128 盏分别通过受光区域检查，光簇峰值 4。户外首次检测到 ADB 截断阴影 PNG，改为核对文件长度和 PNG 末块，最多读取同一份缓存三次。原始像素断言保留，复测 30 个附件大小均符合设备返回值，改云量前后的阴影图一致。
- 两处基准实帧一致不代表所有图像一致。整套 Android 验收中，除刻意更改每簇预算的 bitmask 图外，最大单图 RGB 平均绝对差约 0.007/255。Windows 双后端同名截图 149/179 张完全一致，最大单图平均绝对差约 0.053/255，局部最大通道差 119。两端各六个场景及 42 项 CPU/GPU 测试通过，其中 Bloom 专项覆盖旧资源包、单 mip 与非全屏视口回退。

## 清理开关前的 SM-G9730 历史记录

以下为原实验包的历史结果。表中 base、default 和单项开关只描述该次实验，新版脚本按上面的质量预算复测。

2026-12-29，Android 12、Adreno 640，2280×1080，arm64-v8a Profile，基于 `caed12f`。手机 base.apk 与本地构建的 SHA-256 同为 `0487ca5cf9323eb95cfa8d462f6abd9ff102e96da885ea474ee652552186d79c`。`base` 和 `default` 使用相同安装包。前者切回通用着色器和原来的运行时设置，仍包含新代码，和旧版 APK 的绝对时间可能有差别。

每个机位做两轮 ABBA，每窗预热 12 帧，取 60 个连续步进帧。合并相同配置后各 240 帧。960 个场景 GPU 查询全部有效，物理通道、CPU 与材质丢弃数均为 0，全部帧呈现已排队。电池温度 25.0–26.4 °C，未锁频。时间单位为 ms，斜线前后为 P50 与 P95。

| 机位 | 运行组 | 场景 GPU | HdrOpaque | Bloom 预滤波 | 宿主步进 |
| --- | --- | ---: | ---: | ---: | ---: |
| 户外 1 | base | 170.47 / 175.55 | 154.18 / 159.27 | 6.61 / 6.64 | 197.20 / 203.03 |
| 户外 1 | default | 68.26 / 77.34 | 54.31 / 62.40 | 4.43 / 4.44 | 92.35 / 102.02 |
| 夜景 2 | base | 84.64 / 85.77 | 71.68 / 72.82 | 6.63 / 6.64 | 119.84 / 123.36 |
| 夜景 2 | default | 40.72 / 57.62 | 30.11 / 42.01 | 4.43 / 6.20 | 74.66 / 91.15 |

户外和夜景的场景 GPU 中位数分别降低 60.0% 和 51.9%。两个固定机位分别入表 127 和 128 盏，无截断，且所有采样帧都复用了光簇。夜景逐灯关开，128/128 盏分别通过受光区域像素断言，光簇热图最大值为 4，九字与两字索引截图逐像素一致。户外每帧记录 35 次普通专用、30 次顶点遮罩专用、22 次纯色专用的绑定，夜景为 70 次纯色专用绑定。重建收益另用强制重建实验评估。

### 实际显示

每个固定机位关闭分析器预热 4 秒，按 SurfaceFlinger 中应用图层的 20 秒呈现时间戳统计。视锥外的灯仍保留在场景中。

| 机位 | 入表灯 | FPS | 间隔 P50 / P95，ms | 超过 34 ms / 总间隔 |
| --- | ---: | ---: | ---: | ---: |
| 户外 1 | 127 | 10.99 | 83.63 / 100.24 | 220 / 220 |
| 户外 4 | 128 | 12.35 | 83.52 / 83.58 | 248 / 248 |
| 夜景 2 | 128 | 13.11 | 75.14 / 100.20 | 264 / 264 |
| 夜景 1 | 113 | 13.48 | 66.84 / 100.16 | 271 / 271 |

另从跟随视角开始转动镜头各 12 秒。户外 9.25 FPS，间隔 P50 / P95 为 100.42 / 116.95 ms，转角 0.87 rad。夜景 15.16 FPS，间隔 66.80 / 83.50 ms，转角 1.42 rad。两者启动时入表 124 和 35 盏，转动过程可见集也会变化。这组测试只反映运行体验，不能直接与固定视角相减估计建簇时间。

### 选择依据与剩余成本

- 初轮短窗口实验表明，户外 / 夜景使用共享通用迭代器和两字索引为约 247 / 194 ms，换成九字索引为 262 / 225 ms。原有快速循环约 170 / 85 ms，独立编译普通光照路径约 96 / 50 ms。随后实验包用固定四次 PCF，户外进一步降到 86 ms，再覆盖 30 次顶点遮罩材质绑定降到 72 ms。跨包和短窗口只用于筛选，收益以最终同包两轮 ABBA 为准。
- 预变换在强制重建时将 ClusterBuild 从约 12.32 / 12.83 ms 降到 11.09 / 11.60 ms。合并天空、附件清除、无裁剪贴图和帧内蒙皮在本机未获得一致收益，现已移除相关实验实现。提前背面拒绝的实验包即使关闭运行时判断也出现回退，移出常规编译。
- 最终包普通 PBR PS 从 123,888 B 缩至专用版 52,672 B，纯色从 116,844 B 缩至 45,628 B。这是 SPIR-V 静态大小，不代表硬件指令数。新增专用和实验阶段合计约 754 KiB，APK 内压缩约 263 KiB。
- 逐像素比较同一检查点的 RGB，户外 665 / 2,462,400 个像素变化，最大通道差 9，差值超过 4 的仅 1 个像素。夜景 8,320 个像素变化，最大通道差 18，差值超过 4 的共 7 个像素。各轮重复同一配置的截图一致。单项实验中，关闭计算预滤波后专用着色和灯表路径与基线一致。
- 30 FPS 尚未达到。户外仅 HdrOpaque 已超过整帧预算约 21 ms，夜景同一通道用去约 30 ms。宿主侧 SceneRenderer::Prepare 的 P50 在夜景为 14.41 ms，在户外为 3.63 ms，需在场景提取、灯光准备和上传之间进一步分解。下一步优先分开测主绘制的几何、预深度覆盖、材质取样和直接光成本，结合实时线程轨迹定位场景 GPU 之外的耗时。宿主包含等待，不能将 CPU 和 GPU 中位数相加。

### 采集扰动与回归

在当时的实验包使用 frame 模式、采集开销对照与独立关 Bloom 对照再测一次，保持原 profiler 开启。每个窗口恢复同一检查点，下表列出宿主帧耗 P50 / P95，单位 ms。

| 机位 | 关闭 | frame | passes | frame | 关闭 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 户外 1 | 91.92 / 101.30 | 92.97 / 101.90 | 92.57 / 103.10 | 92.74 / 99.58 | 92.58 / 94.55 |
| 夜景 2 | 73.51 / 89.21 | 73.49 / 91.44 | 73.51 / 90.78 | 73.71 / 91.22 | 73.78 / 91.56 |

相对首个关闭窗口，两个场景的 P50 偏移均小于 2%，P95 偏移小于 5%。户外最后的关闭窗口 P95 比首个关闭窗口低 6.75 ms。此组尾部自然波动已超过 5%，不将小幅 P95 差异归因于单一开关。另用 frame 档只关闭计算 Bloom，户外场景 GPU P50 从 68.22 到 70.48 ms，夜景从 40.67 到 43.01 ms。

本轮 Android 验收包含 baseline、station、particles、inspection、outdoor-lighting、night-lighting、projectors、ridge、depot 和 rt-flat，另做前后台、触摸、只读命令隔离。每场 60 帧计时齐全，应用错误为零。Windows Debug 的 Vulkan 与 DX11 复测日常三场和户外、夜景、投影灯，Vulkan 额外验证 DigitalHuman 和按帧采集。
