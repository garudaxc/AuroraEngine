# 组合模板与阵列搭景

用一份 [灯笼模板](../../../tools/agent/examples/lantern.json) 摆放多组物件，完整用例见 [月下庭院](../../../tools/agent/examples/moon_court.json)。Python SDK 在本机展开 JSON，一次提交标准 `scene.batch`。生成的每个物件都由普通场景节点构成，可以在 Inspector 中独立调整。修改模板文件只影响下次生成，节点数和绘制次数随实际场景变化。

## 1. 先离线检查，再提交一次

在仓库根目录运行。`scene expand` 不需要启动程序。省略 `--output` 可直接预览展开结果。

```powershell
$cli = '.\tools\agent\aurora_cli.py'
$out = New-Item -ItemType Directory -Force .\tools\out\court
$scene = '.\tools\agent\examples\moon_court.json'
python $cli scene expand --file $scene --output "$out\expanded.json"
if ($LASTEXITCODE -ne 0) { throw 'Check the template and operation index' }

python $cli session start --name court --app CharacterSample --renderer vulkan --headless
if ($LASTEXITCODE -ne 0) { throw 'CharacterSample launch failed' }
try {
    python $cli scene batch --session court --file $scene `
      --settle-frames 6 --capture "$out\court.png" --check-errors
    if ($LASTEXITCODE -ne 0) { throw 'Inspect the response before retrying' }
    python $cli scene save --session court --path "$out\court.scene.json"
    python $cli scene undo --session court
} finally {
    python $cli session stop court
}
```

- 预览检查生成参数、层级、引用重名、常用几何字段及展开大小。已有目标节点、可用组件和完整反射字段约束由引擎在提交时验证。
- 原文件和展开文件任选其一提交。`applied_count` 统计展开后的操作数，撤销一次即可撤销整批。完整 UTF-8 请求含协议字段，最多 4 MiB，超限时缩减阵列或简化模板。工具不会自动分批。
- 多人或多客户端编辑时传 `--expected-revision`，使用最近读取的顶层版本。若 `result.committed=true` 且 `ok=false`，编辑已经生效，请检查截图或日志阶段。详见[运行时指南](runtime-inspect-and-play.md)。

## 2. 定义和复用模板

把下面的文档保存为 UTF-8 JSON。`templates` 将模板名映射到内联对象或外部模板文件。外部路径以场景文档所在目录为基准，标准输入以当前工作目录为基准。示例创建三盏灯，并把中间一盏的发光球放大。

```json
{
  "templates": {
    "Lamp": {
      "parameters": {"glow": [1, 0.4, 0.12]},
      "root": {
        "name": "Lamp",
        "children": [
          {"name": "Post", "primitive": "cylinder", "size": [0.12, 0.12, 1], "position": [0, 0, 0.5]},
          {"name": "Bulb", "primitive": "sphere", "size": [0.32, 0.32, 0.32], "position": [0, 0, 1.1],
           "emissive": {"$param": "glow"}}
        ]
      }
    }
  },
  "ops": [
    {"op": "create_node", "name": "Bridge", "ref": "bridge"},
    {"op": "linear_array", "template": "Lamp", "name": "L", "parent": "$bridge", "ref": "lamps",
     "start": [-2, -3, 0], "step": [2, 0, 0], "count": 3,
     "parameters": {"glow": [0.2, 0.7, 1]},
     "overrides": {"Post": {"components": {"Model": {"roughness": 0.55}}}}},
    {"op": "set", "node": "$lamps_1/Bulb", "transform": {"scale": [1.5, 1.5, 1.5]}}
  ]
}
```

- `root` 及各级 `children` 都有 `name`。同级子节点名须唯一。可指定 `active`、`tags`、`flags`、`pivot`（`center` / `bottom` / `top`，原语节点自动按 `size.z / 2` 补偿 Z 偏移使 `position` 对齐底面或顶面）、`transform` 和 `components`。位置、旋转和缩放均相对于父节点，右手系 Z 轴朝上。`rotation_euler_deg` 用度，`rotation_quat` 顺序为 `[w,x,y,z]`，二选一。
- `primitive` 可选 `box`、`sphere`、`plane`、`cylinder`、`cone`。简写字段 `size`、`segments`、`base_color`、`emissive`、`roughness`、`metallic` 会写入 `components.Model`。节点也可组合其他组件。
- `parameters` 定义默认值，操作只需给出要改的键。`{"$param":"glow"}` 替换整个值并保留数组或数字类型。只做数据替换，不执行表达式。`overrides` 以相对路径（如 `Head/Bulb`）为键，`.` 表示根。按字段覆盖，数组整体替换。
- `parent` 接受原生节点路径、数字 ID 或此前定义的 `$ref`。阵列给 `name` 和 `ref` 加从 0 开始的后缀，如 `L_0` 和 `$lamps_0`。引用只在本批次内有效。后续命令改用 `/Bridge/L_0` 等完整路径。

### 普通节点也能使用程序化简写

`scene create`、`scene batch` 中的 `create_node`、模板节点以及 Python SDK 的 `scene_create_node` 和 `scene_batch` 都支持下表中的简写。离线展开后检查 `components.Model.source`、资产名和 `transform`。直接发送底层 RPC 时使用展开后的字段。`scene spawn` 用于基础原语。

| 本地字段 | 发送给引擎的字段 |
| --- | --- |
| `mesh` | `components.Model.procedural_asset`，同时设置 `source="procedural"` |
| `mesh_params` | `components.Model.procedural_params`，覆盖图中 `parameters` 的默认值 |
| `material` | `components.Model.procedural_material`，引用已注册的默认材质 |
| `material_overrides` | `components.Model.procedural_material_overrides`，按槽指定材质或引用 |
| `position`、`rotation_euler_deg`、`rotation_quat`、`scale` | 对应的 `transform` 字段，标量缩放展开为三轴 |

例如将下列文档放在 [nordic_slope.json](../../../tools/agent/examples/nordic_slope.json) 的同一目录。`scene expand` 先按文档目录解析相对路径，再依次发出 `define_material`、`define_mesh` 和创建操作。原文档一次提交即可注册网格、创建山坡和石块原型。`ref` 与 `parent` 的用法保持不变。

```json
{
  "materials": {"stone": {"textures": {"base_color": {"recipe": "rock", "resolution": 128}}}},
  "meshes": {"ridge": "nordic_slope.json"},
  "ops": [
    {"op": "create_node", "name": "Slope", "ref": "slope"},
    {"op": "create_node", "name": "Hill", "parent": "$slope", "mesh": "ridge",
     "mesh_params": {"gain": 1.3}, "position": [0, 5.5, -0.2]},
    {"op": "create_node", "name": "Rocks", "parent": "$slope", "primitive": "sphere",
     "size": [0.28, 0.22, 0.2], "material": "stone"}
  ]
}
```

- 顶层 `materials`、`meshes` 都接受内联对象或客户端文件。网格可以是裸图，也可以是带 `mesh_graph` 和 `materials` 的文档。`mesh` 必须引用一个名称或引擎可读的资产路径。已注册网格也可在批次中直接写 `{"op":"spawn_procedural","asset":"ridge","name":"Hill","ref":"hill","params":{"gain":1.3}}`，这里的字段是 `asset` 和 `params`。
- 单个节点的 `mesh` 与 `primitive` 互斥。不能同时提供 `position` 和 `transform.position`，也不能重复提供简写与对应的 Model 字段。`pivot` 的上下对齐需要给出原语尺寸。层级子树请放在模板的 `root.children`，或使用多个带 `parent` 的创建操作。
- 要让上例的石块贴合山坡，可在提交后执行 `python $cli mesh scatter-instances --session court --node /Slope/Hill --target-node /Slope/Rocks --count 32 --seed 7`。这是一次独立编辑，覆盖目标实例记录。用 `python $cli instance query --session court --node /Slope/Rocks --limit 5` 查看结果。详见[程序化建模、采样和预览](procedural-modeling.md)。

## 3. 摆放方式

所有生成操作均指定 `op` 和 `template`，可选 `name`、`ref`、`parent`、`group_name`（及 `group_tags`，自动包裹分组父节点）、`parameters`、`overrides`、`rotation_euler_deg`、`scale`。操作上的位置、欧拉角和缩放覆盖模板根的对应字段，缩放接受正标量或三个正数。下表中的点和步长均为三维数组。

多轮迭代时可在 `scene batch` 中使用原生条件批量操作：`set_where`（按 `where` 过滤器批量更新 `active`/`tags`/`transform`/`components`）和 `delete_where`（批量删除匹配非锁定节点），并用只读命令 `scene overlaps`（支持 `--min-penetration`、`--include-hierarchy`）检测 3D AABB 穿模与重叠厚度。

| `op` | 必填项 | 计算规则及可选项 |
| --- | --- | --- |
| `spawn_template` | 无附加必填项 | 单个物件，可给 `position` |
| `linear_array` | `count`、`step` | 从 `start` 逐个加步长，起点默认原点 |
| `grid_array` | `columns`、`rows`、`spacing:[dx,dy]` | 从 `start` 沿 X 排列后换到下一行，Z 固定 |
| `radial_array` | `count`、`radius` | 绕 `center` 的 Z 轴旋转，`start_angle_deg` 默认 0，`sweep_deg` 默认 360，终点不重复。`align:true` 让局部 +X 沿半径向外 |
| `mirror` | `position` | 同时生成原件及镜像。`axis` 为 `x`、`y` 或 `z`，`plane` 是该轴上的平面坐标，默认沿 `x=0` 镜像。反射子树布局和局部旋转，保留正缩放，非对称模型本身的顶点保持原样 |
| `scatter` | `count`、`min`、`max`、整数 `seed` | 在包围盒内均匀取点，可固定某个轴。`min_distance` 检查本组根节点间的三维距离。`yaw_range_deg:[下限,上限]` 和 `scale_range:[下限,上限]` 分别追加旋转和缩放倍率 |
| `path_array` | `count`、`points` | 至少两个点，相邻点不能重合。沿折线全长等间距，数量大于 1 时含首尾。`align:true` 追加沿线段 XY 方向的偏航 |

模板 `scatter` 用固定种子复现摆放结果。它在本机按包围盒取点，生成独立节点，不读取地表。若最小间距和密度使采样无法放下全部物件，展开会失败。可增大范围、减少数量或缩小间距，然后再试。该间距只约束生成点，不检测已有物体或几何碰撞。需要独立节点贴地时，先批量调用 `mesh sample-surface`，检查命中后再组装创建操作。

## 4. 从场景导出

对上面三盏灯的例子，在已提交且仍运行的会话中执行以下命令。

```powershell
python $cli scene export-template --session court --node /Bridge/L_0 --name Lamp --output .\tools\out\court\lamp.json
```

在同目录的新场景文档中引用该文件。

```json
{
  "templates": {"Lamp": "lamp.json"},
  "ops": [{"op": "spawn_template", "template": "Lamp", "name": "SingleLamp", "position": [2, -4, 0]}]
}
```

导出保留局部变换、子节点、标签、启用状态及可写组件数据，去掉运行时 ID、锁定标记、世界包围盒和只读统计。默认参数表为空，若要参数化可手动加入 `parameters` 和 `$param`。外部模型只保存引用，目标进程仍需能访问原资源和组件。

## 5. 复制已有子树

在已加载庭院的会话中，执行 `python $cli scene duplicate --session court --node /MoonCourt/Front_0 --name NewLamp` 可以复制整盏灯。默认放在原父节点下，保留局部变换。可用 `--parent` 指定新的父节点，或用 `--file` 为根节点提供 `transform`、`active`、`tags` 和已有组件的 `components` 覆盖。需要把移动和子节点修改一起撤销时，用以下批次。

```json
{
  "ops": [
    {"op": "duplicate_node", "node": "/MoonCourt/Front_0", "ref": "copy",
     "name": "NewBlueLamp", "transform": {"position": [3.5, -3.0, 0]}},
    {"op": "set", "node": "$copy/Lamp",
     "components": {"Model": {"emissive": [0.02, 0.48, 0.86]}}}
  ]
}
```

复制会产生新 ID。不能复制场景根，也不能把副本挂到源节点或其后代下。`$copy/Lamp` 沿子节点名逐级定位，缺失、同级重名、空段、`.` 或 `..` 会使整个批次回滚。旧批次中完整匹配的 `ref` 优先解析。模板内的 `overrides` 使用相对于模板根的路径，不能跨越模板边界。

## 6. Python 与回归

将 `tools/agent` 加入 Python 搜索路径。离线使用 [scene_templates.py](../../../tools/agent/scene_templates.py)，在线直接传场景文档路径给 `client.scene_batch_preview` 即可。

```python
from scene_templates import expand_scene

ops = expand_scene("tools/agent/examples/moon_court.json")
print(len(ops))
```

运行 `python -B tools/agent/tests/test_scene_templates.py -v` 验证展开、相对路径、覆盖、导出、阵列、散布与边界条件。运行 `python -B tools/agent/tests/test_procedural_mesh.py -v` 检查程序化简写与 CLI/SDK 请求。在线验证需另按[构建和测试指南](build-and-test.md)运行实景用例。
