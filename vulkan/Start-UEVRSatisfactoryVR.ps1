#requires -Version 7.0
[CmdletBinding()]
param([string]$GameDirectory, [switch]$CheckOnly)
$ErrorActionPreference = 'Stop'

function Find-EpicGame {
    # Installation records supply candidate folders only. Never run an
    # executable or command line named by a game manifest or uninstall key.
    $keys = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*',
        'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*',
        'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*'
    $roots = @(Get-ItemProperty -Path $keys -Name DisplayName,InstallLocation -ErrorAction SilentlyContinue |
        Where-Object DisplayName -eq 'Satisfactory' | ForEach-Object InstallLocation)
    $file = Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat'
    if (Test-Path -LiteralPath $file -PathType Leaf) {
        try {
            $entries = (Get-Content -LiteralPath $file -Raw | ConvertFrom-Json).InstallationList
            $roots += @($entries | Where-Object InstallLocation -Match '[\\/]Satisfactory[\\/]?$' |
                ForEach-Object InstallLocation)
        } catch { Write-Verbose 'Epic installation list unavailable.' }
    }
    $roots | Where-Object { $_ -is [string] -and $_ -match '^[a-z]:[\\/]' } |
        ForEach-Object { $_.TrimEnd('\','/') } | Sort-Object -Unique |
        Where-Object { Test-Path -LiteralPath "$_\Engine\Binaries\Win64\FactoryGameEGS-Win64-Shipping.exe" -PathType Leaf }
}

function Get-GameFolder {
    if ($GameDirectory) { return $GameDirectory }
    $candidates = @(Find-EpicGame)
    if ($candidates.Count -eq 1) { return $candidates[0] }
    if ($CheckOnly) { throw 'No unique Epic installation. Specify -GameDirectory.' }
    $folder = Read-Host 'Enter the Epic Satisfactory installation folder, or leave empty to cancel'
    if ($folder) { return $folder.Trim().Trim('"') }
}

if (!$IsWindows -or ![Environment]::Is64BitProcess) { throw 'Use 64-bit PowerShell 7 on Windows.' }
$base = [IO.Path]::GetFullPath("$PSScriptRoot\..\..")
foreach ($part in 'vulkan\Release\uevr-vulkan-openxr.exe', 'bin\uevr\UEVRBackend.dll',
    'vulkan-backend\Release\UEVRBackendVulkan.dll', 'vulkan-backend\Release\UEVRBackendVulkan.json',
    'vulkan-probe\Release\Start-UEVRVulkanFactory.ps1', 'vulkan-probe\Release\Start-UEVRVulkanOpenXR.ps1',
    'vulkan-probe\Release\Get-UEVRVulkanInventory.ps1', 'vulkan-probe\Release\Confirm-UEVRVulkanCamera.ps1') {
    if (!(Test-Path -LiteralPath (Join-Path $base $part) -PathType Leaf)) {
        throw "Missing $part. Extract the entire experimental ZIP without moving individual files."
    }
}
$launcher = @(
    "$env:LOCALAPPDATA\Epic Games\Launcher\EpicGamesLauncher.exe"
    "${env:ProgramFiles(x86)}\Epic Games\Launcher\Portal\Binaries\Win64\EpicGamesLauncher.exe"
    "$env:ProgramFiles\Epic Games\Launcher\Portal\Binaries\Win64\EpicGamesLauncher.exe"
) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if (!$launcher) { throw 'Epic Games Launcher not found. Steam is not supported by this test.' }
$game = Get-GameFolder
if (!$game) { return }
if ($game -notmatch '^[a-z]:[\\/]') { throw 'Select a local drive and folder, for example D:\Games\Satisfactory.' }
$options = @{ GameDirectory=$game; Launcher=$launcher; OpenXRHost=$true }
Write-Host "Satisfactory VR | Epic CL 588266 | Experimental Native stereo"
Write-Host "Game: $game"
if ($CheckOnly) {
    & "$PSScriptRoot\Start-UEVRVulkanFactory.ps1" @options -WhatIf
    Write-Host 'Installation checks passed. No game or runtime was started.'
    return
}
if ($env:XR_RUNTIME_JSON -or (Get-Process uevr-vulkan-openxr,uevr-vulkan-simulator -ErrorAction SilentlyContinue)) {
    throw 'Close other Vulkan test sessions and use the normal system OpenXR runtime.'
}
Write-Host 'Use a Vulkan-capable OpenXR headset. Do NOT run the normal UEVR injector.'
Write-Host 'Satisfactory can crash on exit even without UEVR. Use an offline test save.'
if (Get-Process EpicGamesLauncher,FactoryGame* -ErrorAction SilentlyContinue) {
    if ((Read-Host 'Close Satisfactory and fully exit Epic from the tray, then press Enter or Q to cancel') -ne '') { return }
}
$run = & "$PSScriptRoot\Start-UEVRVulkanFactory.ps1" @options
if (!$run.ObserverSession) { throw 'Epic did not start with the Vulkan backend.' }
try {
    Write-Host '1. In Epic, set Satisfactory launch options (no -emulatestereo):'
    Write-Host '   -vulkan -NoHMD -windowed -ResX=1280 -ResY=720'
    Write-Host '2. Start ONLY Satisfactory from this Epic session. Wait for two stable side-by-side views.'
    Write-Host '   Finish loading and resizing first. Leave this window open.'
    $answer = Read-Host '3. Press Enter to connect the headset, or Q to cancel'
    if ($answer -ne '') { return }
    Write-Host 'In game: Insert opens the VR panel. With it open, F5 recenters and End disconnects.'
    & "$PSScriptRoot\Start-UEVRVulkanOpenXR.ps1" -ObserverSession $run.ObserverSession -Headset -ColorMatte
} finally {
    Write-Host 'Exit Satisfactory and quit Epic from the tray. Restore your previous launch arguments.'
}
