# 渲染源码导航

看一帧如何绘制，从 [SceneRenderExtractor](Pipeline/SceneRenderExtractor.cpp) 提取视图开始，沿 [SceneFrame](Pipeline/SceneFrame.h) 查看输入，再看 [SceneRenderer](Pipeline/SceneRenderer.cpp) 如何调度通道，以及 [FrameComposer](Pipeline/FrameComposer.cpp) 如何合成输出。

## 按任务找代码

| 目录 | 职责与入口 |
| --- | --- |
| [RHI](RHI/) | [设备接口](RHI/Renderer.h)、缓冲区、渲染状态、光追接口、窗口与读回。后端实现在 [DX11](../DX11/)、[vulkan](../vulkan/) 和 [OpenGL](../OpenGL/) |
| [Pipeline](Pipeline/) | 提取视图、准备动态场景、调度渲染、合成帧和记录耗时 |
| [Common](Common/) | 多个通道共用的投影计算、全屏绘制和网格块 |
| [Textures](Textures/) | GPU 纹理缓存、托管纹理和异步块压缩 |
| [Visibility](Visibility/) | GPU 驱动的实例剔除和 Hi-Z 深度金字塔 |
| [Lighting](Lighting/) | 解析光、光照分簇、球谐、阴影、光追环境光遮蔽 |
| [Environment](Environment/) | 物理天空、大气、云、雾、棚拍环境和无限地面 |
| [Reflections](Reflections/) | 反射视图和颜色金字塔 |
| [PostProcess](PostProcess/) | HDR、泛光、对焦、画面设置和输出后处理 |
| [Characters](Characters/) | 骨骼蒙皮、皮肤散射查找表和毛发 |
| [Particles](Particles/) | 粒子模拟、场景粒子与分层粒子效果绘制 |
| [Terrain](Terrain/) | 地貌与水文生成、高度与权重、CDLOD 绘制 |
| [Ocean](Ocean/) | 海浪频谱、波形和海面绘制 |
| [MeshGen](MeshGen/) | 基本体、网格图、SDF、拓扑和网格处理 |
| [TextureGen](TextureGen/) | 纹理图、表面计划、烘焙和归档 |
| [Diagnostics](Diagnostics/) | 场景检查器、诊断数据、调试着色、Gizmo 和叠加层 |

## 新文件放在哪里

- 通道实现和专用辅助代码放在同一功能目录。多个领域实际共用的绘制工具放在 `Common/`。例如地形和海洋共用 [GridPatch.h](Common/GridPatch.h)。
- 场景组件保存在 [Scene](../Scene/)。配方、预制体和异步生成在 [Scene/Procedural](../Scene/Procedural/)，命令注册在 [Scene/Agent](../Scene/Agent/)。例如修改河道算法看 [TerrainHydrology.cpp](Terrain/TerrainHydrology.cpp)，修改地形查询看 [TerrainPhysicsAgent.cpp](../Scene/Agent/TerrainPhysicsAgent.cpp)。
- 以 `source/engine` 为包含根，例如 `#include "Render/Terrain/TerrainGenerator.h"`。使用与 Git 记录一致的路径大小写。
- Windows、Android、HarmonyOS 共用的渲染 `.cpp` 按目录登记到 [RenderSources.cmake](../../cmake/RenderSources.cmake)，由 [EngineCoreSources.cmake](../../cmake/EngineCoreSources.cmake) 引入。仅在特定目标编译的文件由目标自己登记，参见 [HairSample.cmake](../../cmake/HairSample.cmake) 和 [TextureGen.cmake](../../cmake/TextureGen.cmake)。
