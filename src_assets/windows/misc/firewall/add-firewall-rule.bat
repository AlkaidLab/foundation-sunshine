@echo off
setlocal DisableDelayedExpansion
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
set "PATHEXT=.COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"

rem Get sunshine root directory
for %%I in ("%~dp0\..") do set "ROOT_DIR=%%~fI"

set "PROGRAM_BIN=%ROOT_DIR%\sunshine.exe"
rem Only the programs this installation installed. Sunshine runs no runtime
rem from Program Files, so a rule for one there is not added here.
set "EASYTIER_PROGRAM_BIN=%ROOT_DIR%\tools\foundation-easytier\easytier-core.exe"
set "RULE_NAME=Sunshine"

rem Each program is handed over in PROGRAM_BIN. As a call argument the path
rem would be expanded a second time, and a % in it would name another program.
set "FAILED=0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0firewall-rules.ps1" -Program "%PROGRAM_BIN%" -Action apply
if errorlevel 1 set "FAILED=1"

if exist "%EASYTIER_PROGRAM_BIN%" (
    set "PROGRAM_BIN=%EASYTIER_PROGRAM_BIN%"
    call :AddEasyTierRules
    if errorlevel 1 set "FAILED=1"
) else (
    echo EasyTier runtime not found. Skipping its firewall rule.
)

> "%~dp0result-firewall.txt" echo %FAILED%
exit /b %FAILED%

:AddEasyTierRules
rem Reuse only equivalent rules for this program. If inspection fails,
rem add rules so the firewall component does not leave the program blocked.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0firewall-rules.ps1" -Program "%PROGRAM_BIN%" -Action inspect
set "FOUND=%ERRORLEVEL%"
if not "%FOUND%"=="10" if not "%FOUND%"=="11" if not "%FOUND%"=="12" if not "%FOUND%"=="13" (
    echo WARNING: Could not inspect existing firewall rules; adding them again.
    set "FOUND=10"
)

set "RULE_FAILED=0"
if not "%FOUND%"=="11" if not "%FOUND%"=="13" (
    "%SystemRoot%\System32\netsh.exe" advfirewall firewall add rule name=%RULE_NAME% dir=in action=allow protocol=tcp program="%PROGRAM_BIN%" enable=yes
    if errorlevel 1 set "RULE_FAILED=1"
)
if not "%FOUND%"=="12" if not "%FOUND%"=="13" (
    "%SystemRoot%\System32\netsh.exe" advfirewall firewall add rule name=%RULE_NAME% dir=in action=allow protocol=udp program="%PROGRAM_BIN%" enable=yes
    if errorlevel 1 set "RULE_FAILED=1"
)
if "%RULE_FAILED%"=="0" (
    "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0firewall-rules.ps1" -Program "%PROGRAM_BIN%" -Action deduplicate
    if errorlevel 1 (
        echo WARNING: Could not remove duplicate firewall rules.
        set "RULE_FAILED=1"
    )
)
exit /b %RULE_FAILED%
