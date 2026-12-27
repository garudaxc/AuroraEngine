@echo off
setlocal EnableExtensions DisableDelayedExpansion
for %%I in ("%~dp0..") do set "GA_ROOT=%%~fI"
if "%~1"=="" goto :menu
if /i "%~1"=="--menu" goto :menu
set "GA_CONFIG=%~1"
set "GA_BUILD_DIR=%GA_ROOT%\intermediate\windows\%GA_CONFIG%"
set "GA_RUNTIME_OPTION="
set "GA_OUTPUT_DIR="
set "GA_OUTPUT_FILES="
set "GA_USE_DX11=ON"
set "GA_USE_VULKAN=OFF"
set "GA_TEST_OPTION="
if /i "%~3"=="vulkan" (
    set "GA_USE_DX11=OFF"
    set "GA_USE_VULKAN=ON"
    set "GA_BUILD_DIR=%GA_ROOT%\intermediate\windows\Vulkan\%GA_CONFIG%"
)

if /i "%~2"=="sceneplayer" (
    if /i not "%GA_CONFIG%"=="Release" exit /b 2
    if /i "%~3"=="vulkan" (
        set "GA_BUILD_DIR=%GA_ROOT%\intermediate\windows\ScenePlayer\Vulkan"
    ) else if /i "%~3"=="dx11" (
        set "GA_BUILD_DIR=%GA_ROOT%\intermediate\windows\ScenePlayer\DX11"
    ) else exit /b 2
    set "GA_TARGETS=ScenePlayer"
    set "GA_TEST_OPTION=-DBUILD_TESTING=OFF -DGA_ENABLE_AGENT_RUNTIME=OFF"
    set "GA_RUNTIME_OPTION=-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL"
) else if /i "%~2"=="modules" (
    if /i not "%GA_CONFIG%"=="Debug" if /i not "%GA_CONFIG%"=="Release" exit /b 2
    if "%~4"=="" exit /b 2
    set "GA_TARGETS=%~4"
    set "GA_TEST_OPTION=-DBUILD_TESTING=ON"
    if /i "%GA_CONFIG%"=="Release" set "GA_RUNTIME_OPTION=-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL"
) else if /i "%GA_CONFIG%"=="Debug" (
    set "GA_TARGETS=engine"
) else if /i "%GA_CONFIG%"=="Release" (
    set "GA_RUNTIME_OPTION=-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL"
    if /i "%~2"=="verify" (
        set "GA_TARGETS=FBXViewerSwitchTest"
        set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Tests"
        set "GA_OUTPUT_FILES=FBXViewerSwitchTest.exe"
    ) else if /i "%~2"=="publish" (
        set "GA_TARGETS=FBXViewerPublish"
        set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Publish"
        set "GA_OUTPUT_FILES=FBXViewer.exe fbxviewer.shaderpack"
    ) else (
        set "GA_TARGETS=FBXViewer"
        set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Release"
        set "GA_OUTPUT_FILES=FBXViewer.exe"
    )
) else (
    exit /b 2
)
if "%GA_USE_VULKAN%"=="ON" if defined GA_OUTPUT_DIR (
    set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Vulkan\%GA_CONFIG%"
    if /i "%~2"=="verify" set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Vulkan\Tests"
    if /i "%~2"=="publish" (
        set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries\FBXViewer\Vulkan\Publish"
        set "GA_OUTPUT_FILES=FBXViewer.exe fbxviewer.vulkan.shaderpack"
    )
)

call :setup_msvc
if errorlevel 1 exit /b %errorlevel%

where cmake.exe >nul 2>&1 || (
    echo CMake was not found in PATH. 1>&2
    exit /b 1
)
where ninja.exe >nul 2>&1 || (
    echo Ninja was not found in PATH. 1>&2
    exit /b 1
)

rem CMake and Ninja must read the same bytes for localized MSVC include diagnostics.
set "VSLANG=1033"
set "GA_PREVIOUS_CODE_PAGE="
for /f "tokens=2 delims=:" %%I in ('chcp') do (
    for /f %%J in ("%%I") do set "GA_PREVIOUS_CODE_PAGE=%%J"
)
if not defined GA_PREVIOUS_CODE_PAGE exit /b 1
chcp 65001 >nul
if errorlevel 1 exit /b %errorlevel%
call :build
set "GA_BUILD_RESULT=%errorlevel%"
chcp %GA_PREVIOUS_CODE_PAGE% >nul
exit /b %GA_BUILD_RESULT%

:menu
echo(
echo GaEngine build
if /i not "%~2"=="viewer" echo   D  Engine ^(Debug^)
echo   V  FBXViewer ^(Release^)
echo   P  FBXViewer and shader pack ^(Release^)
echo   T  FBXViewer verification executable ^(Release^)
echo   Q  Quit
set "GA_MENU_KEYS=VPTQD"
if /i "%~2"=="viewer" set "GA_MENU_KEYS=VPTQ"
choice /n /c %GA_MENU_KEYS% /m "Target [%GA_MENU_KEYS%]: "
set "GA_MENU_INDEX=%errorlevel%"
if "%GA_MENU_INDEX%"=="0" exit /b 2
if %GA_MENU_INDEX% gtr 5 exit /b 2
if "%GA_MENU_INDEX%"=="4" exit /b 0
if "%GA_MENU_INDEX%"=="5" (
    call :menu_build Debug
    exit /b
)
set "GA_MENU_ACTION=viewer"
if "%GA_MENU_INDEX%"=="2" set "GA_MENU_ACTION=publish"
if "%GA_MENU_INDEX%"=="3" set "GA_MENU_ACTION=verify"
echo(
echo   D  DirectX 11
echo   V  Vulkan
echo   Q  Quit
choice /n /c DVQ /m "Default RHI [DVQ]: "
if errorlevel 4 exit /b 2
if errorlevel 3 exit /b 0
if errorlevel 2 (
    call :menu_build Release %GA_MENU_ACTION% vulkan
    exit /b
)
if errorlevel 1 (
    call :menu_build Release %GA_MENU_ACTION%
    exit /b
)
exit /b 2

:menu_build
call "%GA_ROOT%\tools\build_windows.bat" %*
set "GA_MENU_RESULT=%errorlevel%"
echo(
pause
exit /b %GA_MENU_RESULT%

:build
rem Embed compiler debug records in objects so Ninja does not need the PDB server.
cmake -S "%GA_ROOT%\source" -B "%GA_BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%GA_CONFIG% -DUSE_DX11=%GA_USE_DX11% -DUSE_VULKAN=%GA_USE_VULKAN% %GA_RUNTIME_OPTION% %GA_TEST_OPTION% ^
    "-DCMAKE_C_FLAGS_DEBUG=/Z7 /Ob0 /Od /RTC1" "-DCMAKE_CXX_FLAGS_DEBUG=/Z7 /Ob0 /Od /RTC1"
if errorlevel 1 exit /b %errorlevel%
cmake --build "%GA_BUILD_DIR%" --target %GA_TARGETS%
if errorlevel 1 exit /b %errorlevel%
if not defined GA_OUTPUT_DIR exit /b 0

cmake -E make_directory "%GA_OUTPUT_DIR%"
if errorlevel 1 exit /b %errorlevel%
for %%I in (%GA_OUTPUT_FILES%) do (
    cmake -E copy_if_different "%GA_BUILD_DIR%\%%I" "%GA_OUTPUT_DIR%\%%I"
    if errorlevel 1 exit /b 1
)
if "%GA_USE_VULKAN%"=="ON" (
    cmake -E copy_directory "%GA_BUILD_DIR%\fbxviewer.vulkan" "%GA_OUTPUT_DIR%\fbxviewer.vulkan"
    if errorlevel 1 exit /b 1
)
echo Build outputs: "%GA_OUTPUT_DIR%"
exit /b 0

:setup_msvc
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" (
    where cl.exe >nul 2>&1 && exit /b 0
)

set "GA_VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "GA_VSDEVCMD="
if exist "%GA_VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%GA_VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find Common7\Tools\VsDevCmd.bat`) do set "GA_VSDEVCMD=%%I"
)
if not defined GA_VSDEVCMD (
    echo Visual Studio C++ x64 tools were not found. Install the C++ desktop workload. 1>&2
    exit /b 1
)
call "%GA_VSDEVCMD%" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
where cl.exe >nul 2>&1
exit /b %errorlevel%
