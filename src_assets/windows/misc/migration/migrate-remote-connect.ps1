# Run with Sunshine stopped. The installed and portable Windows packages both
# keep their state in the config directory beside sunshine.exe.
param(
    [string]$ConfigDirectory = [IO.Path]::Combine([IO.Path]::GetDirectoryName($PSScriptRoot), 'config'),
    [string]$SunshineConfigPath,
    [switch]$RepairPermissions,
    [switch]$RecoverPortableDefaults,
    [string]$PortableUserSid,
    [string]$ReportPath
)

$ErrorActionPreference = 'Stop'
$maxSettingsBytes = 128KB

# A batch file launched from PowerShell 7 can pass its module paths to 5.1.
# Load the ACL, filesystem and JSON cmdlets shipped with the running engine.
foreach ($module in 'Microsoft.PowerShell.Management','Microsoft.PowerShell.Security','Microsoft.PowerShell.Utility') {
    Import-Module "$PSHOME/Modules/$module/$module.psd1" -Scope Local
}

function Get-PlainEntry([string]$Path, [bool]$Directory) {
    # Windows PowerShell 5.1's provider can silently return no item for a
    # missing literal path containing brackets. Use the filesystem result.
    try { $attributes = [IO.File]::GetAttributes($Path) }
    catch [IO.FileNotFoundException] { return $null }
    catch [IO.DirectoryNotFoundException] { return $null }
    if (($attributes -band [IO.FileAttributes]::ReparsePoint) -or
        [bool]($attributes -band [IO.FileAttributes]::Directory) -ne $Directory) {
        throw "Unexpected file type at $Path"
    }
    $entry = Get-Item -LiteralPath $Path -Force
    if ($null -eq $entry -or $entry.LinkType -eq 'HardLink') { throw "Unsafe or missing entry at $Path" }
    return $entry
}

# Setup may have recursively reset file ACLs earlier in this upgrade. Restore
# the same protected access rules as the runtime's two protected_file writers.
function Protect-StateFile($Entry, [string]$UserSid) {
    $rights = if ($Entry.Extension -eq '.toml' -or $Entry.Name -eq 'remote-credentials.json') { 'RC' } else { 'FA' }
    $acl = Get-Acl -LiteralPath $Entry.FullName
    $userAccess = if ($UserSid) { "(A;;${rights};;;${UserSid})" } else { "" }
    $acl.SetSecurityDescriptorSddlForm("D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;${rights};;;OW)${userAccess}",
        [Security.AccessControl.AccessControlSections]::Access)
    Set-Acl -LiteralPath $Entry.FullName -AclObject $acl
}

function Read-StateJson([string]$Path) {
    try {
        $bytes = [IO.File]::ReadAllBytes($Path)
        $offset = 0
        if ($bytes.Length -ge 3 -and $bytes[0] -eq 239 -and $bytes[1] -eq 187 -and $bytes[2] -eq 191) { $offset = 3 }
        $text = $utf8.GetString($bytes, $offset, $bytes.Length - $offset)
        # ConvertFrom-Json in 5.1 can unwrap a single-element top-level array.
        if ($text -cnotmatch '\A[ \t\r\n]*\{') { throw 'Expected a JSON object' }
        # Reject Newtonsoft extensions before it constructs the PowerShell object.
        $hex = '[0-9A-Fa-f]'
        $unicode = "u(?:[dD][89AaBb]$hex{2}\\u[dD][CcDdEeFf]$hex{2}|(?![dD][89A-Fa-f])$hex{4})"
        $string = '"(?>[^"\\\x00-\x1f]+|\\(?:["\\/bfnrt]|' + $unicode + '))*"'
        $number = '-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?'
        $tokens = '\G(?:[ \t\r\n]+|' + $string + '|[\[\]{}:]|,(?![ \t\r\n]*[}\]])|(?:(?<number>' + $number + ')|true|false|null)(?=[ \t\r\n]*[,}\]]))'
        $end = 0
        foreach ($token in [regex]::Matches($text, $tokens)) {
            $end = $token.Index + $token.Length
            if ($token.Groups['number'].Success) {
                $numericValue = [double]::Parse($token.Value, [Globalization.CultureInfo]::InvariantCulture)
                if ([double]::IsInfinity($numericValue)) { throw 'JSON number out of range' }
            }
        }
        if ($end -ne $text.Length) { throw 'Invalid JSON token' }
        return (ConvertFrom-Json -InputObject $text -ErrorAction Stop)
    } catch {
        # Parser errors may quote the network secret.
        throw "Cannot read the JSON configuration at $Path"
    }
}

function Read-EasyTierSettings($Entry) {
    if ($Entry.Length -gt $maxSettingsBytes) { throw 'Remote connection configuration is too large.' }
    $doc = Read-StateJson $Entry.FullName
    $provider = $doc.providers.easytier
    if ($doc.PSObject.Properties.Name -cnotcontains 'version' -or $doc.version -notin 1,2 -or
        ($doc.version -isnot [int] -and $doc.version -isnot [long]) -or
        ($doc.version -eq 2 -and ($provider.PSObject.Properties.Name -cnotcontains 'disabled_clients' -or $provider.disabled_clients -isnot [array])) -or
        $doc.PSObject.Properties.Name -ccontains 'enabled' -or
        $doc.PSObject.Properties.Name -cnotcontains 'providers' -or $doc.providers -isnot [pscustomobject] -or
        $doc.providers.PSObject.Properties.Name -cnotcontains 'easytier' -or $provider -isnot [pscustomobject] -or
        $provider.PSObject.Properties.Name -cnotcontains 'enabled' -or $provider.enabled -isnot [bool]) {
        throw 'Existing remote-connect.json is invalid; check it before retrying.'
    }
    foreach ($key in $stringFields) {
        if ($provider.PSObject.Properties.Name -cnotcontains $key -or $provider.$key -isnot [string]) {
            throw "Invalid EasyTier setting: $key"
        }
    }
    return $provider
}

function Write-PrivateText([string]$Path, [string]$Text, [bool]$Replace, [string]$UserSid) {
    $temp = Join-Path ([IO.Path]::GetDirectoryName($Path)) ([IO.Path]::GetRandomFileName())
    $file = [IO.File]::Open($temp, 'CreateNew', 'Write', 'None')
    try {
        $file.Dispose()
        Protect-StateFile (Get-Item -LiteralPath $temp -Force) $UserSid
        [IO.File]::WriteAllText($temp, $Text, $utf8)
        if ($Replace) {
            # NullString passes a true null backup path in Windows PowerShell 5.1.
            [IO.File]::Replace($temp, $Path, [System.Management.Automation.Language.NullString]::Value)
        } else {
            [IO.File]::Move($temp, $Path)
        }
    } finally {
        [IO.File]::Delete($temp)
    }
}

function Test-ReplaceableDefaults([string]$Path) {
    if (!$RecoverPortableDefaults -and !$RepairPermissions) { return }
    $entry = Get-PlainEntry $Path $false
    if (!$entry -or $entry.Length -gt 1024) { return }
    # Only replace exact first-start files. Preserve edits, extra providers and
    # unknown fields even when the EasyTier switch is off.
    $defaults = @(
        '{', '  "providers": {', '    "easytier": {',
        '      "custom_backup_peers": [],', '      "custom_peer": "",', '      "disabled_clients": [],',
        '      "enabled": false,', '      "network_name": "",', '      "network_secret": "",',
        '      "peer": "",', '      "peer_names": {},', '      "profile": "",',
        '      "saved_peers": [],', '      "virtual_ip": ""',
        '    }', '  },', '  "version": 1', '}', ''
    )
    $previousDefaults = $defaults -cnotmatch '^      "(custom_backup_peers|custom_peer|disabled_clients|peer_names|saved_peers)":'
    $contents = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path))
    if (!$contents.Equals($defaults -join "`n") -and !$contents.Equals($previousDefaults -join "`n")) { return }
    $directory = [IO.Path]::GetDirectoryName($Path)
    foreach ($name in 'remote-host-key.json','remote-devices.json','remote-connect.toml','remote-credentials.json') {
        if (Get-PlainEntry (Join-Path $directory $name) $false) { return }
    }
    return $true
}

function Import-LegacySettings([string]$Conf, [string]$Directory, [bool]$ReplaceDefaults) {
    if (-not (Get-PlainEntry $Conf $false)) { return }
    # Decode exact UTF-8 bytes, including any BOM, so unrelated settings and
    # line endings survive cleanup byte-for-byte.
    $bytes = [IO.File]::ReadAllBytes($Conf)
    if ([Text.Encoding]::ASCII.GetString($bytes) -cnotmatch 'remote_connect_') { return }
    $original = $utf8.GetString($bytes)
    $body = $original.TrimStart([char]0xFEFF)
    $kept = [Text.StringBuilder]::new($original.Substring(0, $original.Length - $body.Length))
    $values = @{}
    $depth = 0
    $quoted = $false
    foreach ($line in [regex]::Matches($body, '[^\r\n]*(?:\r\n|\n|\r|$)')) {
        $raw = $line.Value
        if ($depth -eq 0 -and $raw -cmatch '^[ \t]*remote_connect_(enabled|virtual_ip|network_name|network_secret|peer|profile)[ \t]*=[ \t]*([^\r\n]*)') {
            $key = $Matches[1]
            # parse_option skips leading spaces and tabs, but includes every
            # byte before an unquoted comment (including trailing spaces).
            $value = $Matches[2]
            $inString = $false
            for ($i = 0; $i -lt $value.Length; $i++) {
                $c = $value[$i]
                if ($inString -and $c -eq '\') { $i++; continue }
                if ($c -eq '"') { $inString = !$inString; continue }
                if (!$inString -and $c -eq '#') { $value = $value.Substring(0, $i); break }
            }
            if ($value.StartsWith('[')) { throw "Expected a scalar value for remote_connect_$key" }
            if ($value -and !$values.ContainsKey($key)) { $values[$key] = $value }
            continue
        }
        [void]$kept.Append($raw)
        if ($depth -eq 0) {
            if ($raw -notmatch '^[^#=\r\n]+=[ \t]*(\[.*)') { continue }
            $raw = $Matches[1]
        }
        # A multiline list may contain quoted brackets, comments, and lines
        # resembling settings. They all remain part of the original list.
        for ($i = 0; $i -lt $raw.Length; $i++) {
            $c = $raw[$i]
            if ($quoted -and $c -eq '\') { $i++; continue }
            if ($c -eq '"') { $quoted = !$quoted; continue }
            if ($quoted) { continue }
            if ($c -eq '#') { break }
            if ($c -eq '[') { $depth++ }
            if ($c -eq ']') { $depth--; if ($depth -eq 0) { break } }
        }
    }
    if ($kept.ToString() -ceq $original) { return }
    $legacyEnabled = $values.enabled -in 'true','yes','enable','enabled','on','1'
    $path = Join-Path $Directory 'remote-connect.json'
    $existing = Get-PlainEntry $path $false
    $replaceDefaults = $existing -and $values.Count -and $ReplaceDefaults
    if ($replaceDefaults) { $existing = $null }
    $keyFile = Get-PlainEntry (Join-Path $Directory 'remote-host-key.json') $false
    if ($existing) {
        $provider = Read-EasyTierSettings $existing
        foreach ($key in 'virtual_ip','network_name','network_secret') {
            if ($values[$key] -and !$provider.$key) {
                Write-Warning 'Keeping legacy fields because remote-connect.json has an incomplete network identity.'
                return
            }
        }
        if ($legacyEnabled -and !$provider.enabled -and !$provider.virtual_ip -and !$provider.network_name -and !$provider.network_secret) {
            throw 'Blank remote-connect.json conflicts with the legacy enable setting. Inspect both configuration files before retrying.'
        }
    } else {
        $provider = [ordered]@{enabled = $legacyEnabled}
        foreach ($key in $stringFields) {
            $provider[$key] = [string]$values[$key]
        }
        if (!$values.enabled) {
            $devices = Get-PlainEntry (Join-Path $Directory 'remote-devices.json') $false
            if ($devices) {
                $record = Read-StateJson $devices.FullName
                if ($record.version -ne 1 -or $record.devices -isnot [array]) { throw 'Invalid remote device record.' }
                if ($record.devices.Count) {
                    if (!$keyFile) { throw 'Restore the existing host key before migrating enrolled devices.' }
                    $hostIdentity = Read-StateJson $keyFile.FullName
                    if ($hostIdentity.version -ne 1 -or $hostIdentity.private_key -cnotmatch '^(?!0{64}$)[0-9a-f]{64}$') {
                        throw 'Invalid remote host key.'
                    }
                    $provider.enabled = $true
                }
            }
        }
    }
    $incompleteIdentity = $keyFile -and (!$provider.virtual_ip -or !$provider.network_name -or !$provider.network_secret)
    $invalidAddress = $provider.virtual_ip -and $provider.virtual_ip -cnotmatch '\A(?:(?:25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\.){3}1\z'
    if ($existing -and ($incompleteIdentity -or $invalidAddress)) {
        # Only the running host knows its command-line overrides. Move the
        # independent file unchanged and retain the legacy source for recovery.
        Write-Warning 'Keeping the legacy settings in sunshine.conf. Verify the effective EasyTier settings at startup.'
        return
    }
    if ($incompleteIdentity) {
        throw 'Restore the missing network identity settings before retrying.'
    }
    if ($invalidAddress) {
        throw 'Invalid EasyTier host virtual IPv4 address.'
    }
    if (!$existing) {
        $json = @{version = 1; providers = @{easytier = $provider}} | ConvertTo-Json -Depth 4
        if ($utf8.GetByteCount($json) -gt $maxSettingsBytes) { throw 'Remote connection configuration is too large.' }
        Write-PrivateText $path $json ([bool]$replaceDefaults) $PortableUserSid
    }
    # If cleanup fails, the original stays available and the new JSON wins on retry.
    Write-PrivateText $Conf $kept.ToString() $true
}

function Invoke-RemoteConnectMigration {
    [CmdletBinding()]
    param()

    if ($PortableUserSid -and $PortableUserSid -notmatch '^S-1-(?:[0-9]+-)*[0-9]+$') { throw 'Invalid portable user SID.' }
    $root = [IO.Path]::GetFullPath($ConfigDirectory).TrimEnd('\')
    $utf8 = [Text.UTF8Encoding]::new($false, $true)
    $stringFields = 'virtual_ip','network_name','network_secret','peer','profile'
    if (-not (Get-PlainEntry $root $true)) { return }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $lockId = [Convert]::ToBase64String($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($root.ToUpperInvariant()))).Replace('/', '_') }
    finally { $sha.Dispose() }
    $mutex = [Threading.Mutex]::new($false, "Global\SunshineRemoteConnectMigration-$lockId")
    $locked = $false
    try {
        try { $locked = $mutex.WaitOne(30000) } catch [Threading.AbandonedMutexException] { $locked = $true }
        if (!$locked) { throw 'An EasyTier configuration migration is already running. Retry once it finishes.' }
        $directory = Join-Path $root 'remote_connect'
        $existing = Get-PlainEntry $directory $true
        $files = @('remote-connect.json', 'remote-host-key.json', 'remote-devices.json',
                   'remote-connect.toml', 'remote-credentials.json')
        $pending = @()
        $problems = @()
        $settingsPath = Join-Path $directory 'remote-connect.json'
        $replaceableDefaults = Test-ReplaceableDefaults $settingsPath
        foreach ($name in $files) {
            $present = @()
            foreach ($parent in $root, $directory) {
                try {
                    $entry = Get-PlainEntry (Join-Path $parent $name) $false
                    if ($entry) {
                        if ($RepairPermissions) { Protect-StateFile $entry }
                        $present += $parent
                    }
                } catch {
                    $problems += $_.Exception.Message
                }
            }
            if ($present.Count -eq 2 -and !($name -eq 'remote-connect.json' -and $replaceableDefaults)) {
                $problems += "Both config and config\remote_connect contain $name. Resolve the two copies and retry."
            } elseif ($present -contains $root) {
                $pending += $name
            }
        }
        # Finish repairing every regular file even if an earlier entry conflicts.
        if ($problems.Count) { throw ($problems -join [Environment]::NewLine) }
        if (-not $existing) {
            [void][IO.Directory]::CreateDirectory($directory)
        }

        # Same-volume renames preserve the file and its ACL. File.Move refuses to
        # overwrite a destination even if another process created it after preflight.
        $moved = [Collections.Generic.List[string]]::new()
        $replacedDefaults = $false
        try {
            foreach ($name in $pending) {
                $source = Join-Path $root $name
                $destination = Join-Path $directory $name
                if ($name -eq 'remote-connect.json' -and $replaceableDefaults) {
                    $null = Read-EasyTierSettings (Get-PlainEntry $source $false)
                    [IO.File]::Replace($source, $destination, [System.Management.Automation.Language.NullString]::Value)
                    $replacedDefaults = $true
                } else {
                    [IO.File]::Move($source, $destination)
                }
                $moved.Add($name)
            }
            if (!$SunshineConfigPath) { $SunshineConfigPath = Join-Path $root 'sunshine.conf' }
            $defaultsForImport = !$replacedDefaults -and $replaceableDefaults
            Import-LegacySettings ([IO.Path]::GetFullPath($SunshineConfigPath)) $directory $defaultsForImport
        } catch {
            $failure = $_
            $moved.Reverse()
            foreach ($name in $moved) {
                try {
                    [IO.File]::Move((Join-Path $directory $name), (Join-Path $root $name))
                } catch {
                    Write-Warning "Could not move $name back. Close Sunshine and rerun the migration."
                }
            }
            throw $failure
        }
    } finally {
        if ($locked) { $mutex.ReleaseMutex() }
        $mutex.Dispose()
    }
}

try {
    Invoke-RemoteConnectMigration -WarningVariable migrationWarnings
    if ($ReportPath -and $migrationWarnings) {
        [IO.File]::WriteAllLines($ReportPath, [string[]]@($migrationWarnings), [Text.Encoding]::UTF8)
    }
} catch {
    if ($ReportPath) { [IO.File]::WriteAllText($ReportPath, $_.Exception.Message, [Text.Encoding]::UTF8) }
    throw
}
