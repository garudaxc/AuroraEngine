# Skill: 构建矩阵与测试运行

## 1. Windows 构建命令

使用仓库根目录的 `build.bat`（支持单后端解耦构建）：

```powershell
# 查看/选择所有模块：Engine, FBXViewer, ParticleViewer, CharacterSample, TextureGen, ShaderTools, Tests
.\build.bat -Modules "Engine,FBXViewer,CharacterSample,Tests" -Config Debug -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend Vulkan
.\build.bat -Modules "FBXViewer,CharacterSample" -Config Release -Backend DX11
```

## 2. 产物与缓存路径

| 后端 | 配置 | CMake/CTest 目录 | 发布目录前缀 |
| :--- | :--- | :--- | :--- |
| Vulkan | Debug | `intermediate\windows\Vulkan\Debug` | `Binaries\<模块>-vk-debug` |
| Vulkan | Release | `intermediate\windows\Vulkan\Release` | `Binaries\<模块>-vk-release` |
| DX11 | Debug | `intermediate\windows\Debug` | `Binaries\<模块>-dx11-debug` |
| DX11 | Release | `intermediate\windows\Release` | `Binaries\<模块>-dx11-release` |

## 3. 分层测试

若 `GaUnitTests` 报缺少 `bust_reference.glb`，可在仓库根目录用内置生成器补齐样例，再复跑 CPU 套件。已有本地资产时先检查目录，生成器会写入多份文件。

```powershell
if (!(Test-Path .\dev\data\sample\digitalhuman)) {
    python -B .\tools\generate_digital_human_test_asset.py
}
```

```powershell
# CPU 单元测试（不依赖 GPU 窗口）
ctest --test-dir intermediate\windows\Vulkan\Debug -L cpu --output-on-failure

# GPU 验证测试
ctest --test-dir intermediate\windows\Vulkan\Debug -L gpu --output-on-failure
```

### Windows Agent 验证

在仓库根目录用 Python 3.10+ 运行 [tools/agent/tests/](../../../tools/agent/tests/) 下的测试。未设置可执行文件时跳过需要真实应用的用例。指定路径后会新建 Headless 进程，运行边界测试和[夜间信标实景](runtime-inspect-and-play.md)，不会连接已有会话。

```powershell
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
$env:AURORA_AGENT_TEST_EXE = (Resolve-Path .\Binaries\Character-vk-debug\CharacterSample.exe).Path
$env:AURORA_AGENT_TEST_FBX = (Resolve-Path .\Binaries\FBX-vk-debug\FBXViewer.exe).Path
$env:AURORA_AGENT_TEST_RENDERER = 'vulkan'
python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
```

验证 DX11 时，将两条路径分别换成 `Character-dx11-release` 和 `FBX-dx11-release` 下的可执行文件，将 `AURORA_AGENT_TEST_RENDERER` 设为 `dx11` 后再运行。单独运行一个文件时，例如 `python -B tools/agent/tests/test_scene_templates.py -v`，无需设置 `PYTHONPATH`。

| 测试文件 | 验证内容 |
| --- | --- |
| [test_agent_sessions.py](../../../tools/agent/tests/test_agent_sessions.py) | 会话身份、附加与分离、传输重试和超时 |
| [test_scene_cli.py](../../../tools/agent/tests/test_scene_cli.py) | 批量编辑、截图、输入校验和失败恢复 |
| [test_scene_templates.py](../../../tools/agent/tests/test_scene_templates.py) | 模板展开、阵列、导出及 SDK 与 CLI 的一致性 |
| [test_windows_pipe.py](../../../tools/agent/tests/test_windows_pipe.py) | 4 MiB 和多 1 字节的请求、超限后重连、跨进程会话、分页、过期写入、原子回滚及退出 |
| [test_scene_diagnostics.py](../../../tools/agent/tests/test_scene_diagnostics.py) | 实景材质、灯光、视口、像素和坐标往返，导出、复制并重载月下庭院 |

`GaUnitTests` 另覆盖子树深拷贝、循环保护和相机数学边界。测试用的截图和场景存档写入临时目录，结束后删除。命名会话的日志保留在 `tools/out/agent_sessions/`。

继续运行[双应用试玩](fbxviewer-and-character-playthrough.md)。将其中的 `--suite playthrough` 换成 `--suite smoke` 可验证 FBXViewer 基础能力和只读权限。Vulkan 要求 `logs.query(min_severity="error")` 计数为 0，stdout 和 stderr 中无 `Validation Error`。遇到第三方 Vulkan 隐式层干扰时，保留原始错误，仅对测试进程隔离可疑层并对照复测，保留 Khronos 验证层。

若 Windows Debug 启动时同时报 `vkCreateSampler` 的 `compareEnable` 值非法和 `vkCreateRenderPass` 的 `flags` 非法，可检查是否启用了 `VK_LAYER_bandicam_helper`。仅当本机该层的 manifest 声明了下列禁用变量时，在同一 EXE 上进行对照。两次均应确认 `r.Vulkan.ValidationLayer` 为真，分别记录错误计数，避免把隔离后的结果误报为默认环境已通过。

```powershell
$previous = $env:VK_LAYER_bandicam_helper_DEBUG_1
try {
    $env:VK_LAYER_bandicam_helper_DEBUG_1 = '1'
    python -B -m unittest discover -s tools/agent/tests -p "test_*.py" -v
} finally {
    $env:VK_LAYER_bandicam_helper_DEBUG_1 = $previous
}
```

## 4. 常见坑点

- **发布文件被占用**：先用 `python .\tools\agent\aurora_cli.py session list` 检查是否有自己启动的测试会话仍使用目标 EXE，结束该会话后再发布。
- **MSVC `/W4`**：`ga_fbxviewer_core`、`FBXViewer`、`GaUnitTests` 开启 `/W4`，新增 C++ 代码须消除未用参数、有符号/无符号比较和窄化转换告警。
- **临时 `LNK1168`**：偶尔因系统实时扫描占用刚生成的 EXE，直接重跑增量构建即可。
