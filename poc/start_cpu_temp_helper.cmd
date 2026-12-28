@echo off
rem Optional manual launcher for the PawnIO CPU temperature helper.
rem Normally the installed nvtop starts the helper by itself when it runs in WSL.
rem This asks for administrator rights once (UAC) and keeps writing
rem "<unix_time> <temperature>" to C:\ProgramData\nvtop\cpu_temp.txt.
setlocal
set "ROOT=%~dp0"
set "EXE=%ROOT%cpu_temp_pawnio.exe"
set "SETUP=%ROOT%vendor\PawnIO_setup.exe"
set "OUTDIR=C:\ProgramData\nvtop"
set "OUT=%OUTDIR%\cpu_temp.txt"

if not exist "%EXE%" (
  echo Missing "%EXE%".
  echo Run build_pawnio.cmd first to compile it.
  exit /b 1
)
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

net session >nul 2>&1
if errorlevel 1 (
  echo Requesting administrator rights...
  powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs -WindowStyle Minimized"
  exit /b 0
)

start "nvtop CPU temp helper" /min "%EXE%" 1000 0 --out "%OUT%" --setup "%SETUP%"
exit /b 0
