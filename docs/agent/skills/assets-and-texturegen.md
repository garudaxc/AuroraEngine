# Skill: 程序化纹理与 PBR 纹理路由预设

## 1. TextureGraph（JSON DAG 程序化纹理）

- 源码接口：`source/engine/Render/TextureGen/TextureGraph.h`
- 使用说明与配方：`dev/data/texturegen/README.md`
- 离线校验：无需 GPU 设备即可调用 `TextureGraph::Validate(tileable)` 检查节点与参数合法性。
- 验证测试：`TextureGraphCPU`（CTest `cpu` 标签）与 `TextureGenTest`。

## 2. PBR 纹理路由预设（FBXViewer）

- 在 PBR 材质模式下，可通过 `--texture-preset <path.json>` 或拖放 JSON 加载纹理路由预设。
- 通道表达式脚本（`source/sample/FBXViewer/TextureChannelScript.h`）为确定性、无副作用的字节码表达式 VM，支持 `+ - * /`、RGBA 分量选择以及 `rgb`、`clamp01`、`normalize`、`decodeNormal` 等内建函数，可输出 `baseColor`、`normal`、`metallic`、`roughness`、`opacity`、`emissive`、`ao`。
- 诊断：`FBXViewer --inspect <model.fbx> --output model.json` 可在不创建窗口/GPU 设备下导出 UV 集、切线覆盖率、材质槽与贴图回退原因。

## 3. 设计原则

- 纹理生成与材质通道计算优先沿用声明式 JSON 与受限微 DSL，不引入通用动态脚本语言，保持确定性与跨平台兼容。
