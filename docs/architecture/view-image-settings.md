# 视图的 HDR 调色、景深与超采样

[SceneViewRequest](../../source/engine/Render/Pipeline/SceneFrame.h) 的 `image` 为每次提交单独指定 [ImageSettings](../../source/engine/Render/PostProcess/ImageSettings.h)。默认保留原有的线性 HDR、ACES 拟合和显示编码。曝光、Bloom 与 FXAA 继续读取场景的 `PostProcessComponent` 或请求的 `postOverride`。应用可按机位保存 `image`，引擎不在场景序列化时保存本帧请求。

## 使用示例

下例采用全视口输出。先按 2880×1620 绘制线性 HDR 和深度，再输出 1920×1080。人物距离相机 1.5 个场景单位时保持清晰，超过 2.0 开始虚化，到 2.5 达到最大半径。

```cpp
Aurora::SceneViewRequest view(1920, 1080);
view.image.renderScale = 1.5f;
view.image.farBlurStart = 2.0f;
view.image.farBlurEnd = 2.5f;
view.image.blurRadius = 6.0f;
view.image.contrast = -12.0f;
view.image.saturation = -3.0f;
view.image.vignette = 0.22f;
auto result = renderer.Render(scene, view);
```

| 设置 | 单位和范围 | 生效条件 |
|---|---|---|
| `renderScale` | 1 到 2，按每条边四舍五入 | 大于 1 时启用面积加权下采样，Forward+ 与预深度使用内部尺寸 |
| `nearBlurStart`、`nearBlurEnd` | 沿相机光轴的正向场景距离 | 从完全虚化到清晰，要求 0 ≤ 起点 < 终点 |
| `farBlurStart`、`farBlurEnd` | 同上 | 从清晰到完全虚化，要求 0 ≤ 起点 < 终点 |
| `blurRadius` | 0 到 16 个输出像素 | 0 关闭景深。两段都无效时也关闭。建议近段终点不超过远段起点 |
| `sampleDepth` | 默认关闭 | 为原分辨率、无景深视图保留可读深度。超采样或景深会自动启用 |
| `contrast`、`saturation` | −100 到 100，默认 0 | 对比度以线性 18% 灰为支点调整对数亮度，饱和度按与亮度的差值调整 |
| `gain` | RGB 分量范围 0 至 8，默认全 1 | 在色调映射前乘到场景线性颜色上。着色参数 `GradeGainDelta` 存储与 1 的差值，零初始化保留原色 |
| `lift` | RGB 分量范围 0 至 0.5，默认全 0 | 在色调映射后调节显示线性黑位，保持白点，再编码 sRGB |
| `vignette`、`vignetteSmoothness` | 强度 0 到 1，柔和度 0.01 到 1 | 强度 0 关闭暗角 |
| `aces` | 默认开启 | 关闭后按曝光加 Bloom 并调色，限制到 0 到 1 后编码 sRGB，可用于诊断高光 |

以上选项只作用于 Lit 模式的 HDR 视图。景深、超采样和 `sampleDepth` 要求完整视口，子视口请求将返回 `stage=image`。紧凑的离屏画面可直接创建同尺寸的输出目标。传入非默认参数时应更新着色器包，同时保留原有 `tonemap`、Bloom 和 FXAA 资源。

## 绘制顺序与限制

1. [HdrScene](../../source/engine/Render/PostProcess/HdrScene.cpp) 将天空、外部几何、通用模型、透明物件和粒子画进同一线性场景。需要可读深度时复用预深度或使用独立的 D32F。主颜色阶段写深度的物件都会参与，包括裁剪后的发片核心。关闭深度写入的半透明边缘沿用下方表面的深度。
2. [ImageResolve](../../dev/data/shader/dx11/image-resolve.ps.hlsl) 使用实际投影矩阵系数还原轴向距离，兼容透视和正交相机。先按像素覆盖面积计算清晰颜色，再用固定的 40 点圆盘对虚焦像素采样，排除焦内和焦平面另一侧的样本。此近似不会恢复被前景挡住的背景，也不会模拟真实光圈形状。切换机位时没有历史帧累积。
3. [Bloom](../../source/engine/Render/PostProcess/BloomPass.cpp) 从输出分辨率的线性颜色中提取亮部。[ToneMap](../../dev/data/shader/dx11/tonemap.ps.hlsl) 叠加曝光后的场景与 Bloom，再执行对比度、饱和度、暗角、可选 ACES 和 sRGB 编码。曝光以 EV 增益表示，0 代表不变，每增加 1 倍增亮度。原来的显示空间绘制和 FXAA 在后面执行，UI 保持输出尺寸。
4. 按内部像素数估算，RGBA16F 场景颜色每像素 8 字节，可读 D32F 每像素 4 字节。启用 `ImageResolve` 还需每输出像素 8 字节的中间目标。尺寸不变时复用已分配目标。总显存还包括 Bloom、FXAA、后端缓存和其他渲染资源。

## 验证

- 观察者收到的 `SceneFrameInfo.pipeline.image` 包含实际内部尺寸、景深区间、调色参数及深度可用性。用 `rhi export-target --attachment scene_depth` 读取同一请求的深度。导出 PNG 经过可视化拉伸，统计范围为原始设备深度。若没有预深度金字塔，只能导出场景深度。下一次渲染后旧请求失效。
- [SceneFrameTests](../../tests/SceneFrameTests.cpp) 覆盖默认值、无效范围、奇数尺寸与轨道相机序列化。[SceneRendererGpuTests](../../tests/SceneRendererGpuTests.cpp) 使用程序化红球和外部回调验证真实深度对颜色的影响、1.5 倍下采样、调色关闭恢复及过期读回。专用角色的发丝与睫毛仍需从同机位实帧核查。
