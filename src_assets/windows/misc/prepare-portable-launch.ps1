$ErrorActionPreference = 'Stop'
$configPath = ''
foreach ($argument in $args) {
    # Sunshine treats the last non-option, non-assignment argument before a command as the config path.
    if ($argument -in '--shortcut', '--shortcut-admin') { continue }
    if ($argument.StartsWith('--')) { break }
    if (!$argument.StartsWith('-') -and !$argument.Contains('=')) { $configPath = $argument }
}
& (Join-Path $PSScriptRoot 'migrate-remote-connect.ps1') -RecoverPortableDefaults -SunshineConfigPath $configPath
try {
    & (Join-Path $PSScriptRoot 'portable-autostart.ps1') -Action Refresh -InstallRoot (Split-Path -Parent $PSScriptRoot)
} catch {
    Write-Warning "Could not refresh the portable sign-in entry: $($_.Exception.Message)"
}
