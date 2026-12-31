# 写实外海

`Ocean` 用于从水面上方观察开阔海域。海面由风浪和远处传来的涌浪共同驱动，支持贴浪、斜视、逆光和高空俯视。示例只显示天空和海水，适合在固定镜头下比较海况。

- Windows DX11 和 Vulkan 共用海况、计算着色器和水面着色器。Android Vulkan 默认运行性能版。
- 海平面覆盖整个世界 XY，Z 向上。海岸、海床、水下视角、屏幕折射、场景物体倒影、浮力和尾迹都在当前实现范围之外。
- 海面需要计算着色器、FP32 结构化缓冲区及可存储、可采样的 RGBA16F 纹理。两个档位都依赖这些能力。无计算支持时会报告初始化失败。

## 快速查看

在仓库根目录打开 PowerShell。完整构建矩阵见[构建和测试指南](../agent/skills/build-and-test.md)。

```powershell
.\build.bat -Modules "CharacterSample" -Config Release -Backend Vulkan
.\Binaries\Character-vk-release\CharacterSample.exe --renderer vulkan --demo ocean
```

[示例场景](../../dev/data/sample/character/demos/ocean.json)默认使用交叉海况，固定种子 431，曝光 −0.1 EV，近远裁剪面为 0.1 m 和 3000 m。进入场景时隐藏角色和无限地板，保留角色节点供其它 Demo 与检查点复用。

| 操作 | 作用 |
| --- | --- |
| `1`、`2`、`3`、`4` | 依次切换斜视、贴浪、高空和逆光机位。机位只改变视角，海况单独选择 |
| `0` | 回到围绕固定目标的跟随相机 |
| 右键拖动、滚轮 | 自由相机转向、调节视场角 |
| `WASD` 或方向键、`Shift` | 自由飞行和加速。朝上或朝下看时沿视线前进可以改变高度 |
| `R` | 恢复当前机位。要把海浪时间归零，重新载入 Demo |
| `F1` | 显示或隐藏控制面板，可切换四个海况、重新载入或打开场景检查器 |
| Android 触控 | 触摸唤出界面。摇杆移动，拖动转向，双指缩放，`Fast` 加速，`Camera` 循环机位。无操作时界面约 3 秒后隐藏 |

自由移动的高度下限为平均海面以上 1.25 m，未跟踪瞬时波峰。强风或提高波高后，先用机位 1 或 3 检查，再降低相机。波峰越过镜头会暴露单面水面几何的背面。

## 海况与场景参数

在自定义场景的普通节点上添加 [OceanComponent](../../source/engine/Scene/SceneComponents.cpp)。[场景提取](../../source/engine/Render/Pipeline/SceneRenderExtractor.cpp)按注册顺序选取第一个层级激活且启用的 Ocean。海拔取 `Environment.atmosphere.sea_level_m`，缺少环境时取 0 m。节点的平移、旋转和缩放不影响海面。选择 `physical_sky` 并指定太阳方向光可启用物理天空，示例中的 `/SunLight` 控制阳光位置和能量。

```json
{
  "name": "Ocean",
  "components": {
    "Ocean": {
      "seed": 431,
      "preset": 2,
      "direction_deg": 0,
      "performance": -1
    }
  }
}
```

[预设](../../source/engine/Render/Ocean/OceanSpectrum.cpp)定义两组独立波系。下表的 Hs 是谱有效波高，Tp 是谱峰周期，夹角为涌浪相对风浪的传播方向。数值用于构造场景。

| `preset` | 风浪 Hs / Tp | 涌浪 Hs / Tp | 夹角 | 观察重点 |
| --- | --- | --- | --- | --- |
| 0 微风平海 | 0.15 m / 2.4 s | 0.25 m / 8 s | 20° | 近处细纹、反光和极少的白冠 |
| 1 弱风长涌 | 0.25 m / 3 s | 1.80 m / 11 s | 30° | 长波通过时起伏明显，白冠仍少 |
| 2 交叉海况 | 1.20 m / 5 s | 1.80 m / 10 s | 65° | 两组波群交叉处的碎浪与残沫 |
| 3 强风大浪 | 4.20 m / 8.5 s | 1.60 m / 11 s | 25° | 尖峰、宽谷和成片断开的白冠 |

| 参数 | 取值和约定 |
| --- | --- |
| `direction_deg` | −360 到 360，0° 沿 +Y 传播，90° 沿 +X。使用浪的去向 |
| `wind_hs_m`、`swell_hs_m` | 大于 0 且不超过 12 m。0 继承相应预设值 |
| `wind_tp_s`、`swell_tp_s` | 2 到 20 s，0 继承 |
| `wind_spread_deg`、`swell_spread_deg` | 方向分布的半功率角，8° 到 90°，0 继承 |
| `wind_gamma`、`swell_gamma` | JONSWAP 峰值增强因子，1 到 10，0 继承 |
| `swell_angle_deg` | −180° 到 180°，−360 继承，0 表示与风浪同向 |
| `amplitude`、`choppiness` | 总位移幅度倍率 0 到 4，水平挤压倍率 0 到 2，默认均为 1 |
| `foam`、`detail` | 白冠强度和程序化微坡度强度，均为 0 到 4，默认 1 |
| `performance` | −1 使用平台默认值，0 完整版，1 性能版。控制台可临时覆盖 |

仅修改 `preset` 会保留显式覆盖过的字段。要按预设横向比较，先恢复继承值或重新载入 Demo。`amplitude=0` 会平整几何，若还需去掉微纹理造成的法线变化，同时设置 `detail=0`。

### 在同一模拟时刻比较

以下脚本创建独立的无窗口会话，暂停后再重载场景，将起始时刻固定在 0。先推进 12 帧，再固定机位和时间切换海况。修改控制台变量只影响本次进程，脚本退出时自动关闭实例。

```powershell
@"
import sys
from pathlib import Path
sys.path.insert(0, "tools/agent")
from aurora_client import AuroraSession

out = Path("tools/out/ocean_manual").resolve()
out.mkdir(parents=True, exist_ok=True)
session = AuroraSession("Binaries/Character-vk-release/CharacterSample.exe",
                        renderer="vulkan", headless=True, cwd=out, log_dir=out)
with session as c:
    c.pause()
    c.request("demo.select", {"id": "ocean"})
    c.step(12, 1/60)
    c.request("demo.view", {"index": 1})
    c.cvar_set("r.Ocean.Performance", 0)
    for preset in range(4):
        revision = c.scene_get_node("/Ocean")["revision"]
        c.scene_set("/Ocean", components={"Ocean": {"preset": preset}}, expected_revision=revision)
        c.render_refresh()
        sea = c.render_stats(detail="full")["result"]["pipeline"]["ocean"]
        print(sea["time_s"], sea["preset"], sea["waves"]["target_hm0_m"])
        c.screenshot(out / f"sea-{preset}.png", include_ui=False)
    assert c.logs(min_severity="error")["result"]["count"] == 0
assert session.exit_code == 0 and all("Validation Error" not in log for log in session.read_output())
"@ | python -B -
```

## 每帧如何生成海面

### 波谱和模拟时钟

[OceanSpectrum](../../source/engine/Render/Ocean/OceanSpectrum.cpp)在 CPU 上分别生成风浪和涌浪的方向性 JONSWAP 谱，以 `ω² = g|k|` 演化。频率和方向积分转换到二维波数格后，按相邻频带窗口分配功率。随机相位由种子、频带和带符号的频格坐标确定。直流与 Nyquist 行列清零。两个波系分别归一化，叠加后校正有限样本的交叉项。

合成目标为 `Hm0 = 4√m₀ = amplitude × √(Hs_wind² + Hs_swell²)`。这里的 `m₀` 是高度方差。单个浪峰的高度、某帧屏幕区域内的起伏以及斜率方差是不同的量。

[OceanWaves](../../source/engine/Render/Ocean/OceanWaves.cpp)接收以秒计的双精度模拟时刻。`SceneViewRequest.oceanTime` 未设置时使用全局模拟时间。CharacterSample 在加载场景时重置海浪起始时间，将相对时刻写入检查点。每 256 s 在 CPU 重设相位基准，GPU 使用相对基准的短时间求值。

- 同一时刻且影响波场的参数未变时直接复用结果。暂停刷新、多机位重绘和 FXAA 失败重画不额外推进历史。
- 同种子、连续向前且单次增量不超过 0.5 s 时，改变波谱可在 1.5 s 内混合新旧频谱。混合增益依据每带方差和协方差校正。切换时跨越相位基准、暂停改参数或修改种子时直接更新。
- 泡沫按前后两帧的模拟时间差回溯和指数衰减。长帧会合并时间，跳过的中间波峰不会逐个重算。
- 首帧、回退时间、切换档位、长跳时或重建资源后，在有波浪和泡沫时用此前 0.6、0.4、0.2 s 的全部有效频带预热，再求当前时刻。检查点保存参数和时钟，GPU 泡沫历史由预热重建，残沫像素可能与保存瞬间不同。

### 计算顺序和资源

[SceneRenderer](../../source/engine/Render/Pipeline/SceneRenderer.cpp)在渲染通道外录制海浪计算。各频带顺序复用行列缓冲，读写纹理分开绑定。稳态每带两次逆变换、一次表面求值和两次 mip 归约。跨频带的白冠和残沫共用一次计算和两次 mip 归约。稳态完整版共 18 次派发，性能版 13 次。暂停复用时派发数为零，只有相机跨过 16 m 对齐窗口边界时需要 3 次派发来重投影泡沫。

| 资源 | 格式与通道 |
| --- | --- |
| 波谱和行列临时缓冲 | FP32 `float4` 结构化缓冲。谱记录为复振幅、角频率和频格半径倒数，过渡时保留旧谱 |
| `Displacement` | 每带一张 RGBA16F 单级纹理，XY 为水平位移，Z 为波高，W 为水平映射的雅可比行列式 |
| `Surface` | 每带一张 RGBA16F 完整 mip 链。RG 为考虑水平形变后的坡度，B 为远处的瞬时白冠信号，A 为坡度长度平方的均值 |
| `FoamTile` | 256 m 见方，完整 512²、性能 256²。两张 RGBA16F、各 9 级 mip 交替读写。R 为新生白冠，G 为残沫密度，BA 为相对漂移偏移量（米） |
| `OceanDetail` | 共享的线性 RGBA8 KTX2，512² 到 1² 共 10 级。RG 编码微坡度，B 为泡沫网纹，A 为斑驳遮罩 |

1. [ocean-fft](../../dev/data/shader/dx11/ocean-fft.cs.hlsl)依据共轭频格构造实波场，打包两组复数逆变换。行、列两次派发各写一次转置，得到高度、水平位移和散度。
2. [ocean-surface](../../dev/data/shader/dx11/ocean-surface.cs.hlsl)对周期域做中心差分，用两个切向量的叉积求坡度与局部水平压缩。压缩、曲率和朝向控制远景的瞬时白冠。
3. [ocean-foam](../../dev/data/shader/dx11/ocean-foam.cs.hlsl)在未作水平位移的海面坐标中，按各自网格尺度计算长波和风浪导数。合并导数后用最大主压缩、水平面积压缩、局部凸度、相对浪高和传播方向上的坡度定位破碎前沿。短波只调制新沫，风向用于给主轴定向。
4. 每帧按风向漂移、沿坡滑移和局部挤压回溯历史。网格已携带波浪轨道运动。新沫快速聚集和消退，独立的残沫层从白冠获得补给，按 1.15 至 2.15 s 的时间常数衰减。相机移动时按旧窗口坐标重投影，离开窗口的历史作废。暂停平移直接复制重叠像素。窗口边缘淡出至逐频带的远景信号。
5. [ocean-mips](../../dev/data/shader/dx11/ocean-mips.cs.hlsl)分别平均坡度、一阶覆盖率和坡度二阶矩。像素着色时用 `E[|s|²] − |E[s]|²` 估计未解析的坡度方差，补偿镜面展宽。

### 网格、地平线和光照

[OceanRenderer](../../source/engine/Render/Ocean/OceanRenderer.cpp)用共用的[规则网格](../../source/engine/Render/Common/GridPatch.h)实例化相机周围的同心方环。中心为 4×4 块，外环每级最多 12 块，边长逐级翻倍。[顶点着色器](../../dev/data/shader/dx11/ocean-surface.vs.hlsl)将奇数顶点向父格收拢，按格距逐步移除短波几何位移。周期域以 `世界 XY / 域长 + 0.5 / 分辨率` 取样，投影使用相机相对坐标。

外圈在 720 到 2200 m 范围内逐渐减小几何位移。地平线沿用物理天空的 6360 km 半径，以曲面近似下沉到切线附近。超过远裁范围时仅压缩投影距离，空气透视仍使用视线和海面的交点距离。超出空气透视 LUT 最后一层的额外路径按分色消光近似，向地平线附近的天空辐亮度收敛。远海写入的深度经压缩，不能用它精确反推海面距离。

[像素着色器](../../dev/data/shader/dx11/ocean-surface.ps.hlsl)合成多带坡度、细纹和泡沫。泡沫用随水面偏移的程序化纹理破开轮廓。白冠中心较密实，残沫随密度降低逐步露出海水，重叠时优先显示白冠。可参阅[开源算法调研](whitecap-references.md)和[同帧验证](whitecap-validation.md)。[光学函数](../../dev/data/shader/dx11/ocean-optics.hlsli)用 0.02037 的正视反射率、GGX 和 Smith 遮蔽计算太阳亮带。完整路径在风向基底上展宽高光，按坡度统计和像素导数抑制闪烁。深海散射、背光浪脊透射使用有效光学厚度近似。泡沫接受日光和天光，同时压低镜面反射。

物理天空卷积仅包含晴空，太阳盘对应的直射高光单独计算。云图只有一级，完整路径沿反射方向做五点空间过滤。两个档位都可用太阳方向的云透过率近似调节直射光。没有逐点投射的云影，水面不接收场景局部灯光和阴影。

海面在 `HdrOpaque` 内位于动态不透明物体之后、透明提交与粒子之前，直接写颜色和深度，随后统一进行 HDR 后处理。该路径无需场景色、深度副本或反射相机。停用海面时释放海浪资源。

## 完整版和性能版

| 项目 | 完整版 | 性能版 |
| --- | --- | --- |
| 周期域 | 1536、211、29 m，各 256² | 1536、211 m，各 128²，按新的可解析波数重新分配频带 |
| 每块网格 | 32×32 格 | 16×16 格 |
| 坡度过滤 | 掠射像素可沿长轴分两段采样，两组动态微纹理 | 单次梯度采样，一组增强的微纹理，补偿未解析谱尾 |
| 光照 | 方向性太阳高光、云层反射、浪脊透射 | 各向同性高光，保留天光和直射云衰减，简化散射并跳过云层反射 |
| 白冠与残沫 | 512² 双层历史，短波参与调制，多尺度侵蚀 | 256² 双层历史，省去短波调制和额外纹理采样 |

`r.Ocean.Performance` 优先于组件。设置为 `-1` 后再由组件选择，组件也为 `-1` 时，`GA_MOBILE_RENDER` 使用性能版，桌面使用完整版。两档通过同一套着色器的运行时分支切换。性能版未分配第三个模拟域，第三组纹理槽绑定第二域以满足公共布局。公共绑定仍会出现在着色器反射信息里。切换会重建波场资源，性能比较要分别记录重建和稳态帧。

性能版在 75 米以内跳过空气透视纹理采样，至 150 米平滑恢复。地平线附近的天空查找表会混入地面颜色。最远一段海面在投影时向上补偿不超过 0.00046 弧度，保留实际光程。移动样例在 `mobile.cfg` 设置 `r.Ocean.PerformanceSkipBloom=true`。该选项只在有性能版海面的视图跳过整幅画面的 Bloom，默认值为 false。场景里如果还有需要泛光的物体，可以关闭该选项。

## 采集与性能复测

[本次实测](ocean-validation.md)包含设备、测量范围和数值。运行下列命令前按上文准备 Windows 发布包，Android 则安装 Release APK（涉及 `run-as` 截图读回时使用 Debug 包）。录制脚本让引擎每次步进 1/30 秒，直接将无界面 PNG 交给 FFmpeg。每组包括贴水横移、逆光前进、升高俯视，默认每段 150 帧。录像时间轴与设备实时帧率分开统计。

```powershell
$root = 'tools/out/ocean/final'
python -B tools/agent/capture_ocean.py --out-dir $root
python -B tools/agent/capture_ocean.py --movie --width 1600 --height 900 --out-dir $root
python -B tools/agent/verify_android_lifecycle.py --serial $serial --ocean --out-dir "$root/mobile"
foreach ($pct in 90,60,25) {
    $order = 'sky,full,performance,performance,full,performance,full,full,performance,sky'
    if ($pct -eq 60) {
        $order = 'sky,full,performance,performance,full,full,performance,performance,full,sky,grid16,no_cloud,no_foam,flat,frozen,with_bloom'
    }
    python -B tools/agent/profile_android_character.py --serial $serial --scenario ocean --coverage $pct --variants $order --warmup 12 --frames 60 --mode passes --out-dir "$root/ab$pct"
}
python -B tools/agent/benchmark_android_present.py --serial $serial --scenario ocean --seconds 20 --out-dir "$root/ocean_present"
python -B tools/agent/summarize_ocean.py --root $root
```

`r.Ocean.Probe` 只用于定位开销，默认 0。模式 1 固定零时刻并输出常量色，2 只换成 16 格网格，3 跳过反射云图的五次采样，4 跳过泡沫着色并保留白冠求解，5 固定零时刻并保留着色。对应的采样标签为 `flat`、`grid16`、`no_cloud`、`no_foam`、`frozen`。`with_bloom` 用性能版强制保留泛光，仅作成本对照。

## 重新烘焙程序化细节

[配方](../../dev/data/sample/character/demos/ocean-detail.json)和[线性纹理](../../dev/data/sample/character/demos/ocean-detail.ktx2)一起维护。普通运行只读取 KTX2。修改配方或生成算法后，在带有 TextureGen 着色器包的桌面环境中运行[烘焙脚本](../../tools/agent/bake_ocean_detail.py)。

```powershell
$exe = ".\Binaries\Character-vk-release\CharacterSample.exe"
python -B .\tools\agent\bake_ocean_detail.py --exe $exe
python -B .\tools\agent\bake_ocean_detail.py --exe $exe --check
```

脚本使用 Python 标准库和项目 SDK 启动无窗口 CharacterSample，通过 `texture.validate` 和 `texture.preview` 计算 FBM、Warp、NormalFromHeight、Voronoi 和 Levels。由有符号法线还原梯度，居中后按每轴 0.30 的目标 RMS 编码。各 mip 在线性空间按面积平均，A 通道独立参与过滤。禁止按 sRGB、透明贴图或普通法线图重新生成 mip。

- `--check` 再次烘焙并比较文件字节。脚本输出配方与纹理摘要，中间图和引擎日志在 `tools/out/ocean/detail/<renderer>/`。逐字节比较应固定后端、GPU 和驱动。跨后端浮点舍入可能造成少量量化差异。
- 第二后端可指定 `--renderer dx11`，并用 `--output` 指向单独的比较文件。修改成品后重新发布 CharacterSample 或重新构建 APK，核对部署目录里的同名文件。
- 其它宿主通过 `RendererConfig.oceanDetail` 指定路径。空路径使用 1×1 中性纹理，`detail_loaded=false`。显式路径缺失或损坏时初始化报错。CharacterSample 始终提供路径。

## 复现与验证

### 桌面

```powershell
.\build.bat -Modules "CharacterSample,Tests" -Config Release -Backend Vulkan
ctest --test-dir intermediate\windows\Vulkan\Release -R "^(OceanTests|SceneRendererGpuTests_vulkan)$" --output-on-failure
python -B .\tools\agent\aurora_cli.py verify --suite demo --scenario ocean --renderer vulkan --character-sample .\Binaries\Character-vk-release\CharacterSample.exe --out-dir .\tools\out\ocean_vk

.\build.bat -Modules "CharacterSample,Tests" -Config Release -Backend DX11
ctest --test-dir intermediate\windows\Release -R "^(OceanTests|SceneRendererGpuTests_dx11)$" --output-on-failure
python -B .\tools\agent\aurora_cli.py verify --suite demo --scenario ocean --renderer dx11 --character-sample .\Binaries\Character-dx11-release\CharacterSample.exe --out-dir .\tools\out\ocean_dx11
```

- [OceanTests](../../tests/OceanTests.cpp)检查单频逆变换、共轭残差、频带功率分配、空间方差、相位基准和极端参数。
- [OceanGpuCases](../../tests/OceanGpuCases.h)由 SceneRendererGpuTests 调用。它读回两档四种预设的 GPU 位移、坡度和末级 mip，对照 CPU 直接求和，检查远景覆盖率、二阶矩、双层历史、残沫分离、暂停重投影、同刻复用、关闭清空和回退预热。日志中的各带平均白冠之和不等同于屏幕白色像素占比。
- [海洋专项](../../tools/agent/verify_demo.py)重新选择场景后按 1/60 s 步进，以相同太阳、曝光、机位和种子对照四种海况。查看输出目录中的 `report.json` 和 `ocean/`。水面差异取图像高度 60% 到 90% 的区域，排除天空和近地平线。暂停重绘、推进时间、关闭海面、切换场景、恢复检查点和改变太阳都应分别检查。恢复后的残沫差异单独记录。

### Android Vulkan

先按 [Android 指南](../agent/skills/android-device-testing.md#4-charactersample-构建与真机运行)构建、安装同一版本 CharacterSample，记录 APK 摘要。下面的脚本会启动和停止设备上的 CharacterSample。性能采集使用 Release 包（涉及 `run-as` 截图读回时使用 Debug 包），`$serial` 为目标设备序列号。

```powershell
python -B .\tools\agent\aurora_cli.py verify --suite android-character --scenario ocean --serial $serial --out-dir .\tools\out\ocean_android
python -B .\tools\agent\profile_android_character.py --serial $serial --scenario ocean --view 1 --sea-state 2 --mode passes --warmup 12 --frames 60 --variants sky,full,performance,performance,full,sky --out-dir .\tools\out\ocean_profile
python -B .\tools\agent\benchmark_android_present.py --serial $serial --scenario ocean --ocean-view 1 --ocean-profile both --seconds 20 --out-dir .\tools\out\ocean_present
```

[Android 专项](../../tools/agent/verify_android_character.py)复用桌面的海况、时钟和状态断言，跳过桌面截图差异断言。另用[分段采集脚本](../../tools/agent/profile_android_character.py)查看各档位的帧、截图、温度和内存，脚本要求短边 1080。`sky` 关闭海面，`full` 和 `performance` 在相同机位对比。分开报告 CPU、GPU 中位数与 P95，再用[连续呈现脚本](../../tools/agent/benchmark_android_present.py)检查实际呈现。分段计时可能有开销，不能直接换算成持续帧率。

### 定位问题

切换到 `Lit` 后，用 `render refresh` 更新快照，再用 `render stats --detail full` 核对 `render_serial` 和 `stale`。查看 `result.pipeline.ocean` 及其 `waves` 字段。会话和截图命令见[运行时指南](../agent/skills/runtime-inspect-and-play.md)。

| 现象 | 优先检查 |
| --- | --- |
| 只见天空 | `r.Ocean.Enabled`、组件 `enabled`、层级激活与 `Lit` 模式。`pipeline.ocean` 缺失表示未走该路径。检查 `ocean_prepare` 和 `ocean_draw` 报错、着色器资源、细节路径及设备能力 |
| 画面静止 | 比较 `time_s`、`waves.updates` 和 `waves.dispatches`。暂停时刷新不会推进时钟。检查 `sim.step` 后的时间和水面区域差异 |
| 预设或档位不符 | 核对 `preset`、`performance`、`waves.resolution`、`waves.bands` 和显式参数。`waves.hm0_m`、`slope_variance` 来自谱系数，实测高度还需 GPU 读回 |
| 波纹或泡沫异常 | 查看 `detail_loaded`、`waves.transition`、`foam_history` 和 `warmup_steps`。用 `r.Ocean.Debug=1` 看归一化波高，`2` 看着色法线，`3` 的红色为新生白冠，青色为残沫，重叠处接近白色，远景只显示红色的瞬时信号 |
| 远处接缝或闪烁 | 用 `r.Ocean.Debug=4` 看 LOD，`5` 看扣除泡沫后的太阳高光。冻结时间后平移、转镜，再固定镜头推进时间，分开判断网格、采样和波形变化。结束后将调试值还原为 `0` |
| 海面帧耗偏高 | 打开 `prof.Enabled`，按 `pipeline.gpu_timing.request_id` 对齐延迟查询。`ocean_simulation_gpu_ms` 只覆盖准备阶段，水面绘制包含在共享不透明通道内。另做相同机位和海况的开关对照。缺少有效查询时记录为不可用 |

Vulkan 验收同时核对 `logs.query(min_severity="error")` 的数量为 0，以及桌面 stdout/stderr 或 Android logcat 中无 `Validation Error`。统计、像素差异和主观画质分开记录。
