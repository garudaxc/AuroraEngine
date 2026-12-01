@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\clean.ps1"
exit /b %errorlevel%
