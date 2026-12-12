# TextureGen 程序化纹理

[公开接口](../../../source/engine/Render/TextureGen/TextureGraph.h) · [HLSL 算法](../shader/texturegen/texture-ops.hlsli) · [集成测试](../../../tests/TextureGenTest.cpp)

一张计算图有一个输出。C++ 和 JSON 共用图校验、拓扑排序及执行计划。发布后可以组合已有算子、替换外部输入、修改配方和种子。每个可达的计算节点执行一次 Compute Shader，共享分支只算一次。新增算子需要更新引擎并离线重建着色器包。

## 构建和发布

在仓库根目录的 Windows x64 开发者终端中执行。双后端需要 MSVC、Windows SDK、Ninja、CMake 和带 DXC、SPIRV-Reflect、spirv-val 的 Vulkan SDK，环境变量 `VULKAN_SDK` 指向 SDK 根目录。

```powershell
cmake -S source -B build/texturegen -G Ninja -DCMAKE_BUILD_TYPE=Release -DUSE_DX11=ON -DUSE_VULKAN=ON -DBUILD_TESTING=ON
cmake --build build/texturegen --target TextureGenPublish
cmake --build build/texturegen --target TextureGenTest
ctest --test-dir build/texturegen -R "TextureGraphCPU|TextureGen_" --output-on-failure
```

应用链接 `engine`，发布时从 `build/texturegen/texturegen-assets/Release/` 取用对应后端的包。DX11 使用 `texturegen.shaderpack`，Vulkan 使用 `texturegen.vulkan.shaderpack`。按需携带 JSON 和外部纹理。包中包含三个预编译入口，运行时直接加载字节码。测试借用 FBXViewer 的材质和 PNG 导出工具，应用无需随包部署 Viewer。

## 用四个节点生成纹理

```cpp
#include "Render/TextureGen/TextureGraph.h"
using namespace Aurora;

// 在渲染线程创建，跨多次请求保留 generator。
TextureGenerator generator(packFile);
TextureGraph g;
auto field = g.FBM(6);
auto veins = g.Warp(g.Stripes(20), field, 0.3f);
g.Output(g.GradientMap(veins, {"#162638", "#728394", "#ECEFF1"}));

TextureGenParams p;
p.seed = 42;
p.tileable = true;
auto texture = generator.Generate(g, p);
```

同一配方也可以写为 JSON。用 `TextureGraph::Load(path)` 读文件，或用 `TextureGraph::FromJson(text)` 读字符串。用 `g.ToJson()` 导出 C++ 构建的图。

```json
{
  "nodes": {
    "field": {"op": "FBM", "octaves": 6},
    "lines": {"op": "Stripes", "x": 20},
    "veins": {"op": "Warp", "source": "lines", "field": "field", "x": 0.3},
    "stone": {"op": "GradientMap", "source": "veins", "colors": ["#162638", "#728394", "#ECEFF1"]}
  },
  "output": "stone"
}
```

`g.Validate(p.tileable)` 可在设备创建前校验并返回执行次数。节点名唯一，允许前向引用。图支持 1 至 512 个节点，拒绝环、未定义引用、未知字段、无效参数及直接输出 Input。未使用的节点仍要通过校验，但不占 GPU 资源。解析、校验、着色器加载及设备错误通过异常报告，调用方可捕获 `std::exception` 并打印 `what()`。

## 算子与数据约定

| 算子 | 主要参数与结果 |
| --- | --- |
| Noise、FBM | `frequency` 是单位 UV 内的网格数，默认 4。FBM 每层频率翻倍，`octaves` 取 1 至 12，`gain` 控制振幅衰减。 |
| Voronoi、Scatter | Voronoi 用 `jitter` 和 `edges` 选择抖动量与边缘模式。Scatter 生成星点或划痕，`angle` 用弧度，`radius × stretch` 不超过 1。以上四种噪声和散点算子的 `offset` 加到全局种子。 |
| Stripes、Tile、Shape、Gradient | 条纹用整数 `x,y`，砖块用 `columns,rows,gap,stagger`，形状用 `ring/line/box` 和 `radius,width`，渐变用 `scale,vertical`。 |
| Input、Channel | `slot` 指向外部 2D 纹理。Channel 取 `source` 的 `channel`，0 到 3 对应 RGBA。 |
| Warp、Transform | Warp 用 `field.r - 0.5` 乘以 `(x,y)` 偏移源 UV。Transform 对 UV 先缩放 `(sx,sy)` 再平移 `(dx,dy)`。 |
| Levels、Invert、GradientMap | Levels 对 RGB 按 `low,high` 归一化、截断再取 `exponent` 次幂。Invert 反相 RGB。GradientMap 按输入红通道在 2 至 4 个等距色标间插值。 |
| Blend、Add、Multiply | `base` 和 `layer` 为两张输入，`mode` 支持 `mix/add/multiply`。可选 `mask` 的红通道乘上 `strength`。加法和乘法保留底图 Alpha。 |

默认生成 1024 × 1024 的单层 RGBA8 纹理。写入前以线性空间计算，十六进制色标按 sRGB 解码，Alpha 保持线性。RGBA8 限制在 0 到 1，RGBA16F 可保留 HDR，R16F 限标量输出。彩色图转单通道请显式使用 `Channel`。Vulkan 的 R16F 需要 `shaderStorageImageExtendedFormats` 及对应格式的存储和过滤能力，缺失时生成失败。

`tileable` 默认关闭。开启后噪声按周期重复，采样器使用 Wrap。错行砖块需要偶数行，Transform 缩放需要整数，线性 Gradient 会被拒绝。外部输入需自行保证可平铺。材质采样生成结果时也应选择 Wrap。

## 外部输入与缓存

```cpp
auto rust = TextureGraph::Load("dev/data/texturegen/rust.json");
p.SetInput("metal", metal);  // std::shared_ptr<Texture>
auto first = generator.Generate(rust, p);
// 调用方原地更新 metal 的内容后
generator.Invalidate(metal);
auto next = generator.Generate(rust, p);
```

- 在渲染线程、进入渲染目标绘制前调用。外部资源应为当前设备上可线性采样的单采样 2D 纹理。每个 Input 直接引用纹理，按归一化坐标采样第 0 层。
- 缓存按图描述、尺寸、格式、平铺、种子及实际引用的输入对象匹配。命中直接返回同一 `shared_ptr<Texture>`。换对象会重新生成，原地修改需调用 `Invalidate`。已经交给材质的旧输出保持原内容，请将新的结果重新绑定。首版按需更新，没有逐帧调度。
- 每个生成器按最近使用顺序保留最多 128 项、128 MiB 输出，另持有所引用的外部输入及当前分辨率的 RGBA16F 临时纹理池。临时纹理仅在最后一次读取后复用。用 `Clear()` 释放生成器持有的资源。设备重建会自动清空缓存，切换后端应使用新后端的包和输入。
- 每步处理 8 × 8 线程组，最多三张输入和一张独立输出。DX11 逐步解绑 UAV 和 SRV，Vulkan 为每步保存独立描述符与常量快照，在一次批提交后等待完成。常规生成不会将像素读回 CPU。

## 示例与验证

| 类别 | 配方 |
| --- | --- |
| 自然材质 | [大理石](marble.json)、[木纹](wood.json)、[岩石](rock.json) |
| 规则铺装 | [砖墙](bricks.json)、[木板](planks.json) |
| 自然现象 | [云层](clouds.json)、[星空](stars.json)、[火焰](fire.json) |
| 表面细节 | [锈迹](rust.json)、[划痕](scratches.json) |
| 特效 | [能量环](energy.json)、[闪电](lightning.json) |

测试使用种子 42，火焰关闭平铺，其他配方开启平铺。锈迹绑定测试生成的金属底图。所有配方生成 1024 版本，大理石、云层、锈迹还生成 2048 版本。测试同时检查奇数尺寸、三种格式的材质采样、共享节点、缓存失效、设备重建和云层边缘连续性。

测试输出位于 `build/texturegen/texturegen-results/`。各后端目录包含 sRGB 预览 PNG 和 `metrics.csv`。双后端的 `comparison.csv` 对解码后的 RGBA8 预览做逐通道比较，要求平均绝对误差小于 0.05，最大差值不超过 16，满量程为 255。

调用 `generator.LastStats()` 获取本次派发数、临时纹理字节数、缓存命中状态和 GPU 时间。启用 `p.measureGpu` 会读取时间戳，可能引入等待，默认关闭。无有效时间戳时返回 -1。缓存命中没有新派发。

- `gpu_ms` 是本配方首次生成的 GPU 时间，`generate_ms` 是包含计时等待的 Generate 调用耗时，`readback_complete_ms` 从开始生成计至 CPU 读回完成，`cache_us` 是第二次请求的耗时，单位为微秒。
- `gpu_median_ms` 和 `recompute_ms` 分别为预热后五次强制重算的 GPU 时间和调用耗时中位数。锈迹通过 Invalidate 强制重算，其他配方递增种子。`scratch_bytes` 只统计本图用到的临时纹理，不含池中闲置纹理、最终输出和驱动开销。

算法与节点设计参考 [Shadertoy Himalayas](https://www.shadertoy.com/view/MdGfzh)、[Wood Planks](https://www.shadertoy.com/view/XsG3Dc)、[Adobe Brick Generator](https://experienceleague.adobe.com/en/docs/substance-3d-designer/using/substance-graphs/nodes-reference-for-substance-graphs/node-library/texture-generators/patterns/brick-generator) 和 [FastNoiseLite](https://github.com/Auburn/FastNoiseLite/blob/master/HLSL/FastNoiseLite.hlsl)。本模块的 HLSL 和配方独立编写。
