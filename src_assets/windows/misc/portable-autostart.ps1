param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('Install', 'Refresh', 'Remove', 'CleanupLegacy')]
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

function Test-MissingFile([string]$Path) {
    try {
        [void][IO.File]::GetAttributes($Path)
        return $false
    } catch [IO.FileNotFoundException] {
        return $true
    } catch [IO.DirectoryNotFoundException] {
        return $true
    } catch {
        return $false
    }
}

if ($Action -eq 'CleanupLegacy') {
    $target = Get-LegacyTarget
    if ($target -and [IO.Path]::IsPathRooted($target) -and -not $target.StartsWith('\\')) {
        $drive = New-Object IO.DriveInfo([IO.Path]::GetPathRoot($target))
        if ($drive.DriveType -in 'Fixed', 'Removable' -and $drive.IsReady -and
            (Test-MissingFile $target) -and (Test-MissingFile (Join-Path (Split-Path -Parent $target) 'sunshine.exe'))) {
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
    Dim drive
    Set drive = files.GetDrive(files.GetDriveName(executable))
    If Err.Number = 0 Then
        If (drive.DriveType = 1 Or drive.DriveType = 2) And drive.IsReady Then
            If ConfirmMissing(executable, False) Then files.DeleteFile WScript.ScriptFullName
        End If
    End If
    WScript.Quit
End If
Set shell = CreateObject("WScript.Shell")
On Error Resume Next
shell.CurrentDirectory = files.GetParentFolderName(executable)
Dim launcher
launcher = files.BuildPath(shell.CurrentDirectory, "start_portable.bat")
If files.FileExists(launcher) Then
    shell.Environment("Process")("SUNSHINE_PORTABLE_AUTOSTART") = "1"
    shell.Run Chr(34) & launcher & Chr(34), 0, False
End If

' FileExists also returns False on access errors. Only a completed directory
' listing can confirm absence. Walk up if the portable folder itself is gone.
Function ConfirmMissing(path, isFolder)
    On Error Resume Next
    Dim parentPath, parent, entries, entry
    ConfirmMissing = False
    parentPath = files.GetParentFolderName(path)
    If parentPath = "" Or parentPath = path Then Exit Function
    Set parent = files.GetFolder(parentPath)
    If Err.Number <> 0 Then
        If Err.Number = 76 Then ConfirmMissing = ConfirmMissing(parentPath, True)
        Exit Function
    End If
    If isFolder Then
        Set entries = parent.SubFolders
    Else
        Set entries = parent.Files
    End If
    If Err.Number <> 0 Then Exit Function
    For Each entry In entries
        If StrComp(entry.Name, files.GetFileName(path), vbTextCompare) = 0 Then Exit Function
        If Err.Number <> 0 Then Exit Function
    Next
    ConfirmMissing = (Err.Number = 0)
End Function
'@
$script = $script.Replace('__SUNSHINE_EXECUTABLE__', $escapedExecutable)

if ($Action -eq 'Install') {
    if (-not [IO.File]::Exists($executable)) { throw 'Sunshine executable not found.' }
    [IO.File]::WriteAllText($startupScript, $script, [Text.Encoding]::Unicode)
    if (Get-LegacyTarget) { Remove-Item -LiteralPath $legacyShortcut -Force }
    return
}

if ([IO.File]::Exists($startupScript)) {
    $lines = [IO.File]::ReadAllLines($startupScript)
    if ($lines.Count -gt 0 -and $lines[0] -ceq "' Sunshine portable autostart. This file is managed by Sunshine.") {
        foreach ($line in $lines) {
            if ($line -cmatch '^executable = "([^"]+)"$') {
                if ([string]::Equals([IO.Path]::GetFullPath($Matches[1]), $executable, [StringComparison]::OrdinalIgnoreCase)) {
                    if ($Action -eq 'Refresh') {
                        if ($lines -cnotcontains 'launcher = files.BuildPath(shell.CurrentDirectory, "start_portable.bat")') {
                            [IO.File]::WriteAllText($startupScript, $script, [Text.Encoding]::Unicode)
                        }
                    } else {
                        Remove-Item -LiteralPath $startupScript -Force
                    }
                }
                break
            }
        }
    }
}
if ($Action -eq 'Refresh') { return }
$target = Get-LegacyTarget
if ($target -and [string]::Equals($target, [IO.Path]::GetFullPath((Join-Path $InstallRoot 'start_sunshine.vbs')), [StringComparison]::OrdinalIgnoreCase)) {
    Remove-Item -LiteralPath $legacyShortcut -Force
}
