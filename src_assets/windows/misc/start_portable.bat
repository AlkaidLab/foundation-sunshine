@echo off
setlocal
set "PORTABLE_ROOT=%~dp0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%PORTABLE_ROOT%scripts\migrate-remote-connect.ps1" -RecoverPortableDefaults
if errorlevel 1 (
    pause
    exit /b 1
)
start "" /D "%PORTABLE_ROOT%." "%PORTABLE_ROOT%sunshine.exe" %*
