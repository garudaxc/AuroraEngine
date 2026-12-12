@echo off
setlocal EnableExtensions DisableDelayedExpansion
if "%~1"=="" (
    call "%~dp0tools\build_windows.bat" --menu viewer
    exit /b
)
set "GA_VIEWER_BACKEND="
set "GA_VIEWER_ACTION=viewer"
if /i "%~1"=="--vulkan" (
    set "GA_VIEWER_BACKEND=vulkan"
    shift
) else if /i "%~1"=="--dx11" (
    shift
)
if /i "%~1"=="--publish-shaders" (
    set "GA_VIEWER_ACTION=publish"
    shift
)
if not "%~1"=="" goto :usage
call "%~dp0tools\build_windows.bat" Release %GA_VIEWER_ACTION% %GA_VIEWER_BACKEND%
exit /b %errorlevel%

:usage
echo Usage: build_fbxviewer.bat [--dx11 ^| --vulkan] [--publish-shaders] 1>&2
exit /b 2
