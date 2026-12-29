#requires -Version 7.0
# Epic must be relaunched to inherit an explicit layer. No machine/user
# environment or loader registration. This does not start the camera.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][string]$GameDirectory,
    [switch]$CorrelatePresent,
    [switch]$SlateFrames,
    [switch]$EngineStereo,
    [switch]$GpuMailbox,
    [switch]$OpenXRHost,
    [switch]$AllowSplitViews,
    [string]$Launcher = "$env:LOCALAPPDATA\Epic Games\Launcher\EpicGamesLauncher.exe"
)
$ErrorActionPreference='Stop'
if ($AllowSplitViews -and !$OpenXRHost) {throw 'Split views require the isolated OpenXR host.'}
if ($OpenXRHost) {
    $CorrelatePresent=$SlateFrames=$EngineStereo=$GpuMailbox=$true
}
if ($EngineStereo -and !$SlateFrames) {throw 'Engine stereo needs the explicit frame test.'}
if ($GpuMailbox -and !$SlateFrames) {throw 'GPU transport needs the explicit frame test.'}
if ($SlateFrames -and !$CorrelatePresent) {throw 'The opt-in Slate frame check needs -CorrelatePresent.'}
$identity=& "$PSScriptRoot\Get-UEVRVulkanInventory.ps1" -GameDirectory $GameDirectory | ConvertFrom-Json
if ($identity.distribution -ne 'Epic') {throw 'Only the reviewed Epic build is supported.'}
$expected=@{
    Game='497a92a2-e7fd-dc28-e32c-46f7150177a9'
    Core='abb788aa-1d99-731c-7e99-1a1daf1e44ef'
    Engine='2d499561-bf78-37bf-c6de-08a068313915'
    RHI='726b50d2-5928-0541-950a-baee4fdf5c20'
    VulkanRHI='63b3824b-63ba-2a4e-d07d-1ef77f0a3497'
}
if ($CorrelatePresent) {
    $expected.SlateRHIRenderer='5bfd6122-e018-cf1f-1322-53da22e0336d'
}
foreach ($name in $expected.Keys) {
    $part=@($identity.modules | Where-Object module -eq $name)
    if ($part.Count -ne 1 -or $part[0].status -ne 'identified' -or $part[0].age -ne 1 -or
        $part[0].changelist -ne '588266' -or $part[0].guid -ne $expected[$name]) {
        throw "Unverified $name module. Check the inventory before testing."
    }
}
$bin=Get-Item -LiteralPath $GameDirectory
if (Test-Path -LiteralPath "$($bin.FullName)\Engine\Binaries\Win64") {
    $bin=Get-Item -LiteralPath "$($bin.FullName)\Engine\Binaries\Win64"
}
$target=Get-Item -LiteralPath "$($bin.FullName)\FactoryGameEGS-Win64-Shipping.exe"
$epic=Get-Item -LiteralPath $Launcher
$config=Split-Path -Leaf $PSScriptRoot
$layer=(Get-Item -LiteralPath "$PSScriptRoot\..\..\vulkan-backend\$config").FullName
$manifest=Get-Content -Raw -LiteralPath "$layer\UEVRBackendVulkan.json" | ConvertFrom-Json
if ($epic.Name -ne 'EpicGamesLauncher.exe' -or $manifest.layer.name -ne 'VK_LAYER_UEVR_vulkan_backend' -or
    $manifest.layer.library_path -ne '.\UEVRBackendVulkan.dll' -or
    (Test-Path -LiteralPath "$layer\UEVRVulkanCamera.test") -or
    (Get-FileHash -LiteralPath "$layer\UEVRBackendVulkan.dll").Hash -ne
    (Get-FileHash -LiteralPath "$PSScriptRoot\..\..\bin\uevr\UEVRBackend.dll").Hash) {
    throw 'Expected the launcher and a fresh, isolated backend layer build.'
}
if ($env:VK_INSTANCE_LAYERS -or (Get-ChildItem Env:UEVR_VULKAN_*)) {
    throw 'Use a clean test shell with no forced layers or previous UEVR session.'
}
if (!$PSCmdlet.ShouldProcess($epic.FullName,'Launch with Epic Satisfactory camera diagnostics')) {return}
if (Get-Process EpicGamesLauncher,FactoryGame* -ErrorAction SilentlyContinue) {
    throw 'Fully exit Epic from the tray and close Satisfactory first.'
}
$session=Join-Path $env:LOCALAPPDATA ('UEVR\VulkanProbes\factory-'+[guid]::NewGuid().ToString('N'))
$null=New-Item -ItemType Directory -Path $session
$start=[Diagnostics.ProcessStartInfo]::new($epic.FullName)
$start.WorkingDirectory=$epic.DirectoryName
$start.UseShellExecute=$false
$m=$start.Environment
$key=if($m['VK_LAYER_PATH']){'VK_LAYER_PATH'}else{'VK_ADD_LAYER_PATH'}
$m[$key]=@($layer,$m[$key] | Where-Object {$_}) -join ';'
$m['VK_INSTANCE_LAYERS']=$manifest.layer.name
foreach($key in 'PROBE','BACKEND_LAYER','FACTORY_CAMERA','CLASSIC','IMAGE_NAMES','TRANSFERS','TRACE_SLATE') {
    $m["UEVR_VULKAN_$key"]='1'
}
$m['UEVR_VULKAN_LOG_DIR']=$session
$m['UEVR_VULKAN_TARGET']=$target.FullName
if ($CorrelatePresent) {$m['UEVR_VULKAN_PRESENT_MARKERS']='1'}
if ($SlateFrames) {$m['UEVR_VULKAN_FACTORY_PLANES']='1'}
if ($EngineStereo) {$m['UEVR_VULKAN_ENGINE_STEREO']='1'}
if ($GpuMailbox) {$m['UEVR_VULKAN_FACTORY_GPU']='1'}
if ($OpenXRHost) {$m['UEVR_VULKAN_OPENXR']='1'}
if ($AllowSplitViews) {$m['UEVR_VULKAN_ALLOW_SPLIT']='1'}
$process=[Diagnostics.Process]::Start($start)
$process.Dispose()
Write-Warning 'Launch ONLY Satisfactory. Do not inject a second backend. Fully exit Epic after the check.'
[pscustomobject]@{ObserverSession=$session; Backend="$layer\UEVRBackendVulkan.dll"}
