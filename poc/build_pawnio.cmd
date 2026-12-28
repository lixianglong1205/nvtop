@echo off
rem Build cpu_temp_pawnio.exe with the .NET Framework C# compiler shipped with Windows.
setlocal
set "ROOT=%~dp0"
set "CSC=%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%CSC%" set "CSC=%SystemRoot%\Microsoft.NET\Framework\v4.0.30319\csc.exe"
if not exist "%CSC%" (
  echo csc.exe not found - .NET Framework 4.x is required.
  exit /b 1
)

"%CSC%" /nologo /optimize+ /platform:x64 /target:exe ^
  /out:"%ROOT%cpu_temp_pawnio.exe" ^
  /resource:"%ROOT%pawnio-modules\AMDFamily17.bin",AMDFamily17.bin ^
  "%ROOT%cpu_temp_pawnio.cs"
if errorlevel 1 exit /b 1

echo Built: %ROOT%cpu_temp_pawnio.exe
exit /b 0
