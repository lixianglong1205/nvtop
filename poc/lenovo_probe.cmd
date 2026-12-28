@echo off
rem Read-only probe of Lenovo LENOVO_GAMEZONE_DATA WMI instances/methods.
rem Run from an Administrator Command Prompt:
rem   poc\lenovo_probe.cmd
setlocal
chcp 65001 >nul
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0lenovo_probe.ps1" %*
exit /b %ERRORLEVEL%
