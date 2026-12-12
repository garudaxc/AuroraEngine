@echo off
if "%~1"=="" (
    call "%~dp0tools\build_windows.bat"
    exit /b
)
if /i "%~1"=="--debug" if "%~2"=="" (
    call "%~dp0tools\build_windows.bat" Debug
    exit /b
)
echo Usage: build_engine.bat [--debug] 1>&2
exit /b 2
