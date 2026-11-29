#requires -version 5.1
# Runs with mocked NetSecurity cmdlets. It never changes the machine firewall.
$ErrorActionPreference = 'Stop'
$ruleScript = Join-Path (Join-Path $PSScriptRoot '../../src_assets/windows/misc/firewall') 'firewall-rules.ps1'
$global:SunshineFirewallFixtureRules = @{}
$global:SunshineFirewallFixtureCreatedCount = 0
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
  $global:SunshineFirewallFixtureRules[$defaults.Name] = [pscustomobject]$defaults
}

function Get-NetFirewallApplicationFilter($Program, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | Where-Object { $_.Program -eq $Program } | ForEach-Object {
    [pscustomobject]@{ InstanceID = $_.Name; Program = $_.Program }
  }
}

function Get-NetFirewallRule($Name, $PolicyStore, $ErrorAction) {
  foreach ($id in $Name) { $global:SunshineFirewallFixtureRules[$id] }
}

function Get-NetFirewallPortFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object {
    [pscustomobject]@{
      InstanceID = $_.Name; Protocol = $_.Protocol; LocalPort = $_.LocalPort
      RemotePort = 'Any'; DynamicTarget = 'Any'; DynamicTransport = 'Any'
    }
  }
}

function Get-NetFirewallAddressFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object {
    [pscustomobject]@{ InstanceID = $_.Name; LocalAddress = $_.LocalAddress; RemoteAddress = $_.RemoteAddress }
  }
}

function Get-NetFirewallInterfaceFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; InterfaceAlias = 'Any' } }
}

function Get-NetFirewallInterfaceTypeFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; InterfaceType = 'Any' } }
}

function Get-NetFirewallServiceFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object { [pscustomobject]@{ InstanceID = $_.Name; Service = 'Any' } }
}

function Get-NetFirewallSecurityFilter([switch]$All, $PolicyStore, $ErrorAction) {
  $global:SunshineFirewallFixtureRules.Values | ForEach-Object {
    [pscustomobject]@{
      InstanceID = $_.Name; Authentication = 'NotRequired'; Encryption = 'NotRequired'
      LocalUser = 'Any'; RemoteUser = 'Any'; RemoteMachine = 'Any'; OverrideBlockRules = $false
    }
  }
}

function New-NetFirewallRule($Name, $DisplayName, $Group, $Program, $Direction, $Action, $EdgeTraversalPolicy,
    $PolicyStore, $ErrorAction, $LocalAddress, $RemoteAddress, $LocalPort, $Profile, $Protocol) {
  Assert-True (-not $global:SunshineFirewallFixtureRules.ContainsKey($Name)) 'A duplicate rule was created.'
  $fields = @{}
  foreach ($key in @('Name', 'DisplayName', 'Group', 'Program', 'Direction', 'Action', 'EdgeTraversalPolicy',
      'LocalAddress', 'RemoteAddress', 'LocalPort', 'Profile', 'Protocol')) {
    $fields[$key] = $PSBoundParameters[$key]
  }
  Add-TestRule $fields
  $global:SunshineFirewallFixtureCreatedCount++
}

function Remove-NetFirewallRule($Name, $PolicyStore, $ErrorAction) {
  foreach ($id in $Name) { $global:SunshineFirewallFixtureRules.Remove($id) }
}

function Get-OwnedRules {
  $global:SunshineFirewallFixtureRules.Values | Where-Object { $_.Group -eq $managed }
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
  Add-TestRule @{ Name = $legacyTcp; Program = $program }
  Add-TestRule @{ Name = $legacyUdp; Program = $program; Protocol = 'UDP' }
  Add-TestRule @{ Name = $custom; Program = $program; LocalPort = '47990'; RemoteAddress = '10.0.0.3' }
  Add-TestRule @{ Name = $other; Program = (Join-Path $fixture 'other/sunshine.exe') }

  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0) 'Fresh default policy failed.'
  $defaultRules = @(Get-OwnedRules)
  Assert-True ($defaultRules.Count -eq 2) 'Only streaming rules should be added when an admin owns the Web UI port.'
  Assert-True (@($defaultRules | Where-Object { $_.RemoteAddress -ne 'LocalSubnet' -or 'Public' -in $_.Profile }).Count -eq 0) 'Default rules must stay on private subnets.'
  Assert-True (($defaultRules.LocalPort | Sort-Object) -join ',' -eq '47984,47989,47998,47999,48000,48001,48010') 'Default streaming ports are wrong.'
  Assert-True (-not ($global:SunshineFirewallFixtureRules.ContainsKey($legacyTcp) -or $global:SunshineFirewallFixtureRules.ContainsKey($legacyUdp))) 'Legacy program-wide rules survived migration.'
  Assert-True ($global:SunshineFirewallFixtureRules.ContainsKey($custom) -and $global:SunshineFirewallFixtureRules.ContainsKey($other)) 'An administrator or other installation rule was removed.'
  $before = $global:SunshineFirewallFixtureCreatedCount
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and $global:SunshineFirewallFixtureCreatedCount -eq $before) 'Repeating apply changed the rules.'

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
  $active = @(Get-OwnedRules)
  $wan = @($active | Where-Object { $_.RemoteAddress -eq 'Any' })
  $local = @($active | Where-Object { $_.RemoteAddress -eq 'LocalSubnet' })
  Assert-True (($wan.LocalPort | Sort-Object) -join ',' -eq '57984,57989,57990,57998,57999,58000,58010') 'WAN streaming or Web UI scope is wrong.'
  Assert-True (($local.LocalPort | Sort-Object) -join ',' -eq '26760,57996,58020') 'Optional service scope is wrong.'
  Assert-True (@($active | Where-Object { $_.DisplayName -notlike '*DSU*' -and $_.LocalAddress -ne '10.1.0.2' }).Count -eq 0) 'Configured bind address was not honored.'

  'origin_web_ui_allowed = pc' | Set-Content -LiteralPath $config -Encoding UTF8
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and @(Get-OwnedRules).Count -eq 2) 'Disabling WAN and optional functions left stale rules.'
  & $ruleScript -Program $program -Action remove -ConfigPath $config
  Assert-True ($LASTEXITCODE -eq 0 -and @(Get-OwnedRules).Count -eq 0) 'Uninstall did not remove managed rules.'
  Assert-True ($global:SunshineFirewallFixtureRules.Count -eq 2 -and $global:SunshineFirewallFixtureRules[$custom].RemoteAddress -eq '10.0.0.3' -and $global:SunshineFirewallFixtureRules.ContainsKey($other)) 'Uninstall changed administrator or other installation rules.'
  Write-Host 'Firewall rules passed defaults, migration, idempotence, configured ports and scopes, refresh, and removal.'
} finally {
  Remove-Item -LiteralPath $fixture -Recurse -Force
}
