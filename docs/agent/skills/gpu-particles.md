# 按参考制作 GPU 粒子效果

适用于 Windows CharacterSample 的 DX11 和 Vulkan 发布包，使用 Python 3.10+ 标准库。新组件为 `ParticleEffect`，旧版 `ParticleSystem` 仍用于银河样例。制作时使用独立 dev 会话。运行程序只需要场景、资源和已编译的 Shader 包。

## 1. 先把参考拆成可观察的变化

1. 视频按实际时间戳选帧，保留触发前、亮度峰值、扩张中、亮核消失和尾部。将相对触发时间乘 60 后取最近整数作为 tick。帧率不同也要用同一时间轴。只有一张图时，明确写下时长、运动、背面和尺度的推测。
2. 用固定锚点、参照物尺寸和镜头对齐裁剪框。记录各层出现和消失时间、轮廓宽高、遮挡、亮暗关系、运动方向。先做主形状，再叠加火星、噪声和烟雾。每层给稳定的 `id`，后续调色时保留它和随机种子。
3. 先定机位、分辨率、曝光和 Bloom。逐层测试独显和关闭该层的画面。最后在完整场景中按正常速度播放，再换一个镜头和种子检查。参考、裁剪记录和试验输出留在包外。

## 2. 从双实例样例开始

在仓库根目录执行。手动回放可去掉 `--headless`，在窗口中按 R 重播。已有程序用 [命名会话指南](runtime-inspect-and-play.md) 连接。独立发布目录可将 `--app CharacterSample` 换成 `--exe <完整路径>`。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$out = (New-Item -ItemType Directory -Force .\tools\out\vfx-author).FullName
python -B $cli session start --name fx --app CharacterSample --renderer vulkan --headless --extra-args --demo vfx --width 1280 --height 720
python -B $cli vfx schema --session fx
python -B $cli vfx schema --session fx --module render
python -B $cli cmd sim.pause --session fx
python -B $cli scene get --session fx --node /PostProcess --detail full
python -B $cli vfx preview --session fx --node /Impact --ticks 1 6 12 25 42 66 --layer ring --out-dir "$out\impact"
python -B $cli vfx preview --session fx --node /Fire --ticks 75 89 90 91 102 --layer flames --out-dir "$out\fire"
python -B $cli render stats --session fx --detail full
```

[vfx.json](../../../dev/data/sample/character/demos/vfx.json) 中 `/Impact` 播放一次命中，`/Fire` 周期 1.5 秒。机位 1 同屏，2 命中近景，3 俯视，4 火焰近景。可通过 SDK 调用 `client.request("demo.view", {"index": 3})`。每次改机位单独输出，避免覆盖上一轮证据。

`vfx preview` 按严格递增的 tick 定位单个节点，其他节点和父变换保持当前帧。它在结束或捕获失败时尝试恢复该节点的 tick、暂停和隔离状态，以及全局模拟模式。切勿把不同时间的移动挂点当成同一个变换，涉及运动轨迹时从相同场景起点进行整场固定步重放。预览会改变 Agent revision，下一次写入前重新查询。

- `preview.png` 每列上方是 tick。加 `--layer` 后每列从上到下为合成、目标节点只保留指定层、目标节点关闭该层、合成与关闭图的绝对差。其他节点仍在画面中。每六列换行。原尺寸 PNG 独立保存。
- `preview.json` 记录机位矩阵、视口、实例参数、各帧路径、渲染序号和层统计。`contribution` 统计绝对差至少 3 个码值的像素，包含遮挡和后处理。独显能看出形状，开关差分才能判断最终图中该层的影响。
- 查 `render.stats.result.vfx` 或 CLI 响应中的 `result.vfx`。检查 `warnings`、各层 `skipped`、`error`、`tick`、`mask`、`candidates`、`dispatches` 和 `draws`。没有出生记录时 `no_births` 合理。出现 `mask_error` 查路径、通道和图节点，`atlas_error` 查整除，`budget_exceeded` 查同屏总量。有提交记录仍须看图。

## 3. 把新配方放入预览场景

将下列内容存为 `$out\pulse.json`。它用单层平面表达一个冲击环。遮罩取现有能量图的标量中间结果，颜色独立控制。

```json
{
  "version": 1,
  "layers": [{
    "id": "ring",
    "space": "at_trigger",
    "emit": {"burst": 1, "lifetime": 0.4},
    "render": {
      "mode": "plane", "normal": [0, 0, 1], "blend": "add",
      "color": "#FFEFA6", "end_color": "#F24019", "intensity": 4,
      "mask": {"recipe": "energy", "node": "glow", "channel": "r", "resolution": 256, "seed": 7}
    },
    "curves": {
      "diameter": [[0, 0.3], [0.3, 2.5], [1, 4.5]],
      "opacity": [[0, 0.5], [0.1, 1], [1, 0]],
      "dissolve": [[0, 0], [0.6, 0.15], [1, 0.9]]
    }
  }]
}
```

将批次存为同目录下的 `apply.json`。该文件只替换预览实例的引用，其他使用 `impact` 的实例保持原样。

```json
{
  "effects": {"pulse": "pulse.json"},
  "ops": [
    {"op": "set", "node": "/Impact", "components": {"ParticleEffect": {"effect": "pulse", "seed": 73}}}
  ]
}
```

```powershell
python -B $cli vfx validate --session fx --file "$out\pulse.json"
if ($LASTEXITCODE -ne 0) { throw 'Fix the definition before applying it' }
python -B $cli scene expand --file "$out\apply.json" --output "$out\expanded.json"
if ($LASTEXITCODE -ne 0) { throw 'Inspect the local batch' }
$before = python -B $cli status --session fx | ConvertFrom-Json
if (!$before.ok) { throw 'Missing preview session' }
python -B $cli scene batch --session fx --file "$out\expanded.json" --expected-revision $before.revision --detail full --check-errors
if ($LASTEXITCODE -ne 0) { throw 'Check committed before retrying' }
python -B $cli vfx preview --session fx --node /Impact --layer ring --ticks 0 4 8 12 20 24 --out-dir "$out\pulse-v1"
```

`vfx validate` 接收单份定义。它只执行 CPU 校验，返回层名、候选峰值上界和资源依赖。错误响应给出字段路径。磁盘文件、内置配方节点、GPU 上传和最终像素仍需在发布目录实测。成功返回的 `peak_candidates` 按最大寿命估计，短寿命粒子可能已不可见。

批次的 `effects` 支持直接内嵌定义或相对批次文件的路径。SDK 在本地展开为 `define_effect` 操作，`name` 是资源名，`definition` 是完整定义。若定义内提供 `id`，必须匹配资源名。修改共享资产时按稳定层名更改本地定义，再提交只有 `effects` 的批次。检查响应里的受影响实例。单实例变化优先使用 `seed`、`tint`、`scale`、`time_scale`，更大差异另建资源名。版本不匹配时重新读取再决策，`committed=true` 时不要重复提交。需要撤销时使用 `scene undo`。

## 4. 选择能表达参考的字段

从运行程序的 `vfx schema --detail full` 获取最新字段、范围和可运行的 `result.example`。只看一组字段用 `--module effect|layer|emit|motion|render|mask|curves`。

| 目标 | 可调字段与检查方法 |
|---|---|
| 触发和节奏 | 时间用秒，距离用米，角度用度，Z 轴向上。`period` 为 0 时只播一次。层在 `start` 爆发 `emit.burst` 个。`rate` 从起点开始每秒发射，发射窗不含末端。两者可叠加。多次爆发拆到不同命名层。循环时上一轮还活着的粒子会继续存在。 |
| 形状和轨迹 | `emit.shape` 用 point、ring、sphere 或 box，`extent` 表示半尺寸。`motion.direction`、`cone` 半角、`speed`、`acceleration` 和 `drag` 控制喷发。再试 `orbit`、`wobble` 和 `frequency`。`local` 随节点，`at_trigger` 固定在触发时的变换。 |
| 粒子外形 | 闪光选 billboard，火星选 velocity 加 `stretch`，地面环选 plane 加 `normal`。`diameter` 是图块完整宽度，遮罩可能只占其中一部分。`aspect` 为宽高比。拉伸只能表达短直线。当前无 Ribbon、Trail、Beam 和碰撞。 |
| 材质和遮挡 | 亮层用 add，暗烟用 premultiplied。后者由着色器乘透明度。指定 `order` 越大越后绘制，同序按层深度和稳定标识排序。无逐粒透明排序，重叠浓烟需换机位复看。`color`、`end_color` 接受 sRGB 十六进制或线性 RGB(A) 数组，发光强度用 `intensity`。 |
| 随机与衰减 | `lifetime`、`speed`、`angle` 可用标量或 [最小值, 最大值]。`curves` 的 diameter、opacity、brightness、dissolve 为标量或至多八个 [归一化年龄, 值] 键，横坐标严格递增。改变时长后重新核对曲线对应的真实时刻。 |

没有 `mask` 时使用圆形软斑。有遮罩时覆盖率由贴图控制，`recipe`、`graph`、`file` 三选一。

- 优先从 `energy.glow`、`lightning.bolts`、`clouds.puffs`、`fire.heat` 取线性 R。用内嵌 [TextureGraph](assets-and-texturegen.md) 时，先以 Shape 确定轮廓，再用 FBM、Warp 和 Levels 打乱边缘。烟雾可将噪声乘边缘衰减以避免矩形边框。灰度图的 Alpha 通常为 1。显式设置纹理种子并和纹理预览保持一致，组件种子独立控制粒子随机性。
- 项目 PNG 示例为 `"mask":{"file":"fx/embers.png","channel":"rgba"}`。文件放在 CharacterSample 发布目录的 `assets/demos/fx/embers.png`，路径用正斜杠。RGBA 方式按 sRGB 颜色和线性 Alpha 采样，单通道可用 r、g、b 或 a。图集在 `render` 指定 `columns` 和 `rows`，宽高应能整除。沿归一化寿命从左到右逐行取帧，`scroll` 控制每秒 UV 偏移。图集依赖须随项目一起发布。

## 5. 核对参考并保存

准备同机位的 8 位非交错 RGB 或 RGBA PNG，先将透明参考合成到约定底色。比较工具读取 RGB。每侧各传一张或一串对齐图像，`--reference-crop` 和 `--actual-crop` 各接左上角 X、Y、宽、高。裁剪后尺寸必须相同，无自动缩放。下例假设参考及固定空背景已放在 `$out\ref`，本地第 24 tick 时环已消失，其他节点保持静止。

```powershell
$local = "$out\pulse-v1"
python -B $cli vfx compare --reference "$out\ref\04.png" "$out\ref\12.png" --actual "$local\000004-composite.png" "$local\000012-composite.png" --ticks 4 12 --reference-background "$out\ref\empty.png" --actual-background "$local\000024-composite.png" --out-dir "$out\compare-v1"
```

`compare.png` 逐列显示参考、实帧和绝对差。`compare.json` 中的 `difference` 是两张图的差异，`reference` 和 `actual` 各自相对对应背景统计。默认任一通道绝对差至少 8 才计入变化像素。检查 `bounds_xywh`、`centroid`、`mean_rgb`、`darker_pixels` 和各帧变化比例。峰值取可见样本中全裁剪区平均绝对差最大的 tick，首末可见时刻也受采样间隔限制。省略背景时明确标记 `assumed_black`。底色不匹配、镜头运动或遮挡时，优先人工看图并注明局限。

例如参考第 12 tick 环宽 360 px，而实帧 240 px，先检查相机和遮罩所占比例。若节奏正确、各帧都偏小，可将直径键值按 1.5 倍试调。若只在峰值合成中看不到空心，检查闪光层时长、烟雾层序和 Bloom。每轮只改一个变量组，另存新目录，保留最佳版本和未解决差异。

在需要保存的场景中显式提交最终批次，检查无误后保存并从磁盘重载复看。保存包含场景当前播放状态，临时独显和屏蔽不写入场景。需要从起点播时先暂停全局模拟，再调用 `restart` 后保存。SDK `scene_invoke(node, "ParticleEffect", action, args)` 可调用 `restart`、`stop`、`seek` 和 `isolate`。停止只阻止后续发射，重新开始用 `restart`。直接 `seek` 默认暂停组件，传 `{"tick":12,"paused":false}` 可继续播放。`isolate` 接受 `{"solo":"ring"}`、`{"mute":"ring"}` 或清空用的 `{}`。

```powershell
python -B $cli scene invoke --session fx --node /Impact --component ParticleEffect --action-name restart
python -B $cli scene save --session fx --path "$out\candidate.scene.json"
if ($LASTEXITCODE -ne 0) { throw 'Save failed' }
python -B $cli scene load --session fx --path "$out\candidate.scene.json"
python -B $cli vfx preview --session fx --node /Impact --ticks 4 12 --out-dir "$out\replay"
python -B $cli logs --session fx --min-severity error
python -B $cli session stop fx
```

仓库专项通过 `verify --suite demo --scenario vfx` 调用，按 [构建与测试指南](build-and-test.md) 提供 `--renderer`、`--character-sample` 和 `--out-dir`。它检查样例的时钟、可见贡献、循环、编辑和重载。新参考仍须单独做实帧对照。

## 5. 复用配方和交付

与程序化场景一同交付时，可用 [定稿与异步加载](../../architecture/procedural-scene-loading.md) 保留参考机位和播放时刻。修改定义后先 `render refresh`，用 `scene save --finalize` 记录外部图集与配方的内容校验值。验证 `scene load-async` 最终结果的 `committed` 字段，再按相同机位截帧比较。出现 `not_ready` 时检查层错误，临时屏蔽错误层仍不能定稿。

[vfx_nova.json](../../../tools/agent/examples/vfx_nova.json) 是独立制作的四层效果，包含青色环、金色亮核、横向闪光和光点。复现时把第 3 节中 `pulse.json` 的内容替换为这份定义，设实例 `seed` 为 174。用机位 2，隐藏另一个节点，在 800×450 下采样 tick 2、7、14、21、34、43、49。每个层名参与随机数生成，调参时尽量不改名。

保存的场景包含定义，外部 PNG 仍须随包提供。制作包中的文件路径以 `assets/demos` 为根。用 [打包工具](../../../tools/package_scene.py) 发布时，如有文件遮罩，将 `--vfx-root` 设为对应根目录。工具默认运行独立播放器，确认未启用 Agent、没有未解析的粒子层，并把截图和报告放在 `verification` 下。检查截图，确认触发时刻和相机与制作端一致。

衡量成本时从工作树根目录执行下面的命令。按实际构建目录替换程序路径。压测和录屏错开运行。每个场景预热 12 帧，保存逐帧数据和中位数、P95。GPU 时间戳按请求 ID 去重，缺失样本不记作零耗时。

```powershell
python -B tools/agent/benchmark_vfx.py --renderer vulkan --exe Binaries/Character-vk-debug/CharacterSample.exe --frames 60 --out-dir tools/out/vfx/perf_vk
python -B tools/agent/benchmark_vfx.py --renderer dx11 --exe Binaries/Character-dx11-debug/CharacterSample.exe --frames 60 --out-dir tools/out/vfx/perf_dx11
```
