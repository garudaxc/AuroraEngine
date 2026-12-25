# Skill: 程序化纹理与 PBR 纹理路由预设

## 1. TextureGraph（JSON DAG 程序化纹理）

- 源码接口：`source/engine/Render/TextureGen/TextureGraph.h`
- 使用说明与配方：`dev/data/texturegen/README.md`
- 离线校验：无需 GPU 设备即可调用 `TextureGraph::Validate(tileable)` 检查节点与参数合法性。
- 验证测试：`TextureGraphCPU`（CTest `cpu` 标签）与 `TextureGenTest`。

### 从算子查询到 GPU 预览

在 [CharacterSample 山坡示例](procedural-modeling.md)启动的 `nordic` 会话里，先查询当前程序支持的名称、参数和图，再用小图检查中间结果。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$out = (New-Item -ItemType Directory -Force .\tools\out\nordic).FullName
python $cli texture schema --session nordic
python $cli texture schema --session nordic --op FBM
python $cli texture schema --session nordic --recipe rock
python $cli texture validate --session nordic --recipe rock --graph-node stone
python $cli texture preview --session nordic --recipe rock --graph-node stone --resolution 128 --seed 57 --tileable --uv '[[0,0],[0.25,0.5],[1,1]]' --path "$out\stone.png"
python $cli texture preview --session nordic --recipe rock --graph-node surface --resolution 128 --seed 57 --tileable --path "$out\surface.png"
```

- `texture.schema` 默认仅列算子名称、配方和预算。用 `--op` 获取一个算子的参数和可运行图，`--recipe` 获取配方的完整图、输出和外部依赖，`--detail full` 查询全部算子。名称区分大小写，图中节点名由作者定义。
- `texture.validate` 在 CPU 端接受 `recipe`、`graph` 或 `materials` 三选一。前两种可指定 `graph_node`，只编译它依赖的分支。`valid=true` 说明结构合法，继续检查 `required_inputs`、`missing_inputs`。例如 `rust` 的最终输出需要外部 `metal` 纹理，在当前 Agent 接口未绑定，单独预览 `oxide` 可成功。
- `texture.preview` 需要 dev 和支持 GPU 读回的应用。指定 `recipe` 或 `graph`，提供 `path` 和 `uv` 至少一项。方形图默认 256，`width` 和 `height` 可分别覆盖，范围 1 至 2048。最多 64 个 UV 对，范围 [0,1]。按最近像素返回转换前的 RGBA 和整数像素坐标。PNG 的 `auto` 将颜色转为 sRGB、标量保持线性、有符号法线映射到 [0,1]。指定 `channel` 可查看单个分量或 RGB、RGBA。
- 预览默认 `seed=42`、`tileable=false`。材质与校验的默认平铺开关为 true。要比对材质，显式传相同种子、尺寸和平铺设置。预览返回估计派发次数、实际派发次数、缓存命中、临时字节数和 GPU 计时字段。按需启用 `measure_gpu`，未测量或缓存命中时不要用该值评估性能。
- [nordic_slope.json](../../../tools/agent/examples/nordic_slope.json) 将 `rock` 的 `surface`、`stone`、`noise` 分别接入 `shared_graph.outputs` 的 `base_color`、`height`、`roughness`。`height` 用于生成法线。每个输出按依赖裁剪图，使用同一随机种子。实帧通道状态见[材质诊断](scene-diagnostics.md)。

## 2. PBR 纹理路由预设（FBXViewer）

- 在 PBR 材质模式下，可通过 `--texture-preset <path.json>` 或拖放 JSON 加载纹理路由预设。
- 通道表达式脚本（`source/sample/FBXViewer/TextureChannelScript.h`）为确定性、无副作用的字节码表达式 VM，支持 `+ - * /`、RGBA 分量选择以及 `rgb`、`clamp01`、`normalize`、`decodeNormal` 等内建函数，可输出 `baseColor`、`normal`、`metallic`、`roughness`、`opacity`、`emissive`、`ao`。
- 诊断：`FBXViewer --inspect <model.fbx> --output model.json` 可在不创建窗口/GPU 设备下导出 UV 集、切线覆盖率、材质槽与贴图回退原因。

## 3. 设计原则

- 纹理生成与材质通道计算优先沿用声明式 JSON 与受限微 DSL，不引入通用动态脚本语言，保持确定性与跨平台兼容。
