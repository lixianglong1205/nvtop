@echo off
rem Real-time CPU temperature reader for CMD.
rem Usage (run from an Administrator Command Prompt for Lenovo WMI):
rem   poc\cpu_temp.cmd                  sampling every 1 s until Ctrl+C
rem   poc\cpu_temp.cmd 1 10             every 1 s, 10 samples
rem   poc\cpu_temp.cmd -Interval 2 -Count 5
setlocal
chcp 65001 >nul
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0cpu_temp.ps1" %*
exit /b %ERRORLEVEL%
