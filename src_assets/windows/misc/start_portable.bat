@echo off
setlocal
set "PORTABLE_ROOT=%~dp0"
pushd "%PORTABLE_ROOT%." || exit /b 1
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%PORTABLE_ROOT%scripts\prepare-portable-launch.ps1" %*
if errorlevel 1 (
    popd
    if not defined SUNSHINE_PORTABLE_AUTOSTART pause
    exit /b 1
)
start "" /D "%PORTABLE_ROOT%." "%PORTABLE_ROOT%sunshine.exe" %*
set "PORTABLE_EXIT=%ERRORLEVEL%"
popd
exit /b %PORTABLE_EXIT%
