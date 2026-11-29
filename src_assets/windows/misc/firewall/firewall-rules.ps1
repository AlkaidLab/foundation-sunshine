#requires -version 5.1
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'Low')]
param(
  [Parameter(Mandatory)][string]$Program,
  [Parameter(Mandatory)][ValidateSet('apply', 'remove')][string]$Action,
  [string]$ConfigPath
)

$ErrorActionPreference = 'Stop'
$managedGroup = 'Foundation Sunshine installer'

function Test-Empty([object]$Value) {
  if ($null -eq $Value) { return $true }
  if ($Value -is [array]) { return $Value.Count -eq 0 }
  return [string]::IsNullOrWhiteSpace([string]$Value)
}

function Get-FilterIndex([string]$Command, [hashtable]$Ids) {
  $index = @{}
  if ($Ids.Count -eq 0) { return $index }
  foreach ($filter in @(& $Command -All -PolicyStore PersistentStore -ErrorAction Stop)) {
    $id = [string]$filter.InstanceID
    if ($Ids.ContainsKey($id)) { $index[$id] = $filter }
  }
  return $index
}

function Get-ConfigOption([string]$Path) {
  $options = [System.Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
  if (-not (Test-Path -LiteralPath $Path)) { return ,$options }

  $spacing = [char[]]@(' ', "`t")
  $depth = 0
  $quoted = $false
  $escaped = $false
  foreach ($line in Get-Content -LiteralPath $Path -Encoding UTF8) {
    if ($depth -eq 0) {
      $equals = $line.IndexOf('=')
      if ($equals -lt 1) { continue }
      $key = $line.Substring(0, $equals).Trim($spacing)
      if ($key.Length -eq 0 -or $key.Contains('#')) { continue }
      $part = $line.Substring($equals + 1).TrimStart($spacing)
      $isList = $part.StartsWith('[')
      $value = [Text.StringBuilder]::new()
      $quoted = $false
      $escaped = $false
    } else {
      $part = $line
    }

    # Match Core's comment and list boundaries so quoted paths cannot hide later settings.
    $end = $part.Length
    for ($i = 0; $i -lt $part.Length; $i++) {
      $ch = $part[$i]
      if ($quoted) {
        if ($escaped) { $escaped = $false }
        elseif ($ch -eq '\') { $escaped = $true }
        elseif ($ch -eq '"') { $quoted = $false }
      } elseif ($ch -eq '"') {
        $quoted = $true
      } elseif ($ch -eq '#') {
        $end = $i
        break
      } elseif ($isList -and $ch -eq '[') {
        $depth++
      } elseif ($isList -and $ch -eq ']') {
        $depth--
        if ($depth -eq 0) {
          $end = $i + 1
          break
        }
      }
    }
    [void]$value.Append($part, 0, $end)
    if ($depth -gt 0) {
      [void]$value.AppendLine()
      $escaped = $false # The line ending consumes any pending escape.
      continue
    }

    # Core keeps the first non-empty assignment for a key.
    $parsed = $value.ToString().Trim($spacing)
    if ($parsed.Length -gt 0 -and -not $options.ContainsKey($key)) {
      $options.Add($key, $parsed)
    }
  }
  if ($depth -gt 0) { throw 'The Sunshine configuration contains an unterminated list.' }
  return ,$options
}

function Get-Port($Options, [string]$Key, [int]$Default, [int]$Minimum, [int]$Maximum) {
  $value = ([string]$Options[$Key]).Trim('"')
  $port = 0
  if ($value -cmatch '^0x([0-9a-fA-F]+)$') {
    if (-not [int]::TryParse($Matches[1], [Globalization.NumberStyles]::HexNumber,
        [Globalization.CultureInfo]::InvariantCulture, [ref]$port)) { return $Default }
  } elseif (-not [int]::TryParse($value, [ref]$port)) {
    return $Default
  }
  if ($port -eq $Default -or ($port -ge $Minimum -and $port -le $Maximum)) { return $port }
  return $Default
}

function Test-ConfiguredOn([string]$Value) {
  return $Value -in @('true', 'yes', 'enable', 'enabled', 'on', '1')
}

function Test-ConfiguredMappings([string]$Value) {
  if ([string]::IsNullOrWhiteSpace($Value)) { return $false }
  try {
    if ($Value.StartsWith('base64:')) {
      $Value = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($Value.Substring(7)))
    }
    if (-not $Value.TrimStart().StartsWith('[')) { return $false }
    foreach ($entry in @($Value | ConvertFrom-Json -ErrorAction Stop)) {
      if ($entry.id -cmatch '^[A-Za-z0-9_-]{1,64}$' -and
          $entry.path -is [string] -and -not [string]::IsNullOrWhiteSpace($entry.path)) { return $true }
    }
  } catch {
    Write-Warning 'File mapping settings could not be read. No file mapping firewall rule was added.'
  }
  return $false
}

function Get-RuleSpec([string]$Role, [string]$Protocol, [int[]]$Ports, [string]$Local, [bool]$Wan) {
  $profiles = @('Domain', 'Private')
  $remote = 'LocalSubnet'
  if ($Wan) {
    $profiles = @('Any')
    $remote = 'Any'
  }
  return @{
    Role = $Role
    Protocol = $Protocol
    LocalPort = $Ports
    LocalAddress = $Local
    RemoteAddress = $remote
    Profile = $profiles
  }
}

function Get-RulePlan($Options) {
  # Keep offsets and limits aligned with config.cpp, nvhttp.h, confighttp.h, rtsp.h and stream.h.
  $base = Get-Port $Options 'port' 47989 1029 65514
  $local = 'Any'
  if ($Options['bind_address']) {
    $address = $null
    if (-not [Net.IPAddress]::TryParse($Options['bind_address'], [ref]$address)) {
      throw 'The configured Sunshine bind address is invalid.'
    }
    if ($address -ne [Net.IPAddress]::Any -and $address -ne [Net.IPAddress]::IPv6Any) {
      $local = $address.IPAddressToString
    }
  }
  if ($local -eq 'Any' -and $Options['address_family'] -cne 'both' -and
      $Options['bind_address'] -ne '::') {
    $local = '0.0.0.0/0'
  }

  # UPnP opts the core streaming ports into Internet access. Other services
  # keep their own source scopes. Explicit manual forwarding uses custom rules.
  $wanStreaming = Test-ConfiguredOn $Options['upnp']
  Get-RuleSpec 'streaming' TCP @(($base - 5), $base, ($base + 21)) $local $wanStreaming
  $udp = @(($base + 9), ($base + 10), ($base + 11))
  if (-not $Options.ContainsKey('stream_mic') -or (Test-ConfiguredOn $Options['stream_mic'])) {
    $udp += $base + 12
  }
  Get-RuleSpec 'streaming' UDP $udp $local $wanStreaming

  if ($Options['origin_web_ui_allowed'] -cne 'pc') {
    Get-RuleSpec 'Web UI' TCP @($base + 1) $local ($Options['origin_web_ui_allowed'] -ceq 'wan')
  }
  if (Test-ConfiguredMappings $Options['file_mappings']) {
    Get-RuleSpec 'file mapping' TCP @(Get-Port $Options 'file_mapping_port' 48020 1024 65535) $local $false
  }
  if (Test-ConfiguredOn $Options['usb_forwarding_enabled']) {
    $usbPort = Get-Port $Options 'usb_forwarding_port' 0 1024 65535
    if ($usbPort -eq 0) { $usbPort = $base + 7 }
    if ($usbPort -notin @(($base - 5), $base, ($base + 1), ($base + 21))) {
      Get-RuleSpec 'USB forwarding' TCP @($usbPort) $local $false
    }
  }
  if (Test-ConfiguredOn $Options['enable_dsu_server']) {
    # DSU has its own IPv4 binding and does not use the main bind address.
    Get-RuleSpec 'DSU' UDP @(Get-Port $Options 'dsu_server_port' 26760 1024 65535) '0.0.0.0/0' $false
  }
}

function Get-LegacyRuleNames([object[]]$Rules, [hashtable]$Ports) {
  $old = @($Rules | Where-Object {
    $_.DisplayName -ieq 'Sunshine' -and $_.Name -match '^\{[0-9a-fA-F-]{36}\}$' -and
      $_.Enabled -eq 'True' -and $_.Direction -eq 'Inbound' -and $_.Action -eq 'Allow' -and
      $_.Profile -eq 'Any' -and $_.EdgeTraversalPolicy -eq 'Block' -and
      $_.PolicyStoreSourceType -eq 'Local' -and -not $_.LocalOnlyMapping -and -not $_.LooseSourceMapping -and
      (Test-Empty $_.Description) -and (Test-Empty $_.Group) -and (Test-Empty $_.DisplayGroup) -and (Test-Empty $_.Owner) -and
      (Test-Empty $_.PackageFamilyName) -and (Test-Empty $_.PolicyAppId) -and
      (Test-Empty $_.Platforms) -and (Test-Empty $_.RemoteDynamicKeywordAddresses)
  })
  if ($old.Count -eq 0) { return }

  $idSet = @{}
  foreach ($rule in $old) { $idSet[[string]$rule.Name] = $true }
  $addresses = Get-FilterIndex 'Get-NetFirewallAddressFilter' $idSet
  $interfaces = Get-FilterIndex 'Get-NetFirewallInterfaceFilter' $idSet
  $interfaceTypes = Get-FilterIndex 'Get-NetFirewallInterfaceTypeFilter' $idSet
  $services = Get-FilterIndex 'Get-NetFirewallServiceFilter' $idSet
  $security = Get-FilterIndex 'Get-NetFirewallSecurityFilter' $idSet

  foreach ($rule in $old) {
    $id = [string]$rule.Name
    if (-not $Ports.ContainsKey($id) -or -not $addresses.ContainsKey($id) -or
        -not $interfaces.ContainsKey($id) -or -not $interfaceTypes.ContainsKey($id) -or
        -not $services.ContainsKey($id) -or -not $security.ContainsKey($id)) {
      throw "Could not inspect all firewall filters for rule $id."
    }
    $port = $Ports[$id]
    $address = $addresses[$id]
    $securityFilter = $security[$id]
    # NetSecurity calls this DynamicTarget. The CIM field is DynamicTransport (0 for Any).
    $transport = @($port.DynamicTarget) + @($port.DynamicTransport)
    $transport = @($transport | Where-Object { -not (Test-Empty $_) })
    if ($transport.Count -eq 0 -or @($transport | Where-Object { [string]$_ -notin @('Any', '0') }).Count -gt 0) {
      continue
    }
    if ($port.Protocol -notin @('TCP', 'UDP') -or $port.LocalPort -ne 'Any' -or
        $port.RemotePort -ne 'Any' -or $address.LocalAddress -ne 'Any' -or
        $address.RemoteAddress -ne 'Any' -or $interfaces[$id].InterfaceAlias -ne 'Any' -or
        $interfaceTypes[$id].InterfaceType -ne 'Any' -or $services[$id].Service -ne 'Any' -or
        $securityFilter.Authentication -ne 'NotRequired' -or $securityFilter.Encryption -ne 'NotRequired' -or
        $securityFilter.LocalUser -ne 'Any' -or $securityFilter.RemoteUser -ne 'Any' -or
        $securityFilter.RemoteMachine -ne 'Any' -or $securityFilter.OverrideBlockRules) { continue }
    $id
  }
}

function Test-AdminPort([string]$Protocol, [int]$Port, [object[]]$Filters) {
  $number = if ($Protocol -eq 'TCP') { '6' } else { '17' }
  foreach ($filter in $Filters) {
    if ($filter.Protocol -notin @($Protocol, $number, 'Any', '256')) { continue }
    foreach ($range in ([string[]]$filter.LocalPort -split ',')) {
      if ($range -eq 'Any' -or $range -eq [string]$Port) { return $true }
      if ($range -match '^(\d+)-(\d+)$' -and $Port -ge [int]$Matches[1] -and $Port -le [int]$Matches[2]) {
        return $true
      }
    }
  }
  return $false
}

function Get-RuleHash([string]$Value) {
  $sha = [Security.Cryptography.SHA256]::Create()
  try {
    return [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Value))).Replace('-', '').ToLowerInvariant()
  } finally {
    $sha.Dispose()
  }
}

try {
  $Program = [IO.Path]::GetFullPath($Program)
  $prefix = "FoundationSunshine-$(Get-RuleHash ($Program.ToLowerInvariant()))-"
  $ids = @{}
  try {
    foreach ($application in @(Get-NetFirewallApplicationFilter -Program $Program -PolicyStore PersistentStore -ErrorAction Stop)) {
      if ($application.Program -ieq $Program -and (Test-Empty $application.Package)) {
        $ids[[string]$application.InstanceID] = $true
      }
    }
  } catch {
    if ($_.CategoryInfo.Category -ne 'ObjectNotFound') { throw }
  }
  $rules = @()
  if ($ids.Count -gt 0) {
    $rules = @(Get-NetFirewallRule -Name @($ids.Keys) -PolicyStore PersistentStore -ErrorAction Stop |
      Where-Object { $_.PolicyStoreSourceType -eq 'Local' })
  }
  $owned = @($rules | Where-Object { $_.Group -eq $managedGroup -and $_.Name.StartsWith($prefix) } |
    ForEach-Object { $_.Name })
  $ports = Get-FilterIndex 'Get-NetFirewallPortFilter' $ids
  $legacy = @(Get-LegacyRuleNames $rules $ports)
  $keep = @()

  if ($Action -eq 'apply') {
    if (-not $ConfigPath) {
      $ConfigPath = Join-Path (Join-Path (Split-Path -Parent $Program) 'config') 'sunshine.conf'
    }
    $adminPorts = @($rules | Where-Object {
      $_.Enabled -eq 'True' -and $_.Direction -eq 'Inbound' -and $_.Action -eq 'Allow' -and
        $_.Name -notin $owned -and $_.Name -notin $legacy
    } | ForEach-Object { $ports[[string]$_.Name] } | Where-Object { $null -ne $_ })
    $plan = @(Get-RulePlan (Get-ConfigOption $ConfigPath))
    $created = @()
    try {
      foreach ($spec in $plan) {
        # Leave ports already covered by an administrator's program rule to that rule.
        $spec.LocalPort = @($spec.LocalPort | Where-Object { -not (Test-AdminPort $spec.Protocol $_ $adminPorts) })
        if ($spec.LocalPort.Count -eq 0) { continue }
        $role = $spec.Role
        $spec.Remove('Role')
        $name = $prefix + (Get-RuleHash "$role|$($spec.Protocol)|$($spec.LocalPort -join ',')|$($spec.LocalAddress)|$($spec.RemoteAddress)|$($spec.Profile -join ',')")
        $keep += $name
        if ($name -in $owned) { continue }
        if ($PSCmdlet.ShouldProcess("$role ($($spec.Protocol) $($spec.LocalPort -join ','))", 'Add Sunshine firewall rule')) {
          New-NetFirewallRule @spec -Name $name -DisplayName "Sunshine - $role ($($spec.Protocol))" -Group $managedGroup -Program $Program -Direction Inbound -Action Allow -EdgeTraversalPolicy Block -PolicyStore PersistentStore -ErrorAction Stop | Out-Null
          $created += $name
        }
      }
    } catch {
      if ($created.Count -gt 0) {
        Remove-NetFirewallRule -Name $created -PolicyStore PersistentStore -ErrorAction Continue
      }
      throw
    }
  }

  $remove = @($legacy) + @($owned | Where-Object { $_ -notin $keep })
  if ($remove.Count -gt 0 -and $PSCmdlet.ShouldProcess("$($remove.Count) installer firewall rule(s)", 'Remove rules')) {
    Remove-NetFirewallRule -Name $remove -PolicyStore PersistentStore -ErrorAction Stop
  }
  exit 0
} catch {
  [Console]::Error.WriteLine("Could not update Sunshine firewall rules: $($_.Exception.Message)")
  exit 1
}
