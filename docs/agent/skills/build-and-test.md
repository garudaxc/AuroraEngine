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

```powershell
# CPU 单元测试（不依赖 GPU 窗口）
ctest --test-dir intermediate\windows\Vulkan\Debug -L cpu --output-on-failure

# GPU 验证测试
ctest --test-dir intermediate\windows\Vulkan\Debug -L gpu --output-on-failure
```

## 4. 常见坑点

- **PowerShell 脚本策略**：运行 `.ps1` 回归脚本时使用 `powershell -ExecutionPolicy Bypass -File .\tools\fbx_viewer_ipc.ps1 ...`。
- **MSVC `/W4`**：`ga_fbxviewer_core`、`FBXViewer`、`GaUnitTests` 开启 `/W4`，新增 C++ 代码须消除未用参数、有符号/无符号比较和窄化转换告警。
- **临时 `LNK1168`**：偶尔因系统实时扫描占用刚生成的 EXE，直接重跑增量构建即可。
