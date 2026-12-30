# P1　参数化装配、显式网格与多级细节

> [总体规划](procedural-game-roadmap.md) · [P2 材质](p2-procedural-materials.md) · [P4 动作与声音](p4-procedural-motion-audio.md)。基线 `1f7d042`。下方先列首版可用功能，第 1～6 节保留完整设计目标。

## 当前实现与复现

[示例箱体](../../tools/agent/examples/p1_cargo.json) 使用 4 份网格配方、3 种材质和 1 个装配定义。顶层 `prefabs` 由 Python 场景加载器转为原生 `define_prefab` 操作，定义在网格和材质之后送入引擎。场景保存装配定义和实例源数据，重新加载后由 [PrefabInstance](../../source/engine/Scene/Procedural/ProceduralPrefab.cpp) 恢复可见分组及代理。不要将派生节点 ID 或进程内的 `geometry_token` 存为长期引用。

在仓库根目录用 PowerShell 7 运行以下步骤。需要已构建的 Windows Vulkan Debug CharacterSample。校验宽度不会改变场景，下一条批处理只打开门。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
python $cli session start --name p1-check --app CharacterSample --config Debug --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'Session failed' }
try {
    python $cli scene batch --session p1-check --file .\tools\agent\examples\p1_cargo.json --check-errors
    python $cli prefab schema --session p1-check
    python $cli prefab validate --session p1-check --asset cargo_box --params '{"width":2.8}'
    '[{"op":"set_prefab_params","node":"/Cargo","angles":{"door":-95}}]' | python $cli scene batch --session p1-check --file -
    python $cli prefab inspect --session p1-check --node /Cargo --detail full
    python $cli logs --session p1-check --min-severity error
} finally {
    python $cli session stop p1-check
}
```

- `mesh schema --op <名称>` 查询算子。已接入第 3 节 A、B、C 的十个算子和 `mesh_vertex_mask`。截面为逆时针简单多边形，波纹板是开放曲面。第 3 节 D 的通用倒角、凸凹曲率、局部遮蔽与自动减面见下文。
- `set_prefab_params` 按键更新 `params` 和 `angles`。示例支持 `width` 1.6～3.2 米、`paint` 为 `#RRGGBB`、`door` 为 −105°～0°。可选 `forced_lod` 从 0 编号，−1 恢复自动分档。装配根和实例使用正等比缩放。分段降级当前处理倒角箱、圆柱、通用倒角与波纹板，`last_lod` 指定零件最后可见档。
- `spawn_prefab.instances` 沿用 Instance 分布。批次中的颜色只作用于声明 `tint` 的分组。通过 `extract_prefab` 传根节点、原始零基 `index` 和新名称，使用 `ref` 在同一批次编辑分离出的独立子装配。最后一个实例保留在原批次。已有分离项时禁止替换原分布。可撤销分离，暂不支持自动并回。
- 支持嵌套装配、跨层锚点和铰链。当前用同步编辑更新姿态及静态碰撞代理，连续运动和运动学碰撞留给 P4。异步编译和离线预烘焙尚未接入。
- 单装配限制为 8 层挂接、4,096 件、展开网格配方累计 16 MiB、所有 LOD 合计 100 万顶点。有实例分布时，碰撞代理实例上限 16,384，渲染分组实例上限 100 万。

[CPU 回归](../../tests/MeshGenTests.cpp) 检查封闭边、切线、遮罩、装配、复制、重载与错误路径。[实景回归](../../tools/agent/tests/test_prefab_integration.py) 按 [构建指南](../agent/skills/build-and-test.md) 设置 `AURORA_AGENT_TEST_EXE` 为 CharacterSample、`AURORA_AGENT_TEST_RENDERER` 为 `dx11` 或 `vulkan`、`AURORA_AGENT_TEST_OUT` 为输出目录，再运行 `python -B tools/agent/tests/test_prefab_integration.py -v`。输出按后端分目录保存截图、场景与 `measurements.json`。

### 表面处理与自动减面

[叉形支架](../../tools/agent/examples/p1_surface.json) 将 U 形截面挤出，为内外棱倒角，计算曲率和遮蔽，最后投影 UV。销轴与支架分别减面，合并后保留两个材质槽。在上面的会话关闭前可单独加载示例。

```powershell
python $cli scene batch --session p1-check --file .\tools\agent\examples\p1_surface.json
python $cli mesh validate --session p1-check --asset yoke
python $cli mesh preview --session p1-check --asset yoke --mode occlusion --path .\tools\out\p1\ao.png
python $cli mesh sample-surface --session p1-check --asset yoke --points '[[0,0.6]]'
python $cli prefab inspect --session p1-check --node /Bracket --detail full
```

| 算子 | 输入与约束 | 结果 |
|---|---|---|
| `mesh_bevel` | `source` 为封闭、绕序一致的三角网格。按完全相同的坐标跨 UV 接缝识别邻面。`angle_deg` 默认 30°，`selection` 可选 `both`、`convex`、`concave`。必填 `width` 表示沿相邻面向内退让的局部距离。`segments` 取 1～8。 | 新面可指定 `bevel_slot`。默认严格检查邻接、收口、边长、翻面和闭合性。显式设置 `clamp_width:true` 时统一折半重试，最多 16 次尝试。开放边、非流形与无法确定收口的角点不会自动修复。局部检查无法排除远处曲面之间的自交。 |
| `mesh_curvature_mask` | 对每个几何顶点，按符号分别取相邻棱最大二面转角的绝对值，除以 `angle_deg`（默认 90°），限制到 0～1。开放边跳过。 | `convex`、`concave` 两个独立顶点通道。遮罩在整个三角面内插值，局部精度取决于几何密度。 |
| `mesh_occlusion_mask` | 必填局部半径 `radius`，`samples` 默认 32，范围 1～128。按角度加权顶点法线，确定性余弦半球采样，通过三角形 BVH 查询。单次最多 400 万条射线。 | `occlusion` 为被遮挡的射线占比，0 表示完全通透。只考虑输入网格中的几何。 |
| `mesh_simplify` | `ratio` 为目标保留比例，范围 0.001～1。`target_error` 为相对误差上限，默认 0.01，范围 0～1。 | 各材质槽独立调用随引擎构建的 meshoptimizer，锁定开放边界，考虑法线、UV 和遮罩差异。约束可能使输出高于目标面数。 |

`mesh validate` 试算后返回 `bevel.edges/width`、`masks` 的通道范围与 `simplify.input/output/error`。合并多个来源时边数和面数相加，宽度取最小有效值，误差取最大值。连续减面时统计最后一次。遮罩与 `mesh_vertex_mask` 的 `axis` 通道共存，可由 `mesh sample-surface` 按重心坐标读取，或由 `mesh preview --mode axis|convex|concave|occlusion` 按固定 0～1 灰度检查。遮罩仅存于 CPU，不改变 GPU 顶点格式。

在装配的非零 LOD 上设置 `simplify_ratio`。比例小于 1 时可以指定 `simplify_error`、`simplify_min_angle_deg` 和 `simplify_max_edge`。每档先应用分段规则与 `last_lod`，再对保留的零件独立减面，最后变换合并。缓存键包含网格修订号、参数、分段比例、保留比例和全部减面约束。LOD0 保留原配方。用 `prefab inspect` 对照 `groups[].lods[].simplify` 和最终 `triangles`，用 `forced_lod` 检查轮廓与材质接缝。

### 几何质量诊断和局部细分

[细分配方](../../tools/agent/examples/p1_refine.json) 保留两个可独立查询的分支。`before` 在原倒角网格上计算曲率，`wear` 在局部细分和重三角化后重新计算曲率，输出再烘焙局部遮蔽并投影 UV。下列命令在运行中的 `p1-check` 会话执行。最后一条需要先加载叉形支架场景。

```powershell
$graph = '.\tools\agent\examples\p1_refine.json'
python $cli mesh schema --session p1-check --op mesh_refine
python $cli mesh diagnose --session p1-check --file $graph --graph-node wear --require-closed --intersections --max-edge 0.5
python $cli mesh diagnose --session p1-check --file $graph --finalized --detail full
foreach ($node in 'before','wear') {
    python $cli mesh preview --session p1-check --file $graph --graph-node $node --mode convex --path ".\tools\out\p1\$node.png"
    python $cli mesh sample-surface --session p1-check --file $graph --graph-node $node --points '[[0,0.69],[0.72,0]]'
}
python $cli mesh preview --session p1-check --file $graph --graph-node wear --mode quality --path .\tools\out\p1\quality.png
python $cli mesh diagnose --session p1-check --node /Bracket --group body --lod 1
```

#### 显式细分

`mesh_refine` 必填 `source`。按局部单位设置 `max_edge`，只切分超过该长度的选中边。默认值 0 表示不限制边长。`iterations` 默认 1，最多 6 轮，每轮重新选区。轮数限制或选区范围可能使部分长边保留。

| `selection` | 每轮选择规则 |
|---|---|
| `all`（默认） | 全部边，可配合 `max_edge` 按长度筛选 |
| `crease` | 两面转角绝对值达到 `angle_deg`（默认 30°）的棱，以及与其端点相连的边 |
| `boundary` | 与开放边界顶点相连的边 |
| `mask` | 至少一端的 `mask` 通道达到 `threshold`（默认 0.5）。支持 `axis`（默认）、`convex`、`concave`、`occlusion`，缺少通道即失败 |
| `bounds` | 三角形局部包围盒与 `bounds_min`、`bounds_max` 指定的盒子相交，保守选中三边 |

细分保持原三角面上的线性位置。选区交界处的邻面同步切分共享边，避免 T 形裂缝。材质槽随面继承，UV 接缝分别插值。满足共面及属性连续条件的矩形窄带可跨原对角线切分。每轮预检顶点和面数预算，超限、非流形、绕序错误或生成退化面时失败，整次操作不返回半成品。`mesh validate` 的 `refine.input/output` 为细分前后面数。

已有遮罩只插值，细分本身不会消除已有的插值误差。想限制平面的磨损范围时，先在棱角附近细分，再执行 `mesh_curvature_mask`。想增加遮蔽实际采样点时，在细分后执行 `mesh_occlusion_mask`。装配各档仍可使用 `simplify_ratio`，减面后可重新检查各档的几何质量。

#### 自适应重三角化与减面约束

`mesh_retriangulate` 保持三角形数量。若需要补点，先执行 `mesh_refine`。每轮优先翻转共面凸四边形中改善幅度大的对角线，再尝试沿切平面移动内部顶点。接受修改要求局部最小角不降低、低于目标的面数不增加，且这些角与目标之差的平方和下降。

| 字段 | 默认值 | 含义 |
| --- | --- | --- |
| `source` | 必填 | 三角网格，允许开放边界，要求绕序一致、无退化面且为流形 |
| `min_angle_deg` | 15 | 0.01～60°，低于这个角度才尝试修复，不能保证全部达标 |
| `max_displacement` | 0 | 顶点离本节点输入位置的最大距离，按局部单位计，所有轮次共用。0 表示只翻边 |
| `crease_deg` | 45 | 1～180°，达到该二面角时固定棱边端点 |
| `iterations` | 4 | 1～12 轮，没有可接受的改动时提前结束 |

固定开放边界、材质交界和法线、UV、遮罩接缝。翻边要求两条对角线在交点的属性插值相符。移动时属性跟随顶点，建议之后再计算曲率、遮蔽和投影 UV。位移上限只约束顶点，无法保证全局无自交。薄壳或间隙狭窄的零件请按需检查自交。

```powershell
foreach ($node in 'refine','optimize') {
    python $cli mesh diagnose --session p1-check --file $graph --graph-node $node --min-angle-deg 10 --intersections
    python $cli mesh preview --session p1-check --file $graph --graph-node $node --mode quality --min-angle-deg 10 --path ".\tools\out\p1\${node}_quality.png"
}
```

在 `retriangulate` 里比较 `thin_before/after` 和 `min_angle_before/after`，结合 `edge_flips`、`moved_vertices` 和 `max_displacement` 看实际改动。诊断角度须与配方一致才可直接比较细长面数。

`mesh_simplify` 对新生成的三角形检查 `min_angle_deg`（默认 5°，范围 0～60°）和 `max_edge`（局部单位，默认 0），各项填 0 可单独关闭。超限的旧面仅能以相同顶点和绕序保留。若候选不合格，锁定问题面附近的顶点，从原网格重试，必要时提高保留面数。仍无解时保留原材质槽。合并后若破坏原有流形或封闭性，保留该零件的输入网格。

读取 `simplify` 的 `input`、`target`、`output` 和 `error` 对比目标与实际结果。`quality_retries` 累计额外尝试次数，`retained_slots` 统计没有减少面数的材质槽。误差采用 meshoptimizer 的相对误差估计，与重三角化的局部位移上限分开控制。

#### 解读诊断

`mesh.diagnose` 为独立只读命令，接受 `mesh_graph`、`asset` 或 `node`，可加 `graph_node` 和假设参数 `params`。默认检查原始三角数据，`finalized:true` 检查最终拆点和焊接后的几何。装配用根节点加 `group` 与可选 `lod`，直接读取上次编译的分组局部几何。每个阶段独立编号，示例位置、长度和面积在该阶段的局部空间中给出。

- 请求成功后核对 `passed` 与 `complete`。`issues` 返回各项总数。`examples` 给出零起始面索引、顶点、材质槽、位置以及适用时的边和相邻面。默认每类最多 1 例，`detail:full` 每类最多 32 例，截断量见 `omitted_examples`。
- 按位置精确焊接后检查越界索引、重复面、退化面、非流形边、同向邻边与断开的顶点扇区。开放边允许存在，`require_closed:true` 可将它列为错误。非有限 UV 也是错误。报告另列 UV 接缝、材质交界、面积和闭合时的有符号体积。
- `min_angle_deg` 设定细长面警告阈值，默认 5°。`max_edge` 默认关闭长边警告。未引用顶点和零面积 UV 也属于提示。质量预览用红色表示错误、黄色表示提示、蓝色表示允许的开放边界、绿色表示其余可见面。退化面和遮挡面应结合数值报告定位。
- `intersections:true` 启用 BVH 候选对检查，检测穿插线段及共面面积重叠。共享边、单点接触和完全重复面不计入穿插数。完全重复面另计。超过 400 万候选对后返回 `complete:false` 和 `passed:false`。未启用时 `intersection_check` 为 `skipped`。这项检查受浮点精度限制，也会报告装配中有意相交的零件。

首版 Windows Debug 双后端实测，默认箱体四个渲染分组、六个盒代理，三档合计分别为 5,434、1,962、88 个三角形。八色堆场分离一件后原批次从 1,000 减到 999，碰撞代理实例总数保持 6,000。撤销、重做和重载后检查门前射线。

### 子装配、依赖与增量编译

[双门柜](../../tools/agent/examples/p1_double_bay.json) 演示一个父装配管理两份门和两份门锁。加载时把连续的 `define_prefab` 操作视为同一批定义，允许先写父配方再写子配方。网格和材质在这一批之前定义。同一批内重名报错，后续批次可按名称替换配方。相同定义重复提交不会改动资产版本。父子引用构成有向无环图，条件关闭的分支也必须能解析，不能隐藏循环。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
python $cli session start --name nested-check --app CharacterSample --config Debug --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'Session failed' }
try {
    python $cli scene batch --session nested-check --file .\tools\agent\examples\p1_double_bay.json --check-errors
    python $cli prefab dependents --session nested-check --kind mesh --asset grip
    '[{"op":"set_prefab_params","node":"/Cabinet","angles":{"left/door":-75}}]' | python $cli scene batch --session nested-check --file -
    python $cli prefab inspect --session nested-check --node /Cabinet --detail full
    '[{"op":"set_prefab_params","node":"/Cabinet","params":{"left_width":1.18}}]' | python $cli scene batch --session nested-check --file -
    python $cli prefab inspect --session nested-check --node /Cabinet
    python $cli logs --session nested-check --min-severity error
} finally {
    python $cli session stop nested-check
}
```

作者在每个零件上二选一填写 `mesh` 或 `prefab`。例如 `{"id":"left","prefab":"door_unit","params":{"width":{"$param":"left_width"}}}`。父级先求值，再在子级绑定局部参数，未传入的参数使用子配方默认值。子装配挂点支持位姿、重复、条件和铰链。材质、染色、网格偏移与碰撞放在叶子网格上。根配方决定整件 LOD 阈值和分段缩放，祖先与叶子的 `last_lod` 取最小值。

- 用 `left/door` 指定关节，用 `left/door.latch` 指定锚点，用 `unit#1/leaf/door` 指定重复装配中第二件的关节。零件 ID 不含斜杠、反斜杠、点号或井号。路径相对于写出引用的配方，父配方可以挂接到子装配内部锚点。随机采样按完整路径、种子和用途派生。
- 子装配展开到父装配的编译结果中。静态件按可动祖先和染色绑定合并，门锁会随门运动。场景中只有父装配保存参数、角度和实例状态。派生节点名可能含点号和分组后缀，外部控制应使用配方路径。
- `prefab dependents --kind mesh|material|prefab --asset <名称>` 返回直接和间接受影响的配方与场景根，包括未激活根。查询配方时包含它自身。依赖按定义保守追踪，包括尚未启用的条件零件。网格材质槽的命名引用也会入索引，叶子指定整体材质时由整体材质覆盖。删除仍被引用的网格或材质会失败。
- `prefab inspect --detail full` 从实例上次成功编译的结果读取依赖、锚点在根局部空间的位置、各组零件路径及编译统计。查询本身不重新编译。计数器与几何令牌仅在运行期用于诊断，重载或回滚后可重新分配。
- [编译器](../../source/engine/Scene/Procedural/ProceduralPrefabCompiler.cpp) 按路径、定义版本、输入和种子复用局部表达式结果，后续重新计算挂接、分组与包围球。对组缓存未命中的部分，按网格版本、参数与分段比例查找局部网格。每个场景最多保留 1,024 个局部网格条目，按约 32 MiB 数据预算淘汰。命名材质内容变化由渲染器更新材质绑定，保留原几何缓冲。
- 依赖索引在场景加载时从定义重建。无效的子配方、失效的锚点、超限或不合法的实例覆盖会导致场景批次回滚。当前同步编译，实例筛选仍遍历已放置的装配根。单次编辑仍会处理受影响根的变换与实例流。

| 双门柜连续操作 | 重新绑定的配方实例 | 新建渲染组几何 | 网格图求值次数 |
|---|---:|---:|---:|
| 左门打开 75° | 0 | 0 | 0 |
| 左门宽度改为 1.18 米 | 2 | 1 | 3 |
| 修改命名门漆材质 | 无装配编译 | 0 | 0 |
| 修改两扇门共享的把手网格 | 0 | 2 | 2 |
| 修改门锁子配方中的把手位置 | 2 | 2 | 0 |

数字来自 `test_nested` 的目标根，包含三个 LOD，门锁仅保留前两档。缓存冷启动、逐出和不同参数都会影响命中次数。

### 选档与阴影

装配编译后，`prefab inspect` 返回装配根局部坐标的 `lod_sphere`，前三项为球心，最后一项为半径。球体覆盖当前姿态各组、各档的包围盒。引擎将它变换到每组的局部空间，用于 GPU 逐实例剔除和选档。门扇转动时重新计算球体，顶点和索引仍可共享。CPU 单件路径沿用该球体。关闭 GPU Driven 后，多实例沿用每组整批选档的回退路径。

在装配根挂 `LODGroup` 可统一调整各组。根组件强制档优先于装配的 `forced_lod`。自动模式下，`lod_bias` 和 `r.GpuDriven.LodBias` 共同调整屏占比。设有两档及以上时，方向光阴影自动选用 LOD1 或更粗的档位。显式强制档同时作用于主视图和阴影。

`test_lod` 在原箱体上追加一个只在近景显示的独立装饰组。CPU 单件与 GPU 实例路径分别验证 0.303、0.297、0.101、0.099 四个屏占比，预期档位依次为 0、1、1、2。装饰组在后两档没有间接绘制参数，剔除时直接跳过。另在同一机位导出四张方向光深度图，验证强制三档各不相同，近景自动阴影与强制 LOD1 相同。

精确回读时，若 GPU 批次仅来自一个节点，`render node-status` 的 `visible_by_lod` 给出四档可见实例数。只在一档可见时 `active_lod` 为该档号，混合档位或全部不可见时为 `null`。多节点合批时使用 `render culling --detail full` 查整个批次，不能把批次计数分摊给节点。

### Release 固定机位测量

运行 `python -B tools/agent/tests/test_prefab_integration.py -v PrefabIntegrationTests.test_yard_cost`。将上述环境变量中的程序指向对应 Release 版 CharacterSample。每次启动一个无窗口进程，使用 1280×720、方向光阴影贴图、关闭 RTAO、同步读取 GPU 剔除结果。相机从 (6, −4, 4) 看向 (13, 26, 1)。单箱也使用显式实例流。每组预热 12 帧，清空 Profiler 后采集 60 帧，三次独立运行取各轮平均帧耗时的中位数。

| Windows 后端 | 单箱 | 1,000 箱单色 | 1,000 箱八色 |
|---|---:|---:|---:|
| DX11 | 0.798 ms | 1.319 ms | 1.311 ms |
| Vulkan | 6.742 ms | 6.749 ms | 6.754 ms |

这些值是本机引擎 Profiler 的帧起止计时，包含示例场景、后端等待与同步回读。没有隔离 GPU 执行时间，不能据此推断交互帧率或网页性能。Vulkan Release 关闭验证层，Debug 另行开启验证层回归。

两种配色都使用四个装配批次，全场景主视图共 14 条间接绘制指令。可见箱体在三档分别为 8、67、658 件。按各档索引数计算，箱体主视图从相同可见集合全用 LOD0 时的 3,983,122 个三角形降至 232,830 个，减少 94.15%。`geometry_buffer_bytes` 按几何令牌去重，统计所有档位顶点和索引的有效字节，本例为 456,240 字节。实例流、纹理、缓冲区对齐和驱动开销另计。完整显存及发布体积仍待测量。

## 1. 验收物件

用一个可开门的工业箱体贯穿迭代。改长度时箱壁、波纹数量、门框锚点与碰撞代理同时更新。改漆色时只更新外观。开门时铰链不漂移，门和把手一起转，箱体网格保持共享。最后把相同箱体铺成一片堆场，分别检查近景倒角、远景轮廓和独立操作一扇门的成本。

| 已有入口 | 延伸方式 |
|---|---|
| [MeshGraph](../../source/engine/Render/MeshGen/MeshGraph.cpp)、[MeshOps](../../source/engine/Render/MeshGen/MeshOps.h) | 保留 SDF、轮廓挤出与旋转路径。直接网格算子输出 RawTriangleMesh，复用材质槽、UV、FinalizeMesh 和预算检查。 |
| [ProceduralAssetLibrary](../../source/engine/Scene/Procedural/ProceduralAssetLibrary.h)、[Scene](../../source/engine/Scene/Scene.cpp) | 在 procedural_assets 中增加带版本的 prefabs，支持场景保存、撤销、复制和重载。现有单网格及材质文档继续读取。 |
| [Python 场景模板](../../tools/agent/scene_templates.py) | 负责关卡级摆放与批量调用。单件内部装配、校验和种子派生由 C++ 执行，编辑预览和发布共用。 |
| [动态渲染器](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp#L1238)、[LODGroup](../../source/engine/Scene/LODGroupComponent.h) | 程序化路径目前只追加一个 GpuLodLevel。借用扫描资产的多段上传布局和 M2 阈值选择。 |
| [碰撞组件](../../source/engine/Scene/ColliderComponent.h)、[PhysicsWorld](../../source/engine/Physics/PhysicsWorld.cpp) | 首批使用可验证的基础形状。当前场景同步以静态体为主，可动碰撞由 P4 增加显式模式。 |

## 2. 作者数据与运行时对象

建议资产定义只存参数声明、局部坐标、零件、锚点、碰撞与 LOD 规则。实例保存定义引用、种子、参数覆盖、稳定实例标识和持久交互状态。编译产物包含静态分组、可动根列表、网格范围、槽映射、节点局部包围盒及物理代理。渲染缓存与场景存档分离。

下例是两个零件的最小装配片段。外部引用 `panel` 和 `painted_steel` 分别由网格库和材质库提供。锚点使用父零件坐标，面板以中心为原点。门扇网格相对铰链右移半个门宽。

```json
{
  "schema_version": 1,
  "id": "cargo_box",
  "parameters": {
    "width": {"type": "float", "default": 2.4, "min": 1.6, "max": 3.2},
    "paint": {"type": "color_srgb", "default": "#A53E29"}
  },
  "parts": [
    {
      "id": "frame", "mesh": "panel", "params": {"width": {"$param": "width"}},
      "material": "painted_steel", "tint": {"$param": "paint"},
      "anchors": {"hinge": {"position": [{"mul": [-0.5, {"$param": "width"}]}, -0.1, 0]}}
    },
    {
      "id": "door", "attach": "frame.hinge", "mobility": "joint",
      "mesh": "panel", "params": {"width": {"$param": "width"}},
      "mesh_offset": [{"mul": [0.5, {"$param": "width"}]}, 0, 0],
      "material": "painted_steel", "tint": {"$param": "paint"},
      "joint": {"type": "hinge", "axis": [0, 0, 1], "limits_deg": [-105, 0]}
    }
  ],
  "lods": [{"level": 0, "screen_size": 1.0}, {"level": 1, "screen_size": 0.20, "segments_scale": 0.5}]
}
```

- 米制、Z 向上。作者角度用度，运行时统一换算。沿用引擎行向量约定，网格偏移作用在关节旋转前，锚点变换再接父世界矩阵。关节轴需可归一化。动态链拒绝剪切、镜像和非均匀缩放，静态件可将正缩放烘入顶点并修正法线。
- 参数支持有限数值、布尔、枚举、向量、颜色。表达式用带类型的 JSON 树表达加减乘除、限幅、比较、选择和种子采样。支持有界重复、条件零件、锚点引用。拒绝未知字段、除零、非有限值、递归引用和悬空父节点。子装配按有向无环图展开，先预估再分配。
- 随机序列由实例种子、稳定零件路径、重复项业务键和用途派生。外观采样与几何采样分流。插入无关零件、换 LOD 或更换遍历顺序不应使旧零件换色。禁止依赖进程内指针或标准库未固定的哈希结果。
- 编译器根据参数实际读取位置推导失效范围。尺寸影响网格、锚点、碰撞和包围盒，材质图变化影响 P2 产物，实例颜色只改实例流，驱动目标只改 P4 状态。参数跨域使用时取并集。几何键排除纯外观种子、世界变换和资产库全局修订号，记录实际依赖的内容版本。

## 3. 网格生产与几何质量

| 顺序 | 功能 | 实现约束与反例 |
|---|---|---|
| A | `mesh_beveled_box`、`mesh_beveled_cylinder`、`mesh_profile_extrude` | 按面、圆弧边、角片构造。零半径走简单路径，超过局部半厚度报错。轮廓复用已有三角化，拒绝自交与零面积。 |
| B | `mesh_sweep`、`mesh_loft`、`mesh_corrugate` | 平行移动标架，闭环分摊扭转。放样显式对应截面起点与绕向，处理重复点、反向切线、端盖和 UV 接缝。波纹保持两端接缝及固定安装区。 |
| C | `mesh_bend`、`mesh_taper`、`mesh_twist`、`mesh_noise_displace` | 局部轴、作用范围、强度和保护区。变形后重建法线、切线及 AABB，检查翻面、退化与端点偏差。 |
| D | 边缘、遮蔽、积灰输入和局部细化 | 已支持封闭流形的夹角选边倒角、凸凹曲率、局部遮蔽、自动减面、局部细分与按需质量诊断。积灰材质组合留给 P2。 |

输出 UV 以米为单位控制纹素密度，硬边与 UV 岛边界正确拆点。几何测试分别检查焊接后的拓扑和最终渲染顶点，避免把 UV 接缝当成破面。封闭基元要求每条焊接边恰有两个反向邻面。开放钣金件需声明允许的边界。

[AuroraMesh v1](../../source/engine/Resource/AuroraMesh.h) 固定 48 字节顶点。当前 P1 采用独立、可选的 CPU 遮罩数据，在 FinalizeMesh 拆点时传递来源。[P2 实施方案](p2-procedural-materials.md#4-p1-接口分层与标识)约定 P2.1 在合并前逐零件、逐 LOD 校验槽、UV、切线和遮罩可用性，P2.3 为有遮罩的程序化模型按需追加 4 字节 GPU 顶点属性。平铺或重叠 UV 仍可共享基础 PBR，独有的局部磨损随顶点传递。通用顶点、磁盘网格和 64 字节实例布局保持不变。

## 4. 装配、编辑与批处理

1. 解析完整依赖，在临时区解出零件树、局部坐标与稳定路径。作者可见的实体为实例根和指定可动根，静态细节保留源零件范围供诊断。渲染网格按最近可动祖先划分，门把手可随门合并。
2. 组内按材质绑定、透明/裁剪、双面、阴影、可见层、顶点布局、LOD 和可动祖先分组。禁止跨独立操作物件或空间分区合并。重复原型优先实例化，单件内部碎片合并。碰撞代理按语义单独生成，不从可见三角形临时反推。
3. 普通实例保留独立关节。大量远景封闭物件可显式选择静态批次。需要交互时，在同一事务中移出对应实例并创建独立装配，沿用实例标识、姿态、配色和碰撞。关闭且事件结束后才可放回。首版可以只交付普通实例与静态批次，自动切换独立验收。
4. 使用实例根的 PrefabInstance 组件保存来源与覆盖，派生节点带 owner 和 part_path。只持久化一份权威数据。序列化过滤派生节点，重建按路径恢复绑定，外部引用使用实例标识与路径。直接编辑派生节点应提示修改覆盖项或显式解除关联。复制根会分配新实例标识。
5. 场景加载现在先解析节点、再载入 procedural_assets。新增整库解析后的链接阶段。批量编辑先校验、构造候选和碰撞预算，再于安全帧边界切换，提交后按既有协议报告渲染失败。旧任务的结果必须核对实例代次，撤销及删除不能复活迟到的结果。

## 5. 多 LOD 与碰撞

每个可动根输出 1 到 4 档。优先减少分段、降低倒角细度、剔除装饰件，最后替换远景轮廓。段数缩放只作用于声明可调的算子，LOD0 保留原始值。可动根、锚点和碰撞不随显示档位消失。各级共用透视无关的槽名表，允许某级不引用某一槽。包围盒覆盖所有档位，关节运动单独更新 BVH。

将分档结果拼成连续顶点与索引范围，明确局部索引、baseVertex 与 firstIndex，只转换一次偏移。沿用 [CPU](../../source/engine/Render/Pipeline/SceneDynamicRenderer.cpp#L1493) 与 [GPU](../../dev/data/shader/dx11/gpu-cull.cs.hlsl#L174) 的屏占比规则。测试阈值可取 `[1, 0.30, 0.10, 0.035]`，等于阈值进入较粗档。强制档、偏置、主相机与阴影均验证。磁盘格式容纳 8 档，首期生产器限制为 4 档，越界明确报错。

通用简化可复用 [AssetIngest 的属性保留简化](../../source/tools/AssetIngest/GeometryProcessor.cpp#L295)。按槽保护 UV 缝、开口与关节连接边，达不到目标时报告实际比例，不自动使用破坏轮廓的降级。碰撞按装配提供盒、球、胶囊，凸包需验证现有加载路径，薄壁箱体按多盒组合，禁止整箱一个实心体封住入口。

## 6. 交付顺序和验收

| 切片 | 输出 | 验收 |
|---|---|---|
| P1.1 | 显式建模 A、B，CPU 图签名与预览 | 倒角箱、闭环管线、波纹板。验证单位、朝向、闭合、UV、切线与错误输入。 |
| P1.2 | 参数、锚点、分组、碰撞和事务 | 固定种子重载得到同一零件清单。改宽度后门缝与碰撞对齐。无效参数、循环引用或超预算整批无变化。 |
| P1.3 | 语义 LOD、共享原型、渲染与阴影 | 1 个箱体和 1,000 个同构静态实例分别测量。8 种漆色共享几何，同一材质实例批次不因颜色增加。强制各档并核对图像、三角形、剔除及阈值两侧。 |
| P1.4 | 变形、遮罩接口、可交互实例分离 | 只打开指定箱门，其余姿态不变。撤销、复制、重载后引用可解析。分离前后无双重绘制和双重碰撞。 |

首期沿用 [MeshEvalBudget](../../source/engine/Render/MeshGen/MeshGenTypes.h) 的单图限制。建议原型额外限制嵌套深度 8、展开后 4,096 件、所有 LOD 合计 100 万顶点，评估时用受检算术，统计唯一网格与实例开销。超限返回零件路径、消耗和限额，不静默截断。

已接入只读 `prefab.schema/validate/inspect/dependents`，可查分组、各级三角形、代理数量、关节、选档球、几何令牌、锚点和依赖。修改通过 `scene.batch` 的 `define_prefab/spawn_prefab/set_prefab_params/extract_prefab` 操作。沿用顶层 revision、readonly、撤销及失败阶段语义。复用 `render.culling`、`render.node_status` 与物理射线交叉检查。
