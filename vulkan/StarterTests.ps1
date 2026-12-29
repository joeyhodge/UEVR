#requires -Version 7.0
param([Parameter(Mandatory)][string]$PackageRoot, [string]$Config='Release')
$ErrorActionPreference = 'Stop'
$assets = "$PackageRoot\vulkan-probe\$Config"
if (!(Select-String -LiteralPath "$PackageRoot\Start Satisfactory VR.cmd" -SimpleMatch -Quiet 'vulkan-probe\Release\Start-UEVRSatisfactoryVR.ps1')) {
    throw 'Package entry point does not reference the Release starter.'
}
foreach ($name in 'Start-UEVRSatisfactoryVR','Start-UEVRVulkanFactory','Start-UEVRVulkanOpenXR',
                  'Get-UEVRVulkanInventory','Confirm-UEVRVulkanCamera') {
    if (!(Test-Path -LiteralPath "$assets\$name.ps1" -PathType Leaf)) { throw "Missing packaged $name" }
}

# Exercise the shipped starter, but never the real game, launcher or OpenXR client.
$temp = [IO.Path]::GetTempPath()
$leaf = "UEVR starter $([guid]::NewGuid().ToString('N'))"
$root = Join-Path $temp $leaf
$scripts = "$root\vulkan-probe\Release"
$starter = "$scripts\Start-UEVRSatisfactoryVR.ps1"
$install = "$root\Games\Satisfactory"
$calls = [Collections.Generic.List[string]]::new()
$answers = [Collections.Generic.Queue[string]]::new()
function Read-Host { $answers.Dequeue() }
function Get-Process([string[]]$Name) {
    if ($running -and $Name -contains 'EpicGamesLauncher') { 'EpicGamesLauncher' }
}
function Get-ItemProperty { foreach ($folder in $records) { [pscustomobject]@{DisplayName='Satisfactory';InstallLocation=$folder} } }
function Expect([string]$sequence) {
    if (($calls -join ',') -cne $sequence -or $answers.Count) { throw "Expected '$sequence', got '$calls'" }
    $calls.Clear()
}
function Reject([string]$reason) {
    try { & $starter -CheckOnly } catch {
        if ($_.Exception.Message -notlike $reason) { throw }
        Expect ''
        return
    }
    throw "Expected rejection: $reason"
}
$local, $data, $runtime = $env:LOCALAPPDATA, $env:ProgramData, $env:XR_RUNTIME_JSON
$null = New-Item -Path $root -ItemType Directory
try {
    $env:LOCALAPPDATA = $env:ProgramData = $root
    $env:XR_RUNTIME_JSON = $null
    $null = [IO.Directory]::CreateDirectory($scripts)
    Copy-Item -LiteralPath "$assets\Start-UEVRSatisfactoryVR.ps1" -Destination $starter
    foreach ($part in 'Epic Games\Launcher\EpicGamesLauncher.exe', 'vulkan\Release\uevr-vulkan-openxr.exe',
        'bin\uevr\UEVRBackend.dll', 'vulkan-backend\Release\UEVRBackendVulkan.dll', 'vulkan-backend\Release\UEVRBackendVulkan.json',
        'vulkan-probe\Release\Get-UEVRVulkanInventory.ps1', 'vulkan-probe\Release\Confirm-UEVRVulkanCamera.ps1',
        'Games\Satisfactory\Engine\Binaries\Win64\FactoryGameEGS-Win64-Shipping.exe',
        'Old\Engine\Binaries\Win64\FactoryGameEGS-Win64-Shipping.exe') {
        $null = New-Item -Path "$root\$part" -ItemType File -Force
    }
    @'
[CmdletBinding(SupportsShouldProcess)]
param([string]$GameDirectory,[string]$Launcher,[switch]$OpenXRHost)
if (!$OpenXRHost -or $GameDirectory -ne $install -or $Launcher -ne "$root\Epic Games\Launcher\EpicGamesLauncher.exe") {
    throw 'Unexpected Factory arguments'
}
if ($WhatIfPreference) { $calls.Add('check'); return }
$calls.Add('launch')
[pscustomobject]@{ObserverSession='test-session'}
'@ | Set-Content -LiteralPath "$scripts\Start-UEVRVulkanFactory.ps1"
    @'
[CmdletBinding()]
param([string]$ObserverSession,[switch]$Headset,[switch]$ColorMatte)
if (!$Headset -or !$ColorMatte -or $ObserverSession -cne 'test-session') { throw 'Unexpected OpenXR arguments' }
$calls.Add('headset')
'@ | Set-Content -LiteralPath "$scripts\Start-UEVRVulkanOpenXR.ps1"
    $records = @($install, "$install\", "$root\missing")
    & $starter -CheckOnly
    Expect 'check'
    $running = $true
    $answers.Enqueue('Q')
    & $starter
    Expect ''
    $running = $false
    $answers.Enqueue('Q')
    & $starter
    Expect 'launch'
    $answers.Enqueue('')
    & $starter
    Expect 'launch,headset'
    $records += "$root\Old"
    Reject 'No unique Epic installation*'
    $answers.Enqueue('')
    & $starter
    Expect ''
    $answers.Enqueue('"' + $install + '"')
    $answers.Enqueue('')
    & $starter
    Expect 'launch,headset'
    Remove-Item -LiteralPath "$scripts\Confirm-UEVRVulkanCamera.ps1"
    Reject 'Missing *'
} finally {
    $env:LOCALAPPDATA, $env:ProgramData, $env:XR_RUNTIME_JSON = $local, $data, $runtime
    if ((Resolve-Path -LiteralPath $root).ProviderPath -eq [IO.Path]::GetFullPath((Join-Path $temp $leaf))) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
