@echo off
setlocal DisableDelayedExpansion
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
set "PATHEXT=.COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"

for %%I in ("%~dp0\..") do set "ROOT_DIR=%%~fI"
set "PROGRAM_FILES_ROOT=%ProgramW6432%"
if not defined PROGRAM_FILES_ROOT set "PROGRAM_FILES_ROOT=%ProgramFiles%"
set "EASYTIER_BUNDLED_BIN=%ROOT_DIR%\tools\foundation-easytier\easytier-core.exe"
set "EASYTIER_SYSTEM_BIN=%PROGRAM_FILES_ROOT%\foundation-easytier\easytier-core.exe"
set "FAILED=0"

rem Preserve rules with custom conditions and rules for other installations.
call :RemoveProgramRules "%ROOT_DIR%\sunshine.exe"
if errorlevel 1 set "FAILED=1"
call :RemoveProgramRules "%EASYTIER_BUNDLED_BIN%"
if errorlevel 1 set "FAILED=1"
call :RemoveProgramRules "%EASYTIER_SYSTEM_BIN%"
if errorlevel 1 set "FAILED=1"
exit /b %FAILED%

:RemoveProgramRules
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0firewall-rules.ps1" -Program "%~1" -Action remove
exit /b %ERRORLEVEL%
