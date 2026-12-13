@echo off
rem ============================================================================
rem update-path.bat <add|remove>
rem
rem Adds or removes the Sunshine install directory and its `tools\` subdir to
rem the *machine* PATH (HKLM Session Manager Environment).
rem
rem Implementation note: previous pure-batch versions parsed PATH with delayed
rem expansion + `for` substring tricks. That is O(n^2) on PATH length and
rem brittle on PATHs containing `!`, `&` or unbalanced quotes — large machines
rem hit this and the Inno uninstaller appeared to hang. This version offloads
rem the parsing to PowerShell and reads/writes the registry directly via .NET
rem RegistryKey with DoNotExpandEnvironmentNames so existing `%VAR%` entries in
rem REG_EXPAND_SZ are preserved intact (no WM_SETTINGCHANGE broadcast — so no
rem 5-second SendMessageTimeout wait per top-level window).
rem ============================================================================
setlocal
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
set "PATHEXT=.COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"

if "%~1"=="" (
    echo Usage: %~nx0 [add^|remove]
    exit /b 1
)

set "SUNSHINE_PATH_ACTION=%~1"
for %%I in ("%~dp0\..") do set "SUNSHINE_PATH_ROOT=%%~fI"

"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference = 'Stop';" ^
  "$action  = $env:SUNSHINE_PATH_ACTION;" ^
  "$root    = $env:SUNSHINE_PATH_ROOT;" ^
  "$tools   = Join-Path $root 'tools';" ^
  "$regPath = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';" ^
  "$key     = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($regPath, $true);" ^
  "if ($null -eq $key) { throw 'Unable to open system environment registry key.' };" ^
  "try {" ^
  "  $cur = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames);" ^
  "  $trailingSep = $cur.EndsWith(';');" ^
  "  $parts = @(if ($cur -ne '') { $cur -split ';' });" ^
  "  if ($trailingSep -and $parts.Count -gt 0 -and $parts[-1] -eq '') { $parts = @(if ($parts.Count -gt 1) { $parts[0..($parts.Count - 2)] }) };" ^
  "  $targets = @($root, $tools);" ^
  "  switch ($action.ToLowerInvariant()) {" ^
  "    'add'    { $expanded = @($parts | ForEach-Object { [Environment]::ExpandEnvironmentVariables($_.Trim()) }); foreach ($t in $targets) { if (-not ($expanded -icontains $t)) { $parts += $t } } }" ^
  "    'remove' { $parts = @($parts | Where-Object { -not ($targets -icontains [Environment]::ExpandEnvironmentVariables($_.Trim())) }) }" ^
  "    default  { Write-Host ('Unknown action: ' + $action); exit 2 }" ^
  "  }" ^
  "  $new = ($parts -join ';');" ^
  "  if ($trailingSep -and $new -ne '') { $new += ';' };" ^
  "  if ($new -cne $cur) {" ^
  "    $key.SetValue('Path', $new, [Microsoft.Win32.RegistryValueKind]::ExpandString);" ^
  "    Write-Host 'PATH updated.';" ^
  "  } else {" ^
  "    Write-Host 'PATH unchanged.';" ^
  "  }" ^
  "} finally {" ^
  "  $key.Dispose();" ^
  "}"

exit /b %ERRORLEVEL%
