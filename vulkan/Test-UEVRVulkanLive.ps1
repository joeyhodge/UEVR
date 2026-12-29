#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Consumer,
    [Parameter(Mandatory)][string]$Simulator,
    [Parameter(Mandatory)][string[]]$ArgumentList,
    [string]$ControlDirectory,
    [switch]$Tracking,
    [switch]$ExerciseTracking,
    [switch]$SampleTransfer,
    [switch]$ImGuiOverlay,
    [switch]$GpuMailbox,
    [switch]$BackendLayer,
    [switch]$EngineStereo,
    [switch]$PropagateAlpha,
    [switch]$NoRenderAhead,
    [switch]$TranslucentPreview,
    [ValidateRange(0,50)][int]$DelaySeconds = 0
)
$ErrorActionPreference = 'Stop'
if ($ExerciseTracking -and !$Tracking) { throw 'ExerciseTracking requires Tracking.' }
if ($GpuMailbox -and (!$Tracking -or !$ImGuiOverlay -or !$SampleTransfer)) {
    throw 'GpuMailbox requires -Tracking -ImGuiOverlay -SampleTransfer.'
}
if ($TranslucentPreview -and !$GpuMailbox) { throw 'TranslucentPreview requires -GpuMailbox.' }
if ($BackendLayer -and !$GpuMailbox) { throw 'BackendLayer requires the tracked GPU mailbox.' }
if (($PropagateAlpha -or $NoRenderAhead) -and !$BackendLayer) { throw 'CVar comparisons require the isolated backend fixture.' }
if (!$IsWindows -or ![Environment]::Is64BitProcess) { throw 'Use x64 PowerShell 7 on Windows.' }
$program = Get-Item -LiteralPath $Consumer
$manifest = Get-Item -LiteralPath $Simulator
$runtime = (Get-Content -Raw -LiteralPath $manifest.FullName | ConvertFrom-Json).runtime
if ($manifest.Name -ne 'openxr_simulator.json' -or $runtime.name -ne 'OpenXR Simulator' -or
    $runtime.library_path -ne '.\openxr_simulator.dll' -or $program.Name -ne 'uevr-vulkan-simulator.exe' -or
    !(Test-Path -LiteralPath (Join-Path $manifest.DirectoryName 'openxr_simulator.dll') -PathType Leaf)) {
    throw 'Use the manual Vulkan test executable and portable OpenXR Simulator manifest.'
}
if ($env:UEVR_VULKAN_BACKEND_LAYER -or $env:UEVR_VULKAN_PROBE -or $env:UEVR_VULKAN_LIVE -or
    $env:VK_INSTANCE_LAYERS -match 'VK_LAYER_UEVR_') {
    throw 'Use a fresh shell outside the game probe.'
}
$nonce = [Guid]::NewGuid().ToString('N')
$dir = Join-Path $env:LOCALAPPDATA "UEVR\VulkanProbes\live-$nonce"
$null = New-Item -ItemType Directory -Path $dir
Write-Host "Live simulator: $dir"
$start = [Diagnostics.ProcessStartInfo]::new($program.FullName)
$start.WorkingDirectory = $dir
$start.UseShellExecute = $false
$start.WindowStyle = 'Hidden'
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$modeArg='--live'
if ($ImGuiOverlay) { $modeArg+='-ui' }
if ($SampleTransfer) { $modeArg+='-sampled' }
$start.ArgumentList.Add($modeArg)
$start.Environment['XR_RUNTIME_JSON'] = $manifest.FullName
$start.Environment['SIMXR_DATA_DIR'] = $dir
$start.Environment['UEVR_VULKAN_LIVE'] = $nonce
$null = $start.Environment.Remove('UEVR_VULKAN_GPU')
$null = $start.Environment.Remove('UEVR_VULKAN_ALPHA')
if ($TranslucentPreview) { $start.Environment['UEVR_VULKAN_ALPHA']='1' }
if ($GpuMailbox) {
    $start.Environment['UEVR_VULKAN_GPU']='1'
    $start.Environment['VK_LAYER_VALIDATE_SYNC']='1'
}
$null = $start.Environment.Remove('UEVR_VULKAN_TRACK')
if ($Tracking) { $start.Environment['UEVR_VULKAN_TRACK'] = '1' }
$start.Environment['VK_INSTANCE_LAYERS'] = 'VK_LAYER_KHRONOS_validation'
$start.Environment['VK_LOADER_DEBUG'] = 'error,warn,layer'
$map = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateNew("Local\UEVR_Vulkan_$nonce", 20MB)
$process = $null
try {
    $process = [Diagnostics.Process]::Start($start)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    try {
        $options = @{
            Exe=$Exe; ArgumentList=$ArgumentList; LiveChannel=$nonce; DelaySeconds=$DelaySeconds
            LiveControlDirectory=$ControlDirectory; Tracking=$Tracking; ExerciseTracking=$ExerciseTracking
            GpuMailbox=$GpuMailbox; BackendLayer=$BackendLayer; EngineStereo=$EngineStereo
            PropagateAlpha=$PropagateAlpha; NoRenderAhead=$NoRenderAhead
        }
        & "$PSScriptRoot\Start-UEVRVulkanProbe.ps1" -Unreal -Vulkan -TraceTransfers -TraceSlate @options
    } finally {
        if (!$process.WaitForExit(3000)) {
            # Only the test consumer started here; never stop the game or runtime service.
            $process.Kill()
            $process.WaitForExit()
        }
        $stdout.Result | Set-Content -LiteralPath "$dir\stdout.log"
        $stderr.Result | Set-Content -LiteralPath "$dir\stderr.log"
        Write-Host $stdout.Result
    }
    $kind = if ($Tracking) { 'tracked' } else { 'emulated' }
    $checks = if ($SampleTransfer) { 7 } else { 90 }
    $mode = if ($SampleTransfer) { 'sampled' } else { 'full' }
    if ($process.ExitCode -ne 0 -or $stdout.Result -notmatch 'Simulator teardown complete' -or
        $stdout.Result -notmatch "(?m)^submitted 90 live $kind frames\r?$" -or
        ($ImGuiOverlay -and $stdout.Result -notmatch '(?m)^ImGui verified alpha/clear/input=90\r?$') -or
        ($GpuMailbox -and $stdout.Result -notmatch '(?m)^Live GPU frames=90 cpu_pixel_mailbox_bytes=0 input_verification_bytes=[1-9]\d*\r?$') -or
        ($TranslucentPreview -and $stdout.Result -notmatch '(?m)^Translucent preview verified=[1-9]\d* fallback=\d+\r?$') -or
        ($ExerciseTracking -and $stdout.Result -notmatch '(?m)^tracking moved=[1-9]\d* returned=[1-9]\d*\r?$') -or
        $stdout.Result -notmatch "(?m)^transfer mode=$mode copies=90 readbacks=$checks readback_bytes=[1-9]\d*\r?$" -or
        $stdout.Result -notmatch "(?m)^live verified=$checks distinct=[1-9]\d* with_ui=[1-9]\d* ") {
        throw "Incomplete live scene / UI evidence. See $dir"
    }
    if ($stderr.Result -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"' -or
        ($stdout.Result + $stderr.Result) -match 'Validation (Error|Warning)|VUID-') {
        throw 'Missing or failed simulator Vulkan validation.'
    }
    $s = Get-Content -Raw -LiteralPath "$dir\flicker_status.json" | ConvertFrom-Json
    $ui = Get-Content -Raw -LiteralPath "$dir\ui_flicker_status.json" | ConvertFrom-Json
    if ($ui.pid -ne $process.Id -or $ui.quadSubmittedFrames -lt 60 -or
        $ui.freshCompositions -ne $ui.quadSubmittedFrames -or $ui.missingAfterProjection -ne 0 -or
        $ui.lastQuadLayers -ne 1 -or $ui.compositionFailures -ne 0 -or $ui.anomalyCount -ne 0) {
        throw "Unconfirmed UI layer. Inspect $dir\ui_flicker_status.json"
    }
    if ($s.pid -ne $process.Id -or $s.projectionSubmissions -lt 60 -or $s.projectionSubmissions -gt 90 -or
        $s.totalSubmissions -ne $s.projectionSubmissions -or $s.lastLayerCount -ne 2 -or $s.missingProjectionSubmissions -ne 0 -or
        $s.projectionPresenceTransitions -ne 0 -or $s.anomalyCount -ne 0 -or $s.failedPaints -ne 0) {
        throw "Simulator rejected live verification. Inspect $dir\flicker_status.json"
    }
    Write-Host "Verified live $kind stereo with a separate UI preview ($checks GPU checks). Simulator only; no physical HMD."
} finally {
    if ($process) { $process.Dispose() }
    $map.Dispose()
}
