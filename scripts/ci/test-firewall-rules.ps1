#requires -version 5.1
# Runs with mocked NetSecurity cmdlets. It never changes the machine firewall.
$ErrorActionPreference = 'Stop'
$ruleScript = Join-Path (Join-Path $PSScriptRoot '../../src_assets/windows/misc/firewall') 'firewall-rules.ps1'
$firewallFixture = @{ Rules = @{}; Created = 0 }
$managed = 'Foundation Sunshine installer'

function Assert-True([bool]$Condition, [string]$Message) {
  if (-not $Condition) { throw $Message }
}

function Add-TestRule([hashtable]$Fields) {
  $defaults = @{
    DisplayName = 'Sunshine'
    Direction = 'Inbound'
    Action = 'Allow'
    PolicyStoreSourceType = 'Local'
    Enabled = 'True'
    Profile = 'Any'
    EdgeTraversalPolicy = 'Block'
    LocalAddress = 'Any'
    RemoteAddress = 'Any'
    LocalPort = 'Any'
    Protocol = 'TCP'
  }
  foreach ($key in $Fields.Keys) { $defaults[$key] = $Fields[$key] }
  $firewallFixture.Rules[$defaults.Name] = [pscustomobject]$defaults
}

function Get-NetFirewallApplicationFilter($Program, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | Where-Object { $_.Program -eq $Program } | ForEach-Object {
    [pscustomobject]@{ InstanceID = $_.Name; Program = $_.Program }
  }
}

function Get-NetFirewallRule($Name, $PolicyStore, $ErrorAction) {
  foreach ($id in $Name) { $firewallFixture.Rules[$id] }
}

function Get-NetFirewallPortFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object {
    $filter = @{
      InstanceID = $_.Name; Protocol = $_.Protocol; LocalPort = $_.LocalPort
      RemotePort = 'Any'
    }
    foreach ($key in @('DynamicTarget', 'DynamicTransport')) {
      if ($_.PSObject.Properties[$key]) { $filter[$key] = $_.$key }
    }
    [pscustomobject]$filter
  }
}

function Get-NetFirewallAddressFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object {
    [pscustomobject]@{ InstanceID = $_.Name; LocalAddress = $_.LocalAddress; RemoteAddress = $_.RemoteAddress }
  }
}

function Get-NetFirewallInterfaceFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; InterfaceAlias = 'Any' } }
}

function Get-NetFirewallInterfaceTypeFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; InterfaceType = 'Any' } }
}

function Get-NetFirewallServiceFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; Service = 'Any' } }
}

function Get-NetFirewallSecurityFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $firewallFixture.Rules.Values | ForEach-Object {
    [pscustomobject]@{
      InstanceID = $_.Name; Authentication = 'NotRequired'; Encryption = 'NotRequired'
      LocalUser = 'Any'; RemoteUser = 'Any'; RemoteMachine = 'Any'; OverrideBlockRules = $false
    }
  }
}

function New-NetFirewallRule {
  [CmdletBinding(SupportsShouldProcess)]
  param(
    $Name, $DisplayName, $Group, $Program, $Direction, $Action, $EdgeTraversalPolicy,
    $PolicyStore, $LocalAddress, $RemoteAddress, $LocalPort, [Alias('Profile')]$RuleProfiles, $Protocol
  )
  if (-not $PSCmdlet.ShouldProcess($Name, 'Add mock firewall rule')) { return }
  Assert-True (-not $firewallFixture.Rules.ContainsKey($Name)) 'A duplicate rule was created.'
  $fields = @{ Profile = $RuleProfiles }
  foreach ($key in @('Name', 'DisplayName', 'Group', 'Program', 'Direction', 'Action', 'EdgeTraversalPolicy',
      'LocalAddress', 'RemoteAddress', 'LocalPort', 'Protocol')) {
    $fields[$key] = $PSBoundParameters[$key]
  }
  Add-TestRule $fields
  $firewallFixture.Created++
}

function Remove-NetFirewallRule {
  [CmdletBinding(SupportsShouldProcess)]
  param($Name, $PolicyStore)
  foreach ($id in $Name) {
    if ($PSCmdlet.ShouldProcess($id, 'Remove mock firewall rule')) { $firewallFixture.Rules.Remove($id) }
  }
}

function Get-OwnedRule {
  $firewallFixture.Rules.Values | Where-Object { $_.Group -eq $managed }
}

$fixture = Join-Path ([IO.Path]::GetTempPath()) ("sunshine-firewall-" + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $fixture | Out-Null
try {
  $program = Join-Path $fixture 'sunshine.exe'
  $config = Join-Path $fixture 'sunshine.conf'
  $legacyTcp = '{11111111-1111-1111-1111-111111111111}'
  $legacyUdp = '{22222222-2222-2222-2222-222222222222}'
  $custom = '{33333333-3333-3333-3333-333333333333}'
  $other = '{44444444-4444-4444-4444-444444444444}'
  $dynamic = '{55555555-5555-5555-5555-555555555555}'
  Add-TestRule @{ Name = $legacyTcp; Program = $program; DynamicTarget = 'Any' }
  Add-TestRule @{ Name = $legacyUdp; Program = $program; Protocol = 'UDP'; DynamicTransport = [uint32]0 }
  Add-TestRule @{ Name = $custom; Program = $program; LocalPort = '47990'; RemoteAddress = '10.0.0.3' }
  Add-TestRule @{ Name = $other; Program = (Join-Path $fixture 'other/sunshine.exe') }

  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0) 'Fresh default policy failed.'
  $defaultRules = @(Get-OwnedRule)
  Assert-True ($defaultRules.Count -eq 2) 'Only streaming rules should be added when an admin owns the Web UI port.'
  foreach ($rule in $defaultRules) {
    Assert-True ($rule.RemoteAddress -eq 'LocalSubnet' -and @($rule.Profile).Count -eq 2 -and
      'Domain' -in $rule.Profile -and 'Private' -in $rule.Profile) 'Default rules must use LocalSubnet with exactly Domain and Private profiles.'
  }
  Assert-True (($defaultRules.LocalPort | Sort-Object) -join ',' -eq '47984,47989,47998,47999,48000,48001,48010') 'Default streaming ports are wrong.'
  Assert-True (-not ($firewallFixture.Rules.ContainsKey($legacyTcp) -or $firewallFixture.Rules.ContainsKey($legacyUdp))) 'Legacy program-wide rules survived migration.'
  Assert-True ($firewallFixture.Rules.ContainsKey($custom) -and $firewallFixture.Rules.ContainsKey($other)) 'An administrator or other installation rule was removed.'
  $before = $firewallFixture.Created
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and $firewallFixture.Created -eq $before) 'Repeating apply changed the rules.'

  $mapping = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes('[{"id":"share","path":"C:/share"}]'))
  @"
port = 57989
port = 47989
bind_address = 10.1.0.2
upnp = enabled
origin_web_ui_allowed = wan
stream_mic = off
usb_forwarding_enabled = true
file_mappings = base64:$mapping
file_mapping_port = 58020
enable_dsu_server = true
"@ | Set-Content -LiteralPath $config -Encoding UTF8
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0) 'Configured policy failed.'
  $active = @(Get-OwnedRule)
  $wan = @($active | Where-Object { $_.RemoteAddress -eq 'Any' })
  $local = @($active | Where-Object { $_.RemoteAddress -eq 'LocalSubnet' })
  Assert-True (($wan.LocalPort | Sort-Object) -join ',' -eq '57984,57989,57990,57998,57999,58000,58010') 'WAN streaming or Web UI scope is wrong.'
  Assert-True (($local.LocalPort | Sort-Object) -join ',' -eq '26760,57996,58020') 'Optional service scope is wrong.'
  Assert-True (@($active | Where-Object { $_.DisplayName -notlike '*DSU*' -and $_.LocalAddress -ne '10.1.0.2' }).Count -eq 0) 'Configured bind address was not honored.'

  $rawMappings = @(
    '[{"id":"share","path":"C:/share#1"}]'
    '[{"id":"share","path":"C:/share[1"}]'
@'
[
  # A comment can contain unmatched brackets [ and quotes ".
  {"id":"share","path":"C:\\share#1\\[folder]","name":"Escaped \"quote\" and slash \\","clients":["client-1"]}
]
'@
  )
  foreach ($rawMapping in $rawMappings) {
    @"
file_mappings = $rawMapping # An inline comment can contain [.
file_mapping_port = 58020
port =   # An empty assignment does not set the port.
port = "0xe285" # First non-empty port wins.
port = 47989
"@ | Set-Content -LiteralPath $config -Encoding UTF8
    & $ruleScript -Program $program -Action apply -ConfigPath $config
    Assert-True ($LASTEXITCODE -eq 0) 'Policy with raw file mappings failed.'
    $active = @(Get-OwnedRule)
    Assert-True (($active.LocalPort | Sort-Object) -join ',' -eq '57984,57989,57990,57998,57999,58000,58001,58010,58020') 'Raw file mappings corrupted their own port or the following streaming configuration.'
  }

  $previousRules = ($firewallFixture.Rules.Keys | Sort-Object) -join ','
  $before = $firewallFixture.Created
  'file_mappings = [', 'port = 47989' | Set-Content -LiteralPath $config -Encoding UTF8
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 1) 'An unterminated list must fail instead of applying default ports.'
  Assert-True ($firewallFixture.Created -eq $before -and
    ($firewallFixture.Rules.Keys | Sort-Object) -join ',' -eq $previousRules) 'A malformed configuration changed firewall rules.'

  'origin_web_ui_allowed = pc' | Set-Content -LiteralPath $config -Encoding UTF8
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and @(Get-OwnedRule).Count -eq 2) 'Disabling WAN and optional functions left stale rules.'
  Add-TestRule @{ Name = $dynamic; Program = $program; DynamicTarget = 'Any'; DynamicTransport = [uint32]2 }
  & $ruleScript -Program $program -Action remove -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and @(Get-OwnedRule).Count -eq 0) 'Uninstall did not remove managed rules.'
  Assert-True ($firewallFixture.Rules.Count -eq 3 -and $firewallFixture.Rules.ContainsKey($dynamic) -and
    $firewallFixture.Rules[$custom].RemoteAddress -eq '10.0.0.3' -and $firewallFixture.Rules.ContainsKey($other)) 'Uninstall changed administrator or other installation rules.'
  Write-Host 'Firewall rules passed default and configured scopes, migration, idempotence, config parsing, refresh, and removal.'
} finally {
  Remove-Item -LiteralPath $fixture -Recurse -Force
}
