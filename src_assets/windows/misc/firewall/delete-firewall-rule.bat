@echo off
setlocal DisableDelayedExpansion
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
set "PATHEXT=.COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"

for %%I in ("%~dp0\..") do set "ROOT_DIR=%%~fI"
set "FAILED=0"

rem Preserve rules with custom conditions and rules for other installations.
rem Only the programs this installation installed are released here. Each one
rem is handed over in PROGRAM_BIN: as a call argument the path would be expanded
rem a second time, and a % in it would name another program.
set "PROGRAM_BIN=%ROOT_DIR%\sunshine.exe"
call :RemoveProgramRules
if errorlevel 1 set "FAILED=1"

set "PROGRAM_BIN=%ROOT_DIR%\tools\foundation-easytier\easytier-core.exe"
call :RemoveProgramRules
if errorlevel 1 set "FAILED=1"
exit /b %FAILED%

:RemoveProgramRules
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0firewall-rules.ps1" -Program "%PROGRAM_BIN%" -Action remove
exit /b %ERRORLEVEL%
