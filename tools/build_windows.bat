@echo off
setlocal EnableExtensions DisableDelayedExpansion
for %%I in ("%~dp0..") do set "GA_ROOT=%%~fI"
set "GA_CONFIG=%~1"
set "GA_BUILD_DIR=%GA_ROOT%\intermediate\windows\%GA_CONFIG%"
set "GA_RUNTIME_OPTION="
set "GA_OUTPUT_DIR="
set "GA_OUTPUT_FILES="

if /i "%GA_CONFIG%"=="Debug" (
    set "GA_TARGETS=SampleDX11 OpenGLTest ShaderSystemTest"
    set "GA_OUTPUT_DIR=%GA_ROOT%\Binaries"
    set "GA_OUTPUT_FILES=SampleDX11.exe OpenGLTest.exe ShaderSystemTest.exe"
) else if /i "%GA_CONFIG%"=="Release" (
    set "GA_RUNTIME_OPTION=-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL"
    if /i "%~2"=="verify" (
        set "GA_TARGETS=FBXViewerSwitchTest"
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

:build
rem Embed compiler debug records in objects so Ninja does not need the PDB server.
cmake -S "%GA_ROOT%\source" -B "%GA_BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%GA_CONFIG% -DUSE_DX11=ON -DUSE_VULKAN=OFF %GA_RUNTIME_OPTION% ^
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
