# Skill: RHI 帧诊断与中间 RenderTarget 排查

需要在 GPU 调试器中回放实际绘制时，参见 [Mobile Preview 与 RenderDoc](../../architecture/mobile-preview.md#renderdoc-抓帧)。Windows 会话可用 `--renderdoc` 启动，按 F12 或通过 `renderdoc capture` 排队生成 RDC。

## 1. 核心命令

先查[场景渲染诊断](scene-diagnostics.md)的 `render lights`、`render node-status`、`render material-status`、`render stats`，确认上次渲染的节点和通道。需要定位 Shader 输入、具体 Draw、像素数值或读取中间目标时，再执行下面的 RHI 命令。RHI 捕获会渲染新帧，比较时注意帧号和暂停状态。

| 命令 | 权限 | 用途 |
| :--- | :--- | :--- |
| `rhi.capture_frame` | ReadOnly | 按需抓取一帧结构化模型（Pass、DrawCall、Compute Dispatch、RT 资源读写关系）；默认 `summary` 省略 `works`/`resources` |
| `rhi.list_passes` | ReadOnly | 返回最近一次抓帧的 Pass 清单 |
| `rhi.inspect_work` | ReadOnly | 按 `work_index` 查询单次 Draw/Dispatch 详情 |
| `rhi.dump_pass_target` | ReadOnly | 指定 `pass_index` 与 `attachment`（`color\|depth`），自动把 HDR float / Depth 转为可视化 PNG 并返回像素统计 |
| `rhi.pick_pixel` | ReadOnly | 读取指定 Pass 目标像素 `(x, y)` 的原始 RGBA/Depth 浮点值 |

## 2. 标准排查流程（如“模型发黑/阴影消失/后处理异常”）

1. 先执行 `rhi.capture_frame(detail="summary")`，确认预期 Pass（如 `DirectionalShadow`、`HdrSky`、`HdrOpaque`、`BloomPrefilter`、`ToneMap`、`FxaaOutput`）存在且 `draw_count > 0`；
2. 若缺 Draw 或 Compute Dispatch，使用 `rhi.capture_frame(detail="full")` 或 `rhi.inspect_work(i)` 定位；
3. 对可疑 Pass 调用 `rhi.dump_pass_target(pass_index, "color"|"depth", out.png)` 查看 `non_black_ratio` 与可视化结果；
4. 用 `rhi.pick_pixel(pass_index, x, y)` 核查原始线性 HDR 值或深度值是否溢出/NaN；
5. 双后端比对可使用 `aurora_cli.py verify --suite cross-backend`。

## 3. 声明式资产校验与事务回滚

- `asset.validate`：离线静态校验 `scene_preset` 或 `texture_graph` JSON（无需 GPU）；
- `asset.patch`：默认 `dry_run: true` 预览 diff 并校验；传入 `dry_run: false` 写入磁盘并返回回滚 `token`；
- `asset.rollback`：传入 `token` 完整恢复修改前文件内容。
