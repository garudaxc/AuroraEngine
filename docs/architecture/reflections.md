# 单帧平面反射与屏幕空间反射

## 影棚

Windows 使用 `CharacterSample.exe --demo studio-reflections`，也可从角色场景组选择 Studio reflections。四个机位分别检查正面、低机位、画外灯板、金属展台。Windows 面板中的 Planar 和 Screen space 可独立开关。Android 的影棚触控栏可直接切换平面反射，切换支持撤销。在同一暂停帧检查角色脚底、暖色灯板和镀铬球，切换后无需等待历史帧收敛。

## 接入

场景和旧材质默认关闭。按[示例场景](../../dev/data/sample/character/demos/studio-reflections.json)给独立普通 PBR 模型添加接收标记。地板使用平面网格，或顶面位于指定高度的盒子。场景长度单位为米，Z 轴向上。

| 设置 | 含义 |
|---|---|
| `Model.planar_receiver` | 使用当前视图的共用水平反射面。接收模型不进入镜像捕获，侧壁和远离平面的部分渐变到环境镜面。 |
| `Model.ssr_receiver` | 桌面端允许使用本帧不透明表面追踪。同一模型的平面反射生效时跳过它的 SSR。 |
| `Model.reflection_visible` | 是否进入镜像视图。保留主视图可见性和投影资格。默认开启。 |
| `PostProcess.reflections.planar` | 动态开关平面捕获。关闭后跳过镜像提取、构簇、绘制和滤波。 |
| `PostProcess.reflections.ssr` | 动态开关桌面 SSR。移动端忽略此请求。 |
| `plane_height` | 水平镜面世界 Z，默认 0。相机在面内、下方或使用正交投影时跳过镜像。 |
| `scale` / `mobile_scale` | 捕获宽高相对于主视图的比例。桌面默认 0.5，移动默认 0.25。 |
| `filter_strength` | 粗糙滤波范围倍率，默认 1，设 0 可比较未滤波的倒影。 |
| `ssr_distance` / `ssr_thickness` | 屏幕射线最大长度与交点容差，默认 30 和 0.08。较大的厚度可能产生错误命中。 |

运行时通过场景协议修改 `/PostProcess`，例如 SDK 调用

```python
revision = client.scene_get_node("/PostProcess")["revision"]
client.scene_set("/PostProcess", components={"PostProcess": {
    "reflections": {"planar": False, "ssr": False}
}}, expected_revision=revision)
client.render_refresh()
state = client.render_stats(detail="full")["result"]["pipeline"]["reflections"]
```

检查 `planar`、`ssr`、`width`、`height`、`draws`、`fallback`。镜像绘制数只代表提交。开启 Profiler 后可用视图时间中的 `planar_gpu_ms` 和 `ssr_gpu_ms` 拆分捕获与屏幕追踪开销。地板材质采样仍计入主视图不透明绘制。关闭效果后可复用已分配的目标，重置渲染器会释放。

## 渲染顺序

1. 可见接收模型触发按需创建。镜像相机反射眼点与朝向，重建右手基并用斜近平面裁掉地板以下的物体。镜像视锥独立收集画外模型，复用网格、同帧蒙皮和有效的方向阴影，独立计算 Forward+ 光簇。镜像不递归，也不读取主屏幕的 AO 或阴影。
2. 镜像渲染到透明黑 RGBA16F 和 D32F。按命中距离、投影尺寸和感知粗糙度平方估计采样半径。颜色和覆盖率一起过滤，以剩余覆盖率补全现有环境。经一次 Fresnel 响应与原有直接光、漫反射及自发光合成，避免叠加已有镜面。
3. Windows DX11 和 Vulkan 需要 SSR 时，在完整不透明阶段后保存独立的线性颜色和最近深度金字塔。这个深度与遮挡剔除的最大深度金字塔用途不同。按深度相等补画指定接收面，使用其材质法线和粗糙度进行分层遍历。命中可信度随距离、边缘与步数衰减，缺失部分使用原环境。随后绘制海洋、透明、粒子和后处理。
4. Android 和 HarmonyOS 的着色包不收录 SSR 计算阶段。移动端不构建反射金字塔，不复制主视图颜色和深度。默认镜像宽高为主视图的四分之一，再对镜像做一次预滤，宽高各缩到约八分之一。接收面只读取一次镜像深度，混合一个清晰样本和四个预滤样本。关闭滤波会跳过预滤计算。计算不可用时使用原镜像做小范围滤波，并报告 `mobile_prefilter_unavailable`。Android CharacterSample 还对符合条件的纯色接收面省去材质贴图采样。HarmonyOS 的 FBXViewer 仅共用资源构建路径。

当前范围为全视口 HDR、一个水平面和非实例化的常规 PBR 接收模型。角色可被反射。顶点遮罩材质不作为接收面。地形、无限地面、GPU 实例批次、透明物和外部自绘回调不进入镜像。SSR 依赖主视图的第一层深度，不能恢复画外和被遮挡的几何。镜像视图使用单层深度近似粗糙波瓣，较强的起伏法线或多层遮挡会有误差。未引入硬件光追反射、时域历史或运动向量。

## 移动端取舍

反射面的像素着色仍按主视口尺寸计算。降低 `mobile_scale` 会节省镜像绘制和预滤时间，对大片地板的主视图着色开销帮助有限。Android 复用常规 PBR 的精简灯光和纯色材质变体，灯数或贴图条件改变时会切回相应的完整变体。需要控制整帧时间时可在场景加载或运行时直接关闭 `planar`，保留原材质环境光。样例为展示效果默认打开，没有自动按机型切换。

移动端测量时固定第一个机位和渲染分辨率，以开、关、关、开的顺序分别预热 12 帧、采集 60 帧。检查 GPU 时间戳有效率，分组报告场景 GPU 中位数和 P95，同时对照 `PlanarReflection`、`PlanarPrefilter` 和 `HdrOpaque`。镜像 pass 耗时只涵盖增量的一部分。

在 Windows 无窗口模式测 GPU 时间时，在测试进程设 `prof.Enabled=true` 和 `r.GpuDriven.ReadbackMode=async`，检查 `pipeline.exact_gpu_stats=false`。同步读取灯光簇等统计数据可能中断 Vulkan 时间戳区间。比较全关、仅平面、同时开启三组，并按逆序各复测一次。使用 `profiler.capture.read` 中状态为 `ready` 的 `scene_gpu_ms`，无效样本不计为零。

## 验收

```powershell
python -B tools/agent/aurora_cli.py verify --suite demo --renderer vulkan --character-sample Binaries/Character-vk-debug/CharacterSample.exe --scenario studio-reflections --out-dir tools/out/reflections/vk
python -B tools/agent/aurora_cli.py verify --suite demo --renderer dx11 --character-sample Binaries/Character-dx11-debug/CharacterSample.exe --scenario studio-reflections --out-dir tools/out/reflections/dx11
python -B tools/agent/aurora_cli.py verify --suite android-character --serial <serial> --scenario studio-reflections --out-dir tools/out/reflections/android
```

CPU 覆盖镜像投影、裁剪、反投影和调度权限。桌面 GPU 用 71×39 的非二次幂目标验证各级颜色及深度。实景专项比较独立来源的像素差异、滤波、关开恢复与场景切换。桌面另测移动的角色，移动端验证单独请求 SSR 与关闭所有反射得到相同画面。
