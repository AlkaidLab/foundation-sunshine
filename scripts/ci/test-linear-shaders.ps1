# Check the linear conversion entry points with the same profiles and strictness as Sunshine.
$ErrorActionPreference = 'Stop'
$shaderDir = (Resolve-Path "$PSScriptRoot/../../src_assets/windows/assets/shaders/directx").Path
$sdk = Get-ItemPropertyValue 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' KitsRoot10
$fxc = Get-ChildItem "$sdk/bin/*/x64/fxc.exe" | Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1
if (!$fxc) { throw 'FXC from the Windows SDK is required.' }

$tempDir = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid()))
try {
    $flags = '/nologo', '/Ges', '/WX', '/I', $shaderDir, '/Fo', "$tempDir/test.cso"
    $entries = Get-ChildItem "$shaderDir/convert_*.hlsl" | Select-String -SimpleMatch '#include "include/convert_linear_base.hlsl"'
    if (!$entries) { throw 'No linear conversion entry points found.' }
    foreach ($entry in $entries) {
        $stage = if ($entry.Filename -match '_cs_') { 'cs' } elseif ($entry.Filename -match '_ps_') { 'ps' } else { throw "Unknown shader stage: $($entry.Filename)" }
        & $fxc.FullName @flags /T "${stage}_5_0" /E "main_$stage" $entry.Path
        if ($LASTEXITCODE) { throw "FXC failed for $($entry.Filename)." }
    }

    # A shared include must leave X3571 enabled for subsequent shader code.
    $probe = "$tempDir/probe.hlsl"
    Set-Content -LiteralPath $probe -Value @'
#include "include/convert_linear_base.hlsl"
float4 main_ps(float4 v : TEXCOORD0) : SV_Target { return pow(v, 0.45); }
'@
    $PSNativeCommandUseErrorActionPreference = $false
    $diagnostic = & $fxc.FullName @flags /T ps_5_0 /E main_ps $probe 2>&1 | Out-String
    if ($LASTEXITCODE -eq 0 -or $diagnostic -notmatch 'probe\.hlsl\(2,.*X3571') {
        throw "Expected FXC to reject the negative-base probe with X3571. $diagnostic"
    }
} finally {
    Remove-Item -LiteralPath "$tempDir/test.cso", "$tempDir/probe.hlsl" -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $tempDir.FullName
}

Write-Host "Verified $($entries.Count) linear shaders and the X3571 diagnostic."
exit 0
