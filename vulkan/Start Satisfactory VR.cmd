@echo off
setlocal DisableDelayedExpansion
set "PS7=%ProgramFiles%\PowerShell\7\pwsh.exe"
if not exist "%PS7%" (
    echo Install PowerShell 7 x64 for Windows, then try again.
    if /i not "%~1"=="/check" pause
    exit /b 1
)
set "STARTER=%~dp0vulkan-probe\Release\Start-UEVRSatisfactoryVR.ps1"
if not exist "%STARTER%" (
    echo Extract the whole uevr-vulkan-experimental ZIP before starting.
    if /i not "%~1"=="/check" pause
    exit /b 1
)
if /i "%~1"=="/check" (
    "%PS7%" -NoLogo -NoProfile -NonInteractive -File "%STARTER%" -CheckOnly
) else (
    "%PS7%" -NoLogo -NoProfile -File "%STARTER%"
)
set "RESULT=%ERRORLEVEL%"
if /i not "%~1"=="/check" pause
exit /b %RESULT%
