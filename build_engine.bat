@echo off
setlocal EnableExtensions
cd /d "%~dp0"

set "SRC_DIR=%~dp0source"
set "BUILD_DIR=%~dp0build"
set "CFG=Debug"
set "USE_DX11=ON"

rem For Vulkan: set VULKAN_SDK and add -DUSE_VULKAN=ON to the cmake lines below.
rem If you switch between Ninja and Visual Studio, delete the "build" folder first.

where ninja >nul 2>&1
if errorlevel 1 (
  echo.
  echo [错误] 未在 PATH 中找到 ninja.exe，无法继续配置。
  echo        请安装 Ninja 并将其所在目录加入系统 PATH，例如：
  echo        - https://github.com/ninja-build/ninja/releases
  echo        - 或使用包管理器安装后确保 ninja 可在命令行中直接运行。
  echo        若必须使用 Visual Studio 生成器，请自行执行 cmake，例如：
  echo        cmake -S "%SRC_DIR%" -B "%BUILD_DIR%" -G "Visual Studio 16 2019" -A x64 -DUSE_DX11=%USE_DX11%
  echo.
  exit /b 1
)

echo Configuring (Ninja): "%SRC_DIR%" -^> "%BUILD_DIR%"
cmake -S "%SRC_DIR%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%CFG% -DUSE_DX11=%USE_DX11%
if errorlevel 1 exit /b 1
echo.
echo Building...
cmake --build "%BUILD_DIR%" --parallel
if errorlevel 1 exit /b 1

echo.
echo Done.
exit /b 0
