param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('Install', 'Remove', 'CleanupLegacy')]
    [string]$Action,
    [string]$InstallRoot,
    [string]$StartupDirectory = [Environment]::GetFolderPath('Startup')
)

$ErrorActionPreference = 'Stop'
$startupScript = Join-Path $StartupDirectory 'Sunshine_portable.vbs'
$legacyShortcut = Join-Path $StartupDirectory 'Sunshine_portable.lnk'

function Get-LegacyTarget {
    if (-not [IO.File]::Exists($legacyShortcut)) { return $null }
    $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($legacyShortcut)
    $target = $shortcut.TargetPath
    if ($shortcut.Description -ne 'Sunshine Portable' -or
        [IO.Path]::GetFileName($target) -ine 'start_sunshine.vbs') { return $null }
    return $target
}

if ($Action -eq 'CleanupLegacy') {
    $target = Get-LegacyTarget
    if ($target -and [IO.Path]::IsPathRooted($target) -and -not $target.StartsWith('\\')) {
        $drive = New-Object IO.DriveInfo([IO.Path]::GetPathRoot($target))
        if ($drive.IsReady -and -not [IO.File]::Exists($target) -and
            -not [IO.File]::Exists((Join-Path (Split-Path -Parent $target) 'sunshine.exe'))) {
            Remove-Item -LiteralPath $legacyShortcut -Force
        }
    }
    return
}

if (-not $InstallRoot) { throw 'InstallRoot is required.' }
$executable = [IO.Path]::GetFullPath((Join-Path $InstallRoot 'sunshine.exe'))
$escapedExecutable = $executable.Replace('"', '""')
$script = @'
' Sunshine portable autostart. This file is managed by Sunshine.
Option Explicit
Dim executable, files, shell
executable = "__SUNSHINE_EXECUTABLE__"
Set files = CreateObject("Scripting.FileSystemObject")
If Not files.FileExists(executable) Then
    On Error Resume Next
    Dim driveName
    driveName = files.GetDriveName(executable)
    If files.DriveExists(driveName) Then
        If files.GetDrive(driveName).IsReady Then files.DeleteFile WScript.ScriptFullName
    End If
    WScript.Quit
End If
Set shell = CreateObject("WScript.Shell")
On Error Resume Next
shell.CurrentDirectory = files.GetParentFolderName(executable)
shell.Run Chr(34) & executable & Chr(34), 0, False
'@
$script = $script.Replace('__SUNSHINE_EXECUTABLE__', $escapedExecutable)

if ($Action -eq 'Install') {
    if (-not [IO.File]::Exists($executable)) { throw 'Sunshine executable not found.' }
    [IO.File]::WriteAllText($startupScript, $script, [Text.Encoding]::Unicode)
    if (Get-LegacyTarget) { Remove-Item -LiteralPath $legacyShortcut -Force }
    return
}

if ([IO.File]::Exists($startupScript) -and [IO.File]::ReadAllText($startupScript) -ceq $script) {
    Remove-Item -LiteralPath $startupScript -Force
}
$target = Get-LegacyTarget
if ($target -and [string]::Equals($target, [IO.Path]::GetFullPath((Join-Path $InstallRoot 'start_sunshine.vbs')), [StringComparison]::OrdinalIgnoreCase)) {
    Remove-Item -LiteralPath $legacyShortcut -Force
}
