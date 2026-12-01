@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not "%~2"=="" goto :usage
if "%~1"=="" (
    call "%~dp0tools\build_windows.bat" Release
) else if /i "%~1"=="--publish-shaders" (
    call "%~dp0tools\build_windows.bat" Release publish
) else (
    goto :usage
)
exit /b %errorlevel%

:usage
echo Usage: build_fbxviewer.bat [--publish-shaders] 1>&2
exit /b 2
