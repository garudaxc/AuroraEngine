@echo off
call "%~dp0tools\build_windows.bat" Debug
exit /b %errorlevel%
