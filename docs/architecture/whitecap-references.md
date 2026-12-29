# 白冠与残沫的观测和源码参考

[Paget 等（2015），引言](https://agupubs.onlinelibrary.wiley.com/doi/10.1002/2014JC010328)区分了两个可见阶段。正在破碎的白冠（Stage A）亮而集中，随浪峰前进。残沫（Stage B）更薄、更暗，留在浪后并扩散到较大的区域。两者的面积比例随海况变化。渲染时要能看出浪峰移走后留下的泡沫如何逐渐断开。

## 公开实现

| 问题 | 源码与做法 |
| --- | --- |
| 哪里会破碎 | Blender 的 [Ocean](https://github.com/blender/blender/blob/main/source/blender/blenkernel/intern/ocean.cc#L101-L182) 取水平形变矩阵较小的特征值 `Jminus`，再映射到泡沫强度。Crest 的 [UpdateFoam](https://github.com/wave-harmonic/crest/blob/master/crest/Assets/Crest/Crest/Shaders/Resources/UpdateFoam.compute#L42-L95) 用水平形变的行列式判断挤压。前者看受压最强的方向，后者看面积变化，阈值不能直接互用。 |
| 怎么留下拖尾 | Water Everywhere 的[模拟](https://github.com/ICY0U/water-everywhere/blob/main/shaders/foam_sim.gdshader#L178-L208)回溯漂移位置，邻域扩散后分别衰减白冠和残沫，并由白冠补给残沫。[绘制](https://github.com/ICY0U/water-everywhere/blob/main/shaders/ocean.gdshader#L515-L570)用风向坐标拉长破口，风格偏卡通。 |
| 怎么让泡沫破碎 | open-water 的[程序纹理](https://github.com/Leonxlnx/open-water/blob/main/src/ocean/foam.js#L46-L76)包含扭曲的脊状噪声、细泡和胞元边网。[两阶段着色](https://github.com/Leonxlnx/open-water/blob/main/src/ocean/foam.js#L87-L159)用不同纹理阈值把局部密度转换为覆盖率。新白冠沿浪脊分段，中心密实，边缘破碎。残沫稀薄时，胞元中心露出海水，边线上还留着细丝。 |
| 怎么控制层次 | [Crest](https://github.com/wave-harmonic/crest/blob/master/crest/Assets/Crest/Crest/Shaders/OceanFoam.hlsl#L15-L137)用密度改变纹理阈值，另算水下气泡。[Unity HDRP](https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.high-definition/Runtime/Water/Shaders/FoamUtilities.hlsl#L6-L88)用大小两种尺度的距离场和噪声侵蚀轮廓，深层采样更模糊。这里的表层与深层描述空间位置，不能据此推断泡沫年龄。 |
| 远处怎样保持覆盖率 | Dupuy 与 Bruneton 的[论文](https://liris.cnrs.fr/Documents/Liris-5812.pdf)与[公开实现](https://github.com/jdupuy/whitecaps/blob/master/ocean.glsl#L311-L328)用过滤后的形变行列式矩估计像素内达到破碎条件的面积比例。坡度的二阶矩描述法线分布，无法直接代替行列式矩。 |

## 对 AuroraEngine 的设计建议

- **分开检查来源与外观。** 固定海况和机位推进时间，分别观察新生白冠、仅剩的残沫和最终覆盖率。重叠处优先显示新白冠，统计面积时只计一次。逆光镜头还需排除太阳高光。
- **让密度改变泡沫形状。** 可复用 `OceanDetail` 的 A 通道切断大块轮廓，用 B 通道保留细丝。两阶段共用随水面运动的采样坐标，随密度降低逐步露出底色，避免整块泡沫只变灰。
- **按像素能分辨的尺度简化。** 近处用像素导数柔化阈值，远处过渡到平均覆盖率。性能档可减少细节采样，保留浪后残沫的时序。用同一海况的贴浪与俯视镜头检查闪烁、成片消失和亮度突变。

实际算法、资源布局和调试入口见[写实外海](ocean.md)，验证结果见[白冠与残沫的同帧验证](whitecap-validation.md)。
