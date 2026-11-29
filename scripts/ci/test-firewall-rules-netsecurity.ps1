#requires -version 5.1
# Run on a disposable Windows CI runner. The test program is an empty file.
$ErrorActionPreference = 'Stop'
$ruleScript = Join-Path $PSScriptRoot '../../src_assets/windows/misc/firewall/firewall-rules.ps1'
$fixture = Join-Path ([IO.Path]::GetTempPath()) "sunshine-firewall-$([Guid]::NewGuid())"
$program = Join-Path $fixture 'sunshine.exe'
$config = Join-Path $fixture 'sunshine.conf'

function Get-FixtureRule {
  try {
    $ids = @(Get-NetFirewallApplicationFilter -Program $program -PolicyStore PersistentStore |
      Where-Object { $_.Program -ieq $program } | ForEach-Object { $_.InstanceID })
  } catch {
    if ($_.CategoryInfo.Category -eq 'ObjectNotFound') { return }
    throw
  }
  if ($ids.Count -gt 0) { Get-NetFirewallRule -Name $ids -PolicyStore PersistentStore }
}

New-Item -ItemType Directory -Path $fixture | Out-Null
try {
  New-Item -ItemType File -Path $program | Out-Null
  foreach ($protocol in @('tcp', 'udp')) {
    # Use the same netsh arguments as the old installer.
    & "$env:SystemRoot\System32\netsh.exe" advfirewall firewall add rule name=Sunshine dir=in action=allow "protocol=$protocol" "program=$program" enable=yes
    if ($LASTEXITCODE -ne 0) { throw "Could not create the legacy $protocol rule." }
  }
  $legacy = @(Get-FixtureRule)
  if ($legacy.Count -ne 2) { throw 'Could not query both legacy firewall rules.' }
  $legacy | Get-NetFirewallPortFilter | Format-List Protocol, DynamicTarget, DynamicTransport

  @'
upnp = true # The trailing space before the comment keeps this boolean off.
file_mappings = [{"id":"share","path":"C:/share#1[1"}]
port = 0xe2:85
file_mapping_port = 58020
'@ | Set-Content -LiteralPath $config -Encoding ASCII
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  if ($LASTEXITCODE -ne 0) { throw 'Migration of netsh firewall rules failed.' }

  $rules = @(Get-FixtureRule)
  if ($rules.Count -ne 4 -or @($rules | Where-Object { $_.Name -in $legacy.Name }).Count -ne 0) {
    throw 'Migration did not replace both netsh rules with the four configured rules.'
  }
  foreach ($rule in $rules) {
    $profiles = [string]$rule.Profile -split ',\s*' | Sort-Object
    $remoteAddress = @($rule | Get-NetFirewallAddressFilter | ForEach-Object { $_.RemoteAddress })
    if (($profiles -join ',') -ne 'Domain,Private' -or ($remoteAddress -join ',') -ne 'LocalSubnet') {
      throw "Unexpected source scope for $($rule.DisplayName)."
    }
  }
  $ports = $rules | Get-NetFirewallPortFilter | ForEach-Object { $_.LocalPort } | Sort-Object
  if (($ports -join ',') -ne '57984,57989,57990,57998,57999,58000,58001,58010,58020') {
    throw 'The installed ports do not match the saved configuration.'
  }

  'port = 1019', 'origin_web_ui_allowed = pc', 'stream_mic = off' |
    Set-Content -LiteralPath $config -Encoding ASCII
  & $ruleScript -Program $program -Action apply -ConfigPath $config
  if ($LASTEXITCODE -ne 0) { throw 'Could not apply rules for the minimum base port.' }
  $ports = Get-FixtureRule | Get-NetFirewallPortFilter | ForEach-Object { $_.LocalPort } | Sort-Object
  if (($ports -join ',') -ne '1014,1019,1028,1029,1030,1040') {
    throw 'The installed ports do not match the minimum base port.'
  }

  & $ruleScript -Program $program -Action remove
  if ($LASTEXITCODE -ne 0 -or @(Get-FixtureRule).Count -ne 0) {
    throw 'Uninstall left installer rules for the test program.'
  }
  Write-Host 'NetSecurity verified legacy migration, hexadecimal and minimum base ports, scopes, and uninstall.'
} finally {
  Get-FixtureRule | Remove-NetFirewallRule -ErrorAction Continue
  Remove-Item -LiteralPath $fixture -Recurse -Force
}
