param([switch]$RepairPermissions)
$ErrorActionPreference = 'Stop'
$migration = Join-Path $PSScriptRoot '../../src_assets/windows/misc/migration/migrate-remote-connect.ps1'
$temp = [IO.Path]::GetTempPath()
$root = Join-Path $temp ('sunshine-et-migration-' + [guid]::NewGuid().ToString('N'))
$config = Join-Path $root 'Sunshine [upgrade test]\config'
$target = Join-Path $config 'remote_connect'
$names = @('remote-connect.json', 'remote-host-key.json', 'remote-devices.json',
           'remote-connect.toml', 'remote-credentials.json')

function Assert-Location([string]$Expected, [string]$Other) {
    foreach ($name in $names) {
        if ([IO.File]::ReadAllText((Join-Path $Expected $name)) -cne "fixture $name" -or
            (Test-Path -LiteralPath (Join-Path $Other $name))) {
            throw "Unexpected content or location for $name"
        }
    }
}

function Invoke-Migration { & $migration -ConfigDirectory $config -RepairPermissions:$RepairPermissions -RecoverPortableDefaults:$recoverPortable }

function Assert-StateAcl([string]$Path) {
    $acl = Get-Acl -LiteralPath $Path
    $rules = @($acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]))
    if (-not $acl.AreAccessRulesProtected -or $rules.Count -ne 3) { throw "Unexpected DACL at $Path" }
    $ownerRights = [Security.AccessControl.FileSystemRights]::FullControl
    if ($Path.EndsWith('.toml') -or $Path.EndsWith('remote-credentials.json')) {
        $ownerRights = [Security.AccessControl.FileSystemRights]::ReadPermissions
    }
    foreach ($sid in 'S-1-5-18', 'S-1-5-32-544', 'S-1-3-4') {
        $match = @($rules | Where-Object { $_.IdentityReference.Value -eq $sid })
        $rights = if ($sid -eq 'S-1-3-4') { $ownerRights } else { [Security.AccessControl.FileSystemRights]::FullControl }
        if ($match.Count -ne 1 -or $match[0].AccessControlType -ne 'Allow' -or $match[0].FileSystemRights -ne $rights) {
            throw "Unexpected permissions for $sid at $Path"
        }
    }
}

function Assert-MigrationFails {
    try { Invoke-Migration } catch { return }
    throw 'Expected migration to fail'
}

try {
    $portableConfig = Join-Path $root 'portable-user'
    [void][IO.Directory]::CreateDirectory($portableConfig)
    $customConf = Join-Path $portableConfig 'custom.conf'
    [IO.File]::WriteAllText($customConf, 'remote_connect_enabled = on')
    $portableSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    & $migration -ConfigDirectory $portableConfig -SunshineConfigPath $customConf -PortableUserSid $portableSid
    $portableJson = Join-Path $portableConfig 'remote_connect/remote-connect.json'
    $rules = @((Get-Acl -LiteralPath $portableJson).GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]))
    $userRule = @($rules | Where-Object { $_.IdentityReference.Value -eq $portableSid })
    if ($userRule.Count -ne 1 -or $userRule[0].AccessControlType -ne 'Allow' -or
        $userRule[0].FileSystemRights -ne [Security.AccessControl.FileSystemRights]::FullControl -or
        [IO.File]::ReadAllText($customConf) -ne '') { throw 'Portable user access or custom config migration failed' }
    [void][IO.Directory]::CreateDirectory($config)
    Invoke-Migration
    if (-not [IO.Directory]::Exists($target)) { throw 'Fresh setup did not create the state directory' }
    foreach ($name in $names) {
        [IO.File]::WriteAllText((Join-Path $config $name), "fixture $name")
    }
    [IO.File]::WriteAllText((Join-Path $config 'remote-unrelated.json'), 'keep')
    $conflict = Join-Path $target 'remote-devices.json'
    [IO.File]::WriteAllText($conflict, 'existing')
    Assert-MigrationFails
    if ($RepairPermissions) {
        foreach ($name in $names) { Assert-StateAcl (Join-Path $config $name) }
        Assert-StateAcl $conflict
    }
    if ([IO.File]::ReadAllText($conflict) -cne 'existing') { throw 'Overwrote existing device record' }
    [IO.File]::Delete($conflict)
    Assert-Location $config $target

    # The first files move before this sharing violation. Verify rollback.
    $lock = [IO.File]::OpenRead((Join-Path $config $names[-1]))
    try { Assert-MigrationFails } finally { $lock.Dispose() }
    Assert-Location $config $target

    # Resume an interrupted upgrade with one file already in its new location.
    [IO.File]::Move((Join-Path $config $names[0]), (Join-Path $target $names[0]))
    Invoke-Migration
    Assert-Location $target $config
    Invoke-Migration
    Assert-Location $target $config
    if ($RepairPermissions) {
        foreach ($name in $names) { Assert-StateAcl (Join-Path $target $name) }
    }
    if ([IO.File]::ReadAllText((Join-Path $config 'remote-unrelated.json')) -cne 'keep') {
        throw 'Changed unrelated file'
    }
    foreach ($switch in 'enabled','disabled','commented','implicit','fresh') {
        $config = Join-Path $root $switch
        [void][IO.Directory]::CreateDirectory($config)
        $conf = Join-Path $config 'sunshine.conf'
        $json = Join-Path $config 'remote_connect/remote-connect.json'
        $encoding = [Text.UTF8Encoding]::new($true)
        $other = "# unrelated`r`nsunshine_name = fixture`nlist = [`nremote_connect_enabled = no`n]`r`n"
        $legacy = "remote_connect_virtual_ip = 100.64.20.1`r`nremote_connect_network_name = demo`nremote_connect_network_secret = s=ecret # comment`nremote_connect_peer = udp://peer.example:11010`nremote_connect_profile = preview"
        if ($switch -in 'enabled','disabled') { $legacy = "remote_connect_enabled = $switch`n" + $legacy }
        if ($switch -eq 'commented') { $legacy = "remote_connect_enabled = on # comment`n" + $legacy }
        if ($switch -ne 'fresh') {
            [IO.File]::WriteAllText((Join-Path $config 'remote-host-key.json'),
                ('{"version":1,"private_key":"' + ('11' * 32) + '"}'))
            [IO.File]::WriteAllText((Join-Path $config 'remote-devices.json'), '{"version":1,"devices":[{"id":"phone"}]}')
        }
        [IO.File]::WriteAllText($conf, $other + $legacy, $encoding)
        Invoke-Migration
        $provider = ([IO.File]::ReadAllText($json) | ConvertFrom-Json).providers.easytier
        if ($provider.enabled -ne ($switch -in 'enabled','implicit') -or $provider.network_secret -cne 's=ecret ' -or
            $provider.virtual_ip -cne '100.64.20.1' -or $provider.network_name -cne 'demo' -or
            $provider.profile -cne 'preview' -or $provider.peer -cne 'udp://peer.example:11010') { throw 'Wrong legacy import' }
        $expected = [Convert]::ToBase64String([byte[]]($encoding.GetPreamble() + $encoding.GetBytes($other)))
        if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($conf)) -cne $expected) { throw 'Changed unrelated config bytes' }
        Assert-StateAcl $json
        $oldJson = [IO.File]::ReadAllText($json)
        [IO.File]::AppendAllText($conf, 'remote_connect_enabled = false')
        $lock = [IO.File]::OpenRead($conf)
        try { Assert-MigrationFails } finally { $lock.Dispose() }
        if (![IO.File]::ReadAllText($conf).Contains('remote_connect_enabled = false')) { throw 'Lost legacy source on failure' }
        Invoke-Migration
        if ([IO.File]::ReadAllText($json) -cne $oldJson) { throw 'Replaced existing settings on retry' }
    }
    $config = Join-Path $root 'existing-json'
    [void][IO.Directory]::CreateDirectory($config)
    $conf = Join-Path $config 'sunshine.conf'
    $legacy = 'remote_connect_peer = retained'
    [IO.File]::WriteAllText($conf, $legacy)
    $source = Join-Path $config 'remote-connect.json'
    $targetJson = Join-Path $config 'remote_connect/remote-connect.json'
    foreach ($key in 'version','providers','easytier','enabled','virtual_ip','network_name','network_secret','peer','profile') {
        $invalid = $oldJson.Replace(('"' + $key + '"'), ('"' + $key.ToUpperInvariant() + '"'))
        [IO.File]::WriteAllText($source, $invalid)
        Assert-MigrationFails
        if ([IO.File]::ReadAllText($conf) -cne $legacy -or [IO.File]::ReadAllText($source) -cne $invalid -or
            [IO.File]::Exists($targetJson)) { throw "Lost source on wrong-case $key" }
    }
    foreach ($invalid in @($oldJson.Replace('"', "'"), $oldJson.Replace('"version":', 'version:'),
        $oldJson.Insert(1, '/* comment */'), ($oldJson.TrimEnd().TrimEnd('}') + ',}'),
        $oldJson.Replace('s=ecret ', '\uD800'), $oldJson.Replace('s=ecret ', '\x31'))) {
        [IO.File]::WriteAllText($source, $invalid)
        Assert-MigrationFails
        if ([IO.File]::ReadAllText($conf) -cne $legacy -or [IO.File]::ReadAllText($source) -cne $invalid -or
            [IO.File]::Exists($targetJson)) { throw 'Lost source after accepting nonstandard JSON' }
    }
    $unicodeJson = $oldJson.Replace('s=ecret ', 'escaped\u0020\uD83D\uDE00')
    [IO.File]::WriteAllText($source, $unicodeJson)
    Invoke-Migration
    if ([IO.File]::ReadAllText($targetJson) -cne $unicodeJson -or [IO.File]::ReadAllText($conf) -ne '') { throw 'Rejected valid Unicode escapes' }
    [IO.File]::Delete($targetJson)
    [IO.File]::WriteAllText($conf, $legacy)
    $overrideJson = $oldJson.Replace('100.64.20.1', '100.64.20.2')
    [IO.File]::WriteAllText($source, $overrideJson)
    Invoke-Migration
    Invoke-Migration
    if ([IO.File]::Exists($source) -or [IO.File]::ReadAllText($targetJson) -cne $overrideJson -or
        [IO.File]::ReadAllText($conf) -cne $legacy) { throw 'Lost override-dependent settings on upgrade' }
    [IO.File]::WriteAllText($targetJson, $oldJson)
    Invoke-Migration
    if ([IO.File]::ReadAllText($conf) -ne '') { throw 'Cleanup failed after fixing the disk address' }
    $atLimit = $oldJson.PadRight(128KB)
    [IO.File]::WriteAllText($targetJson, $atLimit + ' ')
    [IO.File]::WriteAllText($conf, $legacy)
    Assert-MigrationFails
    if ([IO.File]::ReadAllText($conf) -cne $legacy) { throw 'Lost settings after oversized JSON' }
    [IO.File]::WriteAllText($targetJson, $atLimit)
    Invoke-Migration
    if ([IO.File]::ReadAllText($conf) -ne '' -or [IO.File]::ReadAllText($targetJson) -cne $atLimit) {
        throw 'Migration should accept the same 128 KiB limit as the host'
    }
    # Match the host's UTF-8 JSON serialization, including indentation and LF.
    $previousDefaults = @(
        '{', '  "providers": {', '    "easytier": {', '      "enabled": false,', '      "network_name": "",',
        '      "network_secret": "",', '      "peer": "",', '      "profile": "",', '      "virtual_ip": ""',
        '    }', '  },', '  "version": 1', '}', ''
    ) -join "`n"
    $defaults = @'
{
  "providers": {
    "easytier": {
      "custom_backup_peers": [],
      "custom_peer": "",
      "disabled_clients": [],
      "enabled": false,
      "network_name": "",
      "network_secret": "",
      "peer": "",
      "peer_names": {},
      "profile": "",
      "saved_peers": [],
      "virtual_ip": ""
    }
  },
  "version": 1
}
'@
    $defaults = $defaults.Replace("`r`n", "`n") + "`n"
    $paused = $defaults.Replace('"version": 1', '"version": 2').Replace('"disabled_clients": []', '"disabled_clients": ["phone"]')
    [IO.File]::WriteAllText($targetJson, $paused)
    [IO.File]::WriteAllText($conf, $legacy)
    Invoke-Migration
    if ([IO.File]::ReadAllText($targetJson) -cne $paused -or [IO.File]::ReadAllText($conf) -ne '') {
        throw 'Lost paused devices during migration'
    }
    [IO.File]::WriteAllText($targetJson, $paused.Replace('"disabled_clients"', '"unknown"'))
    [IO.File]::WriteAllText($conf, $legacy)
    Assert-MigrationFails
    if ([IO.File]::ReadAllText($conf) -cne $legacy) { throw 'Accepted a missing pause list' }
    $recoverPortable = $true
    foreach ($case in 'standalone','previous-version','conf-only','customized','saved-nodes','new-state','rollback') {
        $config = Join-Path $root $case
        $target = Join-Path $config 'remote_connect'
        [void][IO.Directory]::CreateDirectory($target)
        $source = Join-Path $config 'remote-connect.json'
        $targetJson = Join-Path $target 'remote-connect.json'
        $conf = Join-Path $config 'sunshine.conf'
        $current = switch ($case) {
            'previous-version' { $previousDefaults }
            'customized' { $defaults.Replace('"network_secret": ""', '"network_secret": " "') }
            'saved-nodes' { $defaults.Replace('"saved_peers": []', '"saved_peers": ["udp://node.example:11010"]') }
            default { $defaults }
        }
        [IO.File]::WriteAllText($targetJson, $current)
        if ($case -eq 'conf-only') {
            [IO.File]::WriteAllText($conf, 'remote_connect_enabled = on')
        } else {
            [IO.File]::WriteAllText($source, $oldJson)
        }
        if ($case -eq 'new-state') { [IO.File]::WriteAllText((Join-Path $target 'remote-host-key.json'), 'fixture') }
        if ($case -eq 'rollback') {
            $state = Join-Path $config 'remote-host-key.json'
            [IO.File]::WriteAllText($state, 'fixture')
            $lock = [IO.File]::OpenRead($state)
            try { Assert-MigrationFails } finally { $lock.Dispose() }
        }
        if ($case -in 'customized','saved-nodes','new-state','rollback') {
            if ($case -ne 'rollback') { Assert-MigrationFails }
            if (($case -ne 'rollback' -and [IO.File]::ReadAllText($targetJson) -cne $current) -or [IO.File]::Exists("$targetJson.before-migration") -or
                [IO.File]::ReadAllText($source) -cne $oldJson) { throw "Lost settings in $case" }
            continue
        }
        Invoke-Migration
        Invoke-Migration
        if ([IO.File]::Exists("$targetJson.before-migration") -or [IO.File]::Exists($source)) { throw "Failed to recover $case" }
        if ($case -eq 'conf-only') {
            if (![bool](([IO.File]::ReadAllText($targetJson) | ConvertFrom-Json).providers.easytier.enabled) -or
                [IO.File]::ReadAllText($conf) -ne '') { throw 'Conf-only recovery did not import settings' }
        } elseif ([IO.File]::ReadAllText($targetJson) -cne $oldJson) { throw 'Changed the old independent JSON' }
    }
    $recoverPortable = $false
    if ($RepairPermissions) {
        $config = Join-Path $root 'installed-defaults'
        $target = Join-Path $config 'remote_connect'
        [void][IO.Directory]::CreateDirectory($target)
        $targetJson = Join-Path $target 'remote-connect.json'
        $conf = Join-Path $config 'sunshine.conf'
        [IO.File]::WriteAllText($targetJson, $defaults)
        [IO.File]::WriteAllText($conf, 'remote_connect_enabled = on')
        Invoke-Migration
        if (![bool](([IO.File]::ReadAllText($targetJson) | ConvertFrom-Json).providers.easytier.enabled) -or
            [IO.File]::ReadAllText($conf) -ne '') { throw 'Installed defaults recovery did not restore the old switch' }
    }
    $config = Join-Path $root 'existing-disabled'
    $target = Join-Path $config 'remote_connect'
    [void][IO.Directory]::CreateDirectory($target)
    $targetJson = Join-Path $target 'remote-connect.json'
    $conf = Join-Path $config 'sunshine.conf'
    $customDisabled = $defaults.Replace('"peer": ""', '"peer": "udp://peer.example:11010"')
    [IO.File]::WriteAllText($targetJson, $customDisabled)
    foreach ($setting in 'false','off') {
        [IO.File]::WriteAllText($conf, "remote_connect_enabled = $setting")
        Invoke-Migration
        if ([IO.File]::ReadAllText($conf) -ne '' -or [IO.File]::ReadAllText($targetJson) -cne $customDisabled) {
            throw 'The matching disabled settings should migrate without changing the JSON'
        }
    }
    [IO.File]::WriteAllText($conf, 'remote_connect_enabled = on')
    Assert-MigrationFails
    if ([IO.File]::ReadAllText($conf) -cne 'remote_connect_enabled = on' -or [IO.File]::ReadAllText($targetJson) -cne $customDisabled) {
        throw 'The conflicting enabled setting should be kept for recovery'
    }
    $config = Join-Path $root 'legacy-identity'
    $target = Join-Path $config 'remote_connect'
    [void][IO.Directory]::CreateDirectory($target)
    $targetJson = Join-Path $target 'remote-connect.json'
    $conf = Join-Path $config 'sunshine.conf'
    $report = Join-Path $config 'migration-report.txt'
    $legacy = 'remote_connect_network_name = fixture-original-name'
    [IO.File]::WriteAllText($conf, $legacy)
    [IO.File]::WriteAllText($targetJson, $oldJson.Replace('"demo"', '""'))
    & $migration -ConfigDirectory $config -ReportPath $report
    if ([IO.File]::ReadAllText($conf) -cne $legacy -or
        [IO.File]::ReadAllText($report) -notlike '*incomplete network identity*' -or
        [IO.File]::ReadAllText($report) -like '*fixture-original-name*') { throw 'Lost legacy identity or misreported the retained configuration' }
    $config = Join-Path $root 'incomplete'
    [void][IO.Directory]::CreateDirectory($config)
    $conf = Join-Path $config 'sunshine.conf'
    $keyFile = Join-Path $config 'remote-host-key.json'
    [IO.File]::WriteAllText($keyFile, '{"version":1,"private_key":"fixture"}')
    [IO.File]::WriteAllText($conf, 'remote_connect_enabled = on')
    Assert-MigrationFails
    if (![IO.File]::Exists($keyFile) -or [IO.File]::ReadAllText($conf) -cne 'remote_connect_enabled = on' -or
        [IO.File]::Exists((Join-Path $config 'remote_connect/remote-connect.json'))) { throw 'Lost incomplete legacy configuration' }
    Write-Output 'Passed directory migration, legacy import, ACL, conflict, retry and rollback checks.'
} finally {
    if ((Split-Path -Parent ([IO.Path]::GetFullPath($root))) -eq $temp.TrimEnd('\') -and
        (Split-Path -Leaf $root) -match '^sunshine-et-migration-[0-9a-f]{32}$') {
        [IO.Directory]::Delete($root, $true)
    }
}
