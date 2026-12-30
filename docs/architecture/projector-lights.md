# Forward+ 投射灯与局部阴影

[projectors.json](../../dev/data/sample/character/demos/projectors.json) 演示无方向光的三盏 Box 和两盏 Spot。普通 PBR、蒙皮角色和 DigitalHuman 从场景读取同一组 `Light`，通过 [view-lights.hlsli](../../dev/data/shader/dx11/view-lights.hlsli) 共享逐灯采样。材质各自计算散射或反射，每次只应用一次该灯的阴影可见度。

## 布光

- `light_type = box` 从节点原点沿世界前方向发射平行光。节点旋转决定宽、高轴及滚转。用米设置全宽 `box_width`、全高 `box_height`、射程 `range`。箱内辐亮度恒定，边界为硬裁剪。正交阴影会在箱内按投影物包围盒缩小覆盖范围。CPU 视锥与 GPU 簇测试都用箱中心与半对角线做保守剔除。
- `light_type = spot` 使用透视阴影。内外锥角 `inner_cone_deg` 和 `outer_cone_deg` 为轴线到边缘的半角，单位为度。灯光按距离平方的倒数衰减，并在射程与外锥边缘渐隐。输入全角时需先除以二。
- `direction_to_light` 指向光源，和发射方向相反。设置方向会重建朝向。需要任意滚转时直接设置节点旋转。
- `Light.light_mask & Model.light_mask` 非零时该模型接收直射光。投影物单独使用 `Light.shadow_mask & Model.shadow_mask`，并要求 `Light.cast_shadows` 和 `Model.cast_shadow` 都开启。`Model.receive_shadow` 控制接收阴影。所有层掩码均为 16 位，默认 65535。例如受光层 289 匹配 1、32 和 256。

## 视图与资源

启用全视口 HDR 和 `PostProcess.forward_plus.enabled`，将 `shadow_mode` 设为 `shadowmap`，再设置 `local_shadow_size`。默认 0 关闭，非零时每个灯的阴影分辨率限制在 64 至 2048 像素。使用自定义环境的宿主需显式开启 `RendererConfig::customEnvironmentForwardPlus`。

局部 D32 图集按选灯顺序最多分配九格，受设备纹理尺寸上限约束。符合条件的 Box 和 Spot 共享这份预算。普通静态模型、常规实例、蒙皮角色与外部人像可投影。独立投影层或局部阴影所需的实例投影物走常规实例通道。CDLOD 地形保留方向阴影，点光源不分配图集。透明发片投影使用单独的裁剪阈值和覆盖贴图红通道。

[ClusteredLighting.cpp](../../source/engine/Render/Lighting/ClusteredLighting.cpp) 按视图选灯并上传灯表。标准配置容纳 256 盏局部灯，低档为 64 盏。方向光另有四槽。兼容路径下所有灯合计最多四槽，局部图集关闭。HLSL 的 b9 保存兼容灯组，b10 保存簇和受光参数，t12、t13 为灯表和簇掩码，t5 为局部图集。更改布局后需一起重编宿主和着色包。

## 验证

在包含 CharacterSample 和 Tests 的 DX11 Debug 构建上运行

```powershell
ctest --test-dir intermediate/windows/Debug -R "ClusteredLightingTests|SceneRendererGpuTests" --output-on-failure
python -B tools/agent/aurora_cli.py verify --suite demo --scenario projectors --renderer dx11 --character-sample Binaries/Character-dx11-debug/CharacterSample.exe --out-dir tools/out/dx11-projectors
```

Vulkan 使用对应构建配置的 `intermediate/windows/Vulkan/<Config>`、`Binaries/Character-vk-<config>` 和 `--renderer vulkan`。该专项依次捕获五灯、关闭第五灯、禁用 Forward+ 和恢复后的画面，比较两球红通道变化与恢复一致性。`render lights --detail full` 中的 `forward_plus` 显示活跃状态、回退原因、局部灯数、被截断数、阴影格数量与尺寸。逐灯记录中 `shadow_status = local_atlas` 表示本帧分配了阴影格，像素是否受影响仍取决于姿态、遮挡与层匹配。
