#requires -version 5.1
# Unit regressions use isolated files and mocked OS commands; never install a driver.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ('usbip-package-test-' + [guid]::NewGuid().ToString('N'))
$module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
$passed = 0
$skipped = 0
function Check([string]$Name, [scriptblock]$Test) {
  & $Test
  $script:passed++
  Write-Host "PASS $Name"
}
function Require($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
try {
  function New-FixturePayload([string]$Dir) {
    New-Item -ItemType Directory -Path $Dir -Force | Out-Null
    $files = [ordered]@{}
    $names = @('usbip.exe', 'devnode.exe', 'libusbip.dll', 'resources.dll', 'msvcp140.dll', 'msvcp140_atomic_wait.dll',
      'vcruntime140.dll', 'vcruntime140_1.dll', 'driver/usbip2_ude.inf', 'driver/usbip2_ude.sys', 'driver/usbip2_ude.cat',
      'driver/usbip2_filter.inf', 'driver/usbip2_filter.sys', 'driver/usbip2_filter.cat')
    foreach ($name in $names) {
      $path = Join-Path $Dir $name
      New-Item -ItemType Directory -Path (Split-Path -Parent $path) -Force | Out-Null
      [IO.File]::WriteAllText($path, "fixture $name")
      $files[$name] = @{ sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
    }
    [IO.File]::WriteAllText((Join-Path $Dir 'LICENSE'), 'fixture')
    $manifest = @{ schema = 1; layout = 'usbip-slim-v1'; version = '0.9.8.1'; installer_sha256 = 'fixture'; files = $files }
    $manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Dir 'payload.json') -Encoding UTF8
  }
  $payload = Join-Path $scratch 'payload'
  New-FixturePayload $payload
  Check 'payload accepts all required original members' { $null = Read-UsbipManifest $payload }
  Check 'modified member fails closed' {
    $path = Join-Path $payload 'usbip.exe'
    $original = [IO.File]::ReadAllBytes($path)
    [IO.File]::WriteAllText($path, 'changed')
    $rejected = $false
    try { $null = Read-UsbipManifest $payload } catch { $rejected = $true }
    Require $rejected 'changed tool was accepted'
    [IO.File]::WriteAllBytes($path, $original)
  }
  Check 'missing catalog fails closed' {
    $path = Join-Path $payload 'driver/usbip2_ude.cat'
    Move-Item -LiteralPath $path -Destination "$path.saved"
    $rejected = $false
    try { $null = Read-UsbipManifest $payload } catch { $rejected = $true }
    Require $rejected 'missing catalog was accepted'
    Move-Item -LiteralPath "$path.saved" -Destination $path
  }
  Check 'missing driver service is not ready' {
    Require (-not (Test-UsbipReady $payload (Read-UsbipManifest $payload))) 'uninstalled fixture was ready'
  }
  Check 'pending removal requires exactly one usable controller' {
    $manifest = [pscustomobject]@{ files = [pscustomobject]@{
      'driver/usbip2_ude.sys' = [pscustomobject]@{ sha256 = 'fixture' }
      'driver/usbip2_filter.sys' = [pscustomobject]@{ sha256 = 'fixture' }
    } }
    & $module {
      $script:Problems = @()
      function script:Get-UsbipNodes {
        for ($i = 0; $i -lt $script:Problems.Count; $i++) { [pscustomobject]@{ InstanceId = [string]$i } }
      }
      function script:Get-PnpDeviceProperty {
        param($InstanceId, $KeyName, $ErrorAction)
        [pscustomobject]@{ Data = $script:Problems[[int]$InstanceId] }
      }
      function script:Get-ItemProperty { param($LiteralPath, $ErrorAction); [pscustomobject]@{ ImagePath = 'fixture.sys' } }
      function script:Get-FileHash { param($LiteralPath, $Algorithm); [pscustomobject]@{ Hash = 'fixture' } }
    }
    foreach ($case in @(
      @{ Problems = @(21, 22); Expected = $false },
      @{ Problems = @(21, 0); Expected = $true },
      @{ Problems = @(14, 21); Expected = $true },
      @{ Problems = @(21, 0, 0); Expected = $false },
      @{ Problems = @(21, 21); Expected = $false },
      @{ Problems = @(21); Expected = $false }
    )) {
      & $module { param($codes); $script:Problems = @($codes) } $case.Problems
      $result = Test-UsbipReady $payload $manifest -External -AllowPendingNodes
      Require ($result -eq $case.Expected) "unexpected readiness for problem codes $($case.Problems -join ',')"
    }
    & $module { $script:Problems = @(21, 0) }
    Require (-not (Test-UsbipReady $payload $manifest -External)) 'strict readiness accepted multiple nodes'
  }
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  if ($env:OS -eq 'Windows_NT') {
    Check 'native removal declaration compiles and rejects an unknown instance' {
      $rejected = $false
      try { $null = Remove-UsbipAbsentNode 'ROOT\USBIP_NONEXISTENT_TEST\0000' } catch {
        if (-not ('UsbipReplace.DeviceRemoval' -as [type])) { throw }
        $rejected = $true
      }
      Require $rejected 'unknown instance unexpectedly succeeded'
    }
    Check 'detach task keeps LocalService and shutdown event triggers' {
      $taskName = 'USBIP-package-test-' + [guid]::NewGuid().ToString('N')
      & $module { param($name); $script:DetachTask = $name } $taskName
      try {
        Set-UsbipDetachTask $payload
        $scheduler = New-Object -ComObject Schedule.Service
        $scheduler.Connect()
        $definition = $scheduler.GetFolder('\').GetTask($taskName).Definition
        $principal = $definition.Principal.UserId
        $sid = if ($principal -like 'S-1-*') { $principal } else {
          (New-Object Security.Principal.NTAccount($principal)).Translate([Security.Principal.SecurityIdentifier]).Value
        }
        Require ($sid -eq 'S-1-5-19') "task service identity changed: $sid"
        Require ($definition.Principal.RunLevel -eq 0) 'task needlessly elevated'
        Require ($definition.Triggers.Count -eq 1) 'shutdown event trigger missing'
        $query = $definition.Triggers.Item(1).Subscription
        Require ($query.Contains('EventID=109') -and $query.Contains('EventID=1074')) 'shutdown event subscription incomplete'
        Require ($definition.Actions.Item(1).Arguments -eq 'detach --all=closeonly') 'detach action changed'
      } finally {
        Set-UsbipDetachTask $payload -Remove
        & $module { $script:DetachTask = 'USBip Detach All On Reboot Or Shutdown' }
      }
    }
  } else {
    $skipped++
    Write-Host 'SKIP detach task OS registration: requires Windows'
  }
  & $module {
    function script:Get-PnpDevice {
      param([switch]$PresentOnly, $ErrorAction)
      # Observed on Windows 11: an explicit -PresentOnly:$false returns only non-present devices, not all of them.
      if ($PSBoundParameters.ContainsKey('PresentOnly') -and -not $PresentOnly) { return }
      [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
      [pscustomobject]@{ InstanceId = 'ROOT\UNRELATED\0001' }
    }
    function script:Get-PnpDeviceProperty {
      param($InstanceId, $KeyName, $ErrorAction)
      [pscustomobject]@{ Data = $(if ($InstanceId -eq 'ROOT\USB\0000') { @('ROOT\USBIP_WIN2\UDE') } else { @('other') }) }
    }
  }
  Check 'upstream root instance is matched through its hardware ID' {
    $nodes = @(Get-UsbipNodes)
    Require ($nodes.Count -eq 1 -and $nodes[0].InstanceId -eq 'ROOT\USB\0000') 'hardware ID was confused with instance ID'
  }
  Check 'absent nodes are found without passing -PresentOnly:$false' {
    $nodes = @(Get-UsbipNodes -IncludeAbsent)
    Require ($nodes.Count -eq 1 -and $nodes[0].InstanceId -eq 'ROOT\USB\0000') 'uninstall would skip devnode remove'
  }
  Check 'replacement removes only absent matching controllers and preserves reboot result' {
    $hostDir = Join-Path $scratch 'node-host'
    New-Item -ItemType Directory -Path (Join-Path $hostDir 'scripts') -Force | Out-Null
    & $module {
      $script:RemovedNodes = [Collections.Generic.List[string]]::new()
      function script:Get-PnpDevice {
        param([switch]$PresentOnly, $InstanceId, $ErrorAction)
        if ($InstanceId) { return }
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
        if (-not $PresentOnly) {
          [pscustomobject]@{ InstanceId = 'ROOT\USB\0001' }
          [pscustomobject]@{ InstanceId = 'ROOT\UNRELATED\0002' }
        }
      }
      function script:Get-PnpDeviceProperty {
        param($InstanceId, $KeyName, $ErrorAction)
        [pscustomobject]@{ Data = $(if ($InstanceId -like 'ROOT\USB\*') { @('ROOT\USBIP_WIN2\UDE') } else { @('other') }) }
      }
      function script:Remove-UsbipAbsentNode { param($InstanceId); $script:RemovedNodes.Add($InstanceId); return $true }
    }
    Remove-UsbipAbsentLegacyNodes $hostDir
    $removed = @(& $module { $script:RemovedNodes.ToArray() })
    Require ($removed.Count -eq 1 -and $removed[0] -eq 'ROOT\USB\0001') 'wrong device selected for removal'
    Require ((Get-UsbipRestartCode) -eq 3010) 'node removal reboot request was lost'
    Require ((Get-Content -Raw (Join-Path $hostDir 'scripts\usbip-replace-nodes.log')).Contains('ROOT\USB\0001')) 'removed instance was not logged'
  }
  Check 'removal continues when the log cannot be written' {
    $hostDir = Join-Path $scratch 'node-host'
    & $module {
      function script:Add-Content { throw 'simulated log failure' }
      $script:RemovedNodes.Clear()
    }
    $warnings = @(Remove-UsbipAbsentLegacyNodes $hostDir 3>&1)
    Require (@(& $module { $script:RemovedNodes.ToArray() }).Count -eq 1) 'device removal did not complete'
    Require (@($warnings | Where-Object { $_ -is [System.Management.Automation.WarningRecord] -and $_.Message -like '*log write failed*' }).Count -eq 1) 'log failure did not emit a warning'
  }
  Check 'device removal errors still propagate' {
    $hostDir = Join-Path $scratch 'node-host'
    & $module { function script:Remove-UsbipAbsentNode { throw 'simulated device removal failure' } }
    $rejected = $false
    try { Remove-UsbipAbsentLegacyNodes $hostDir } catch { $rejected = $_.Exception.Message -like '*device removal failure*' }
    Require $rejected 'device removal failure was swallowed'
  }
  # Restore module state and the basic PnP fixtures for subsequent checks.
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  & $module {
    function script:Get-PnpDevice {
      param([switch]$PresentOnly, $ErrorAction)
      [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
      [pscustomobject]@{ InstanceId = 'ROOT\UNRELATED\0001' }
    }
    function script:Get-PnpDeviceProperty {
      param($InstanceId, $KeyName, $ErrorAction)
      [pscustomobject]@{ Data = $(if ($InstanceId -eq 'ROOT\USB\0000') { @('ROOT\USBIP_WIN2\UDE') } else { @('other') }) }
    }
  }
  & $module {
    function script:Get-UsbipOwnership { [pscustomobject]@{ ownership = 'managed' } }
    $script:Calls = [Collections.Generic.List[string]]::new()
    $script:FailDelete = $false
    function script:Set-UsbipDetachTask { param($Root, [switch]$Remove); $script:Calls.Add('task-remove') }
    function script:Get-UsbipOemPackages {
      @([pscustomobject]@{Driver = 'oem10.inf'}, [pscustomobject]@{Driver = 'oem11.inf'})
    }
    function script:Invoke-UsbipCommand {
      param($File, $Arguments)
      $script:Calls.Add(($Arguments -join ' '))
      if ($script:FailDelete -and $Arguments -contains 'oem10.inf') { throw 'simulated first package removal failure' }
    }
  }
  # File-system receipt location avoids all real registry writes on every OS.
  $receipt = Join-Path $scratch 'receipt'
  & $module { param($key); $script:RecordKey = $key } $receipt
  $env:SystemRoot = if ($env:SystemRoot) { $env:SystemRoot } else { $scratch }
  Check 'cleanup continues after a package command fails' {
    & $module { $script:FailDelete = $true }
    $rejected = $false
    try { Remove-UsbipPackage $payload } catch { $rejected = $true }
    Require $rejected 'failed cleanup reported success'
    $calls = @(& $module { $script:Calls.ToArray() })
    Require ($calls -contains '/delete-driver oem11.inf /uninstall /force') 'second driver was not removed'
    Require (Test-Path -LiteralPath (Join-Path $payload 'devnode.exe')) 'recovery tool was deleted'
  }
  Check 'uninstall keeps recovery tools until hub verification completes' {
    & $module { $script:FailDelete = $false }
    Remove-UsbipPackage $payload -KeepFiles
    Require (Test-Path -LiteralPath (Join-Path $payload 'devnode.exe')) 'recovery tool removed before hub verification'
    $null = Read-UsbipManifest $payload
  }
  Check 'cleanup removes only receipt members and preserves unrelated files' {
    & $module { $script:FailDelete = $false }
    [IO.File]::WriteAllText((Join-Path $payload 'unrelated.txt'), 'keep')
    Remove-UsbipPackage $payload
    Require (Test-Path -LiteralPath (Join-Path $payload 'unrelated.txt')) 'unrelated file was deleted'
    Require (-not (Test-Path -LiteralPath (Join-Path $payload 'payload.json'))) 'receipt remains after successful cleanup'
  }
  Check 'external cleanup helpers never reach OS mutations or upstream uninstallers' {
    & $module {
      function script:Get-UsbipOwnership { [pscustomobject]@{ ownership = 'external' } }
      function script:Get-UsbipLegacyEntries { throw 'External upstream uninstaller must not be queried for removal' }
      function script:Set-UsbipDetachTask { throw 'External task must not be changed' }
    }
    Remove-UsbipLegacy $payload $scratch
    Remove-UsbipPackage $payload
  }
  Check 'confirmed legacy ownership uses the registered upstream uninstaller once' {
    & $module {
      $script:LegacyReads = 0
      $script:UninstallCalls = 0
      function script:Get-UsbipOwnership { [pscustomobject]@{ ownership = 'legacy-owned' } }
      function script:Get-UsbipLegacyEntries {
        $script:LegacyReads++
        # The registry value as written by the real upstream installer, including its /LOG argument.
        if ($script:LegacyReads -eq 1) { [pscustomobject]@{ UninstallString = '"C:\USBip\unins001.exe" /LOG' } }
      }
      function script:Start-Process {
        param($FilePath, $ArgumentList, [switch]$Wait, [switch]$PassThru)
        if ($FilePath -ne 'C:\USBip\unins001.exe' -or ($ArgumentList -join ' ') -ne '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART') { throw 'Unexpected legacy uninstall command' }
        $script:UninstallCalls++
        [pscustomobject]@{ ExitCode = 0 }
      }
    }
    Remove-UsbipLegacy $payload $scratch
    Require ((& $module { $script:UninstallCalls }) -eq 1) 'Legacy uninstall count changed'
    Require ((Get-UsbipRestartCode) -eq 3010) 'Legacy takeover must report restart'
  }
  Check 'confirmed replacement removes the upstream package first, then installs the slim payload' {
    $source = Join-Path $scratch 'replace-payload'
    New-FixturePayload $source
    $scripts = Join-Path $scratch 'replace-scripts'
    New-Item -ItemType Directory -Path $scripts -Force | Out-Null
    foreach ($name in 'usbip-package.ps1', 'usbip-package-functions.psm1', 'usbip-package-ownership.psm1', 'usbip-roothub-guard.ps1') { [IO.File]::WriteAllText((Join-Path $scripts $name), 'fixture') }
    $hostRoot = Join-Path $scratch 'replace-host'
    $bundled = Join-Path $hostRoot 'scripts/usbip/USBip-0.9.8.1-x64.exe'
    New-Item -ItemType Directory -Path (Split-Path -Parent $bundled) -Force | Out-Null
    [IO.File]::WriteAllText($bundled, 'leftover upstream installer')
    & $module {
      $script:Order = [Collections.Generic.List[string]]::new()
      function script:Get-UsbipOwnership {
        param([string]$Root, [string]$HostRoot, [switch]$ConfirmedReplace)
        if ($ConfirmedReplace) { [pscustomobject]@{ ownership = 'legacy-owned' } } else { [pscustomobject]@{ ownership = 'external' } }
      }
      function script:Remove-UsbipLegacy {
        param([string]$Root, [string]$HostRoot, [switch]$ConfirmedReplace)
        if (-not $ConfirmedReplace) { throw 'the confirmation was not passed to the upstream removal' }
        $script:Order.Add('upstream-uninstall')
      }
      function script:Invoke-UsbipCommand { param($File, $Arguments); $script:Order.Add('driver:' + ($Arguments -join ' ')) }
      function script:Set-UsbipDetachTask { param($Root, [switch]$Remove); $script:Order.Add('detach-task') }
      function script:New-ItemProperty { param($LiteralPath, $Name, $Value, $PropertyType, [switch]$Force); if ($Name -eq 'InstallLayout') { $script:Order.Add('receipt') } }
      function script:Test-UsbipReady { $true }
    }
    $root = Join-Path $scratch 'replace-root'
    Install-UsbipPackage $source $root $scripts $hostRoot -ConfirmedReplace
    $order = @(& $module { $script:Order.ToArray() })
    Require ($order[0] -eq 'upstream-uninstall') "upstream was not removed before anything was installed: $($order -join ' | ')"
    Require ($order.IndexOf('receipt') -gt 0 -and $order.IndexOf('receipt') -lt ($order | Where-Object { $_ -like 'driver:*' } | Select-Object -First 1 | ForEach-Object { $order.IndexOf($_) })) 'the receipt must exist before the first driver command'
    Require (@($order | Where-Object { $_ -like 'driver:*' }).Count -eq 3 -and $order -contains 'detach-task') "slim install steps missing: $($order -join ' | ')"
    Require (-not (Test-Path -LiteralPath $bundled)) 'the leftover upstream installer was kept after the replacement'
    Require (Test-Path -LiteralPath (Join-Path $root 'usbip.exe')) 'slim tools were not copied'
  }
  Check 'a tampered payload stops a replacement before the upstream package is touched' {
    $source = Join-Path $scratch 'replace-payload-bad'
    New-FixturePayload $source
    [IO.File]::WriteAllText((Join-Path $source 'usbip.exe'), 'tampered')
    & $module { $script:Order.Clear() }
    $rejected = $false
    try { Install-UsbipPackage $source (Join-Path $scratch 'replace-root-bad') (Join-Path $scratch 'replace-scripts') (Join-Path $scratch 'replace-host') -ConfirmedReplace } catch { $rejected = $true }
    Require $rejected 'a tampered payload was installed'
    $order = @(& $module { $script:Order.ToArray() })
    Require ($order.Count -eq 0) "nothing may be removed before the payload verified: $($order -join ' | ')"
  }
  # usbip-slim-ms-pnp-property-20261208: a ROOT\* device may expose a property
  # object that carries no Data member, or vanish between the enumeration and the
  # query. Both used to throw out of Get-UsbipNodes and fail the entire install or
  # uninstall with "USB/IP cleanup incomplete".
  & $module {
    function script:Get-PnpDevice {
      param([switch]$PresentOnly, $ErrorAction)
      [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
      [pscustomobject]@{ InstanceId = 'ROOT\USB\0002' }
      [pscustomobject]@{ InstanceId = 'ROOT\USB\0003' }
    }
    function script:Get-PnpDeviceProperty {
      param($InstanceId, $KeyName, $ErrorAction)
      if ($InstanceId -eq 'ROOT\USB\0000') { return [pscustomobject]@{ Data = @('ROOT\USBIP_WIN2\UDE') } }
      if ($InstanceId -eq 'ROOT\USB\0002') { return [pscustomobject]@{ KeyName = $KeyName } }
      throw 'CmdletizationQuery_NotFound_DeviceID: no Win32_PnPEntity with that DeviceID'
    }
  }
  Check 'a node without a Data member is skipped instead of aborting the scan' {
    $nodes = @(Get-UsbipNodes)
    Require ($nodes.Count -eq 1 -and $nodes[0].InstanceId -eq 'ROOT\USB\0000') 'a property object without Data aborted the whole node scan'
  }
  Check 'a node that vanishes mid-scan is skipped instead of aborting the scan' {
    $nodes = @(Get-UsbipNodes -IncludeAbsent)
    Require ($nodes.Count -eq 1 -and $nodes[0].InstanceId -eq 'ROOT\USB\0000') 'a vanished device aborted the whole node scan'
  }
  Check 'cleanup names the failing stage together with its message' {
    & $module {
      function script:Get-UsbipOwnership { param([string]$Root, [string]$HostRoot, [switch]$ConfirmedReplace); [pscustomobject]@{ ownership = 'managed' } }
      function script:Set-UsbipDetachTask { param([string]$Root, [switch]$Remove); throw 'simulated detach failure' }
      function script:Get-UsbipNodes { param([switch]$IncludeAbsent, [switch]$RequireReadable) }
      function script:Get-UsbipOemPackages { }
      function script:Remove-UsbipFiles { param([string]$Root); throw 'files must not be removed after a failed cleanup stage' }
    }
    $message = $null
    try { Remove-UsbipPackage (Join-Path $scratch 'never-created') } catch { $message = $_.Exception.Message }
    Require ($message -like '*detach task: simulated detach failure*') "cleanup did not name the failing stage: $message"
  }
  # That check replaces script:Get-UsbipNodes with an empty stub and leaves it in
  # the module, which would let the checks below pass without ever scanning.
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  Check 'a cleanup asks for an explicit failure when the node scan is unreadable' {
    & $module {
      function script:Get-PnpDevice {
        param([switch]$PresentOnly, $ErrorAction)
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0004' }
      }
      function script:Get-PnpDeviceProperty { param($InstanceId, $KeyName, $ErrorAction); throw 'transient CIM failure' }
    }
    $failure = $null
    try { $null = @(Get-UsbipNodes -IncludeAbsent -RequireReadable) } catch { $failure = $_.Exception.Message }
    Require ($failure -like '*cannot read the hardware IDs of ROOT\USB\0004*') "an unreadable scan was reported as an empty node list: $failure"
  }
  Check 'a transient read failure never makes a live controller look absent' {
    & $module {
      function script:Get-PnpDevice {
        param([switch]$PresentOnly, $ErrorAction)
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
      }
      function script:Get-PnpDeviceProperty {
        param($InstanceId, $KeyName, $ErrorAction)
        if ($KeyName -ne 'DEVPKEY_Device_HardwareIds') { return [pscustomobject]@{ Data = 0 } }
        $script:HardwareIdCalls++
        # The first lookup fails, the next one succeeds, and the recheck fails too.
        if ($script:HardwareIdCalls -ne 2) { throw 'transient CIM failure' }
        return [pscustomobject]@{ Data = @('ROOT\USBIP_WIN2\UDE') }
      }
      $script:HardwareIdCalls = 0
      $script:Removed = [Collections.Generic.List[string]]::new()
      function script:Remove-UsbipAbsentNode { param([string]$InstanceId); $script:Removed.Add($InstanceId); $false }
    }
    Remove-UsbipAbsentLegacyNodes (Join-Path $scratch 'unreadable-host')
    $removed = @(& $module { $script:Removed.ToArray() })
    Require ($removed.Count -eq 0) "a transient read failure handed a live controller to removal: $($removed -join ', ')"
  }
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  Check 'an incomplete scan never reports ready' {
    & $module {
      function script:Get-PnpDevice {
        param([switch]$PresentOnly, $ErrorAction)
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0001' }
      }
      function script:Get-PnpDeviceProperty {
        param($InstanceId, $KeyName, $ErrorAction)
        if ($InstanceId -eq 'ROOT\USB\0001') { throw 'transient CIM failure' }
        if ($KeyName -eq 'DEVPKEY_Device_HardwareIds') { return [pscustomobject]@{ Data = @('ROOT\USBIP_WIN2\UDE') } }
        return [pscustomobject]@{ Data = 0 }
      }
      function script:Get-ItemProperty { param($LiteralPath, $ErrorAction); [pscustomobject]@{ ImagePath = '\SystemRoot\System32\drivers\usbip2_ude.sys' } }
      function script:Get-FileHash { param($LiteralPath, $Algorithm); [pscustomobject]@{ Hash = 'fixture-hash' } }
    }
    $manifest = [pscustomobject]@{ files = [pscustomobject]@{
      'driver/usbip2_ude.sys'    = [pscustomobject]@{ sha256 = 'fixture-hash' }
      'driver/usbip2_filter.sys' = [pscustomobject]@{ sha256 = 'fixture-hash' }
    } }
    # Both nodes are present, so skipping the unreadable one leaves exactly one
    # visible node: the shape Test-UsbipReady used to accept as healthy.
    $ready = Test-UsbipReady (Join-Path $scratch 'never-created') $manifest -External
    Require (-not $ready) 'a scan that skipped an unreadable node reported the package ready'
  }
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  $module = Import-Module (Join-Path $PSScriptRoot 'usbip-package-functions.psm1') -Force -PassThru -DisableNameChecking
  Check 'a controller that comes online before removal is left alone' {
    & $module {
      function script:Get-PnpDevice {
        param([switch]$PresentOnly, $InstanceId, $ErrorAction)
        if ($InstanceId) { $script:Rechecked.Add($InstanceId); return [pscustomobject]@{ InstanceId = $InstanceId } }
        if ($PresentOnly) { return [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' } }
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0000' }
        [pscustomobject]@{ InstanceId = 'ROOT\USB\0001' }
      }
      function script:Get-PnpDeviceProperty {
        param($InstanceId, $KeyName, $ErrorAction)
        [pscustomobject]@{ Data = @('ROOT\USBIP_WIN2\UDE') }
      }
      $script:Removed = [Collections.Generic.List[string]]::new()
      $script:Rechecked = [Collections.Generic.List[string]]::new()
      function script:Remove-UsbipAbsentNode { param([string]$InstanceId); $script:Removed.Add($InstanceId); $false }
    }
    Remove-UsbipAbsentLegacyNodes (Join-Path $scratch 'late-arrival-host')
    $removed = @(& $module { $script:Removed.ToArray() })
    $rechecked = @(& $module { $script:Rechecked.ToArray() })
    Require ($removed.Count -eq 0) "a controller that came online before removal was still handed to removal: $($removed -join ', ')"
    Require ($rechecked -contains 'ROOT\USB\0001') 'the recheck never ran, so the assertion above proves nothing'
  }
  Check 'cleanup keeps the recovery files when the node scan is unreadable' {
    $root = Join-Path $scratch 'unreadable-cleanup'
    New-Item -ItemType Directory -Path $root -Force | Out-Null
    foreach ($name in @('devnode.exe', 'notepad.exe', 'payload.json', 'usbip-package.ps1')) {
      Set-Content -LiteralPath (Join-Path $root $name) -Value 'fixture' -Encoding Ascii
    }
    & $module {
      function script:Get-UsbipOwnership { param([string]$Root, [string]$HostRoot, [switch]$ConfirmedReplace); [pscustomobject]@{ ownership = 'managed' } }
      function script:Set-UsbipDetachTask { param([string]$Root, [switch]$Remove) }
      function script:Get-UsbipOemPackages { }
      function script:Get-PnpDevice { param([switch]$PresentOnly, $ErrorAction); [pscustomobject]@{ InstanceId = 'ROOT\USB\0005' } }
      function script:Get-PnpDeviceProperty { param($InstanceId, $KeyName, $ErrorAction); throw 'transient CIM failure' }
    }
    $message = $null
    try { & $module { param($Target) Remove-UsbipPackage $Target } $root } catch { $message = $_.Exception.Message }
    Require ($message -like '*root node removal: cannot read the hardware IDs of ROOT\USB\0005*') "the summary never named the root node stage: $message"
    Require (Test-Path -LiteralPath (Join-Path $root 'devnode.exe')) 'the recovery tools were removed while the root node was still installed'
    Require (Test-Path -LiteralPath (Join-Path $root 'payload.json')) 'the receipt was removed while the root node was still installed'
  }
  Write-Host "USB/IP package regressions: $passed passed, $skipped skipped, 0 failed"
} finally {
  Remove-Module $module -Force
  if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force }
}
