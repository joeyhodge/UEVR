#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Simulator,
    [Parameter(Mandatory)][string]$ProbeLog,
    [uint64]$DeviceId,
    [uint64]$Generation,
    [switch]$SrgbControl,
    [switch]$MatchGameApi,
    [switch]$ReplayFrame,
    [switch]$SplitEmulatedEyes,
    [switch]$ImGuiOverlay,
    [switch]$GpuTransfer,
    [ValidateSet('packed','separate','viewport','sequential')][string]$EyeSource = 'packed',
    [switch]$MatchGameExtent,
    [switch]$Validate
)

$ErrorActionPreference = 'Stop'
if (!$GpuTransfer -and ($PSBoundParameters.ContainsKey('EyeSource') -or $MatchGameExtent)) {
    throw 'EyeSource and MatchGameExtent exercise synthetic transfers only; specify -GpuTransfer.'
}
if ($GpuTransfer -and (!$MatchGameApi -or !$Validate -or $ReplayFrame -or $SrgbControl)) {
    throw 'The two-device control requires -MatchGameApi -Validate and the original format, without replay.'
}
if ($ImGuiOverlay -and (!$MatchGameApi -or !$Validate -or $ReplayFrame)) {
    throw 'The ImGui control requires -MatchGameApi -Validate and synthetic eye images.'
}
if ($SplitEmulatedEyes -and !$ReplayFrame) { throw 'Split emulation requires -ReplayFrame.' }
if ($ReplayFrame -and (!$MatchGameApi -or !$Validate -or $SrgbControl)) {
    throw 'Replay requires -MatchGameApi -Validate with the original format.'
}
if (!$IsWindows -or ![Environment]::Is64BitProcess) { throw 'Use x64 PowerShell 7 on Windows.' }
$program = Get-Item -LiteralPath $Exe
$manifest = Get-Item -LiteralPath $Simulator
if ($program.PSIsContainer -or $program.Name -ne 'uevr-vulkan-simulator.exe') { throw 'Specify the standalone simulator test EXE.' }
if ($manifest.PSIsContainer -or $manifest.Name -ne 'openxr_simulator.json') { throw 'Specify the simulator runtime manifest.' }
$runtime = (Get-Content -Raw -LiteralPath $manifest.FullName | ConvertFrom-Json).runtime
if ($runtime.name -ne 'OpenXR Simulator' -or $runtime.library_path -ne '.\openxr_simulator.dll' -or
    !(Test-Path -LiteralPath (Join-Path $manifest.DirectoryName 'openxr_simulator.dll') -PathType Leaf)) {
    throw 'Expected the portable OpenXR Simulator runtime.'
}
if ($env:UEVR_VULKAN_PROBE -or $env:VK_INSTANCE_LAYERS -match 'VK_LAYER_UEVR_presentation_probe') {
    throw 'Start from a fresh shell outside the game probe.'
}

# Device IDs and generations are local to a single loader lifetime.
$lines = Get-Content -LiteralPath $ProbeLog
$presents = @(foreach ($line in $lines) {
    if ($line -cmatch '^event=present renderer=vulkan_wsi device=([1-9]\d*) generation=([1-9]\d*) image=\d+ family=\d+ index=\d+ result=0 scene=unverified$') {
        if ((!$DeviceId -or $DeviceId -eq [uint64]$Matches[1]) -and (!$Generation -or $Generation -eq [uint64]$Matches[2])) {
            [pscustomobject]@{ Device = $Matches[1]; Generation = $Matches[2] }
        }
    }
})
if ($presents.Count -ne 1) { throw 'Expected one successful present record. Select a single lifetime, -DeviceId and -Generation.' }
$id = $presents[0].Device
$gen = $presents[0].Generation
$adapters = @($lines -clike "event=adapter device=$id *")
$chains = @($lines -clike "event=chain device=$id generation=$gen *")
if ($adapters.Count -ne 1 -or $adapters[0] -cnotmatch ' uuid=([0-9a-f]{32})$') { throw 'No unique adapter UUID.' }
$uuid = $Matches[1]
if ($uuid -eq ('0' * 32) -or $chains.Count -ne 1 -or $chains[0] -cnotmatch ' format=(\d+) ') {
    throw 'Missing adapter identity or ambiguous swapchain format.'
}
$format = if ($SrgbControl) { '43' } else { $Matches[1] }
if ($GpuTransfer) {
    $controlExtent='1280x720'
    if ($MatchGameExtent) {
        if ($chains[0] -cnotmatch ' extent=([1-9][0-9]{2,3})x([1-9][0-9]{2,3}) format=64 colorspace=0 layers=1 ') {
            throw 'Expected one finite, single-layer SDR viewport.'
        }
        $w=[int]$Matches[1]
        $h=[int]$Matches[2]
        if ($w -lt 640 -or $w -gt 2048 -or ($w % 2) -or $h -lt 360 -or $h -gt 1152) {
            throw 'Unsupported packed game extent. Expected an even width and 640x360 through 2048x1152.'
        }
        $controlExtent="$($w)x$h"
    }
    if ($format -ne '64' -or @($lines -ceq "event=enabled device=$id external_memory_win32=1 external_semaphore_win32=1 timeline=enabled").Count -ne 1) {
        throw 'Expected format 64 and one device enabling opaque Win32 memory, semaphore and timeline features.'
    }
}
if ($format -notin '37','43','44','50','64','97') { throw "Untested color format $format." }

# The device's api field is the driver's ceiling, not the game's requested API.
$api = '1.2'
if ($MatchGameApi) {
    $devices = @($lines -clike "event=device device=$id *")
    if ($devices.Count -ne 1 -or $devices[0] -cnotmatch "^event=device device=$id instance=([1-9][0-9]*) ") {
        throw 'Missing or ambiguous Vulkan device-to-instance mapping.'
    }
    $instance = $Matches[1]
    $instances = @($lines -clike "event=instance id=$instance *")
    if ($instances.Count -ne 1 -or $instances[0] -cnotmatch "^event=instance id=$instance pid=[0-9]+ api=(1\.[1-4])\.[0-9]+ ") {
        throw 'Expected one matching game instance requesting Vulkan 1.1 through 1.4.'
    }
    $api = $Matches[1]
    Write-Host "Matching game instance $instance on device $id, generation $gen (Vulkan $api)."
}

$kind = 'synthetic stereo'
if ($ReplayFrame) {
    $kind = 'desktop replay'
    $frames = @($lines -clike "event=frame device=$id generation=$gen *")
    if ($frames.Count -ne 1 -or $frames[0] -cnotmatch " source=([1-9][0-9]*) extent=([0-9]+)x([0-9]+) format=$format bytes=([0-9]+) completion=device_idle scene=composite_candidate$") {
        throw 'Expected one completed desktop frame for the selected presentation chain.'
    }
    $source = $Matches[1]
    $width = [uint32]$Matches[2]
    $height = [uint32]$Matches[3]
    $bytes = [uint32]$Matches[4]
    $extent = "$($width)x$height"
    $snapshots = @($lines -ceq "event=snapshot device=$id generation=$gen source=$source recorded=1")
    if ($SplitEmulatedEyes) {
        $ueLog = Join-Path (Get-Item -LiteralPath $ProbeLog).DirectoryName 'unreal.log'
        $cmd = @(Select-String -LiteralPath $ueLog -Pattern 'LogInit: Command Line:')
        $seen = @($lines -cmatch "^event=slate_attachment device=$id generation=$gen source=$source view_id=[1-9][0-9]* order=tonemap_slate_copy scene=composite_candidate$")
        if (($width % 2) -or $cmd.Count -ne 1 -or $cmd[0].Line -notmatch '(?:^|\s)-emulatestereo(?:\s|$)' -or
            $cmd[0].Line -match 'StereoEmulationViews' -or $seen.Count -ne 1) {
            throw 'Split replay requires a matching labeled composite, even width and an explicit -emulatestereo launch.'
        }
    }
    if (!$width -or !$height -or $width -gt 4096 -or $height -gt 4096 -or $bytes -ne (4*$width*$height) -or
        $chains[0] -cnotlike "* extent=$extent *" -or $snapshots.Count -ne 1 -or
        ($lines -clike "event=device_lost device=$id *")) {
        throw 'Incomplete or inconsistent frame provenance.'
    }
    $file = Get-Item -LiteralPath "$ProbeLog.$id.$gen.vkf"
    if ($file.PSIsContainer -or $file.Length -ne (16 + $bytes)) { throw 'Unexpected frame length.' }
    $reader = [IO.BinaryReader]::new($file.OpenRead())
    try {
        if ($reader.ReadUInt32() -ne 0x31464b56 -or $reader.ReadUInt32() -ne $width -or
            $reader.ReadUInt32() -ne $height -or $reader.ReadUInt32() -ne [uint32]$format) {
            throw 'Frame header does not match the selected game image.'
        }
    } finally { $reader.Dispose() }
}
$dir = Join-Path $env:LOCALAPPDATA "UEVR\VulkanProbes\sim-$([guid]::NewGuid().ToString('N'))"
$null = New-Item -ItemType Directory -Path $dir
Write-Host "Simulator diagnostics: $dir"
$start = [Diagnostics.ProcessStartInfo]::new($program.FullName)
$start.WorkingDirectory = $dir
$start.UseShellExecute = $false
$start.WindowStyle = 'Hidden'
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$start.ArgumentList.Add($uuid)
$start.ArgumentList.Add($format)
if ($MatchGameApi) { $start.ArgumentList.Add($api) }
if ($GpuTransfer -and $ImGuiOverlay) { $start.ArgumentList.Add('gpu-overlay') }
elseif ($ImGuiOverlay) { $start.ArgumentList.Add('overlay') }
elseif ($GpuTransfer) { $start.ArgumentList.Add('gpu-transfer') }
if ($ReplayFrame) {
    if ($SplitEmulatedEyes) { $start.ArgumentList.Add('split-emulated') }
    else { $start.ArgumentList.Add('replay') }
    $start.Environment['UEVR_VULKAN_REPLAY_FILE'] = $file.FullName
}
$start.Environment['XR_RUNTIME_JSON'] = $manifest.FullName
$start.Environment['SIMXR_DATA_DIR'] = $dir
if ($GpuTransfer) {
    $start.Environment['UEVR_VULKAN_TEST_SOURCE'] = $EyeSource.ToLowerInvariant()
    $start.Environment['UEVR_VULKAN_TEST_EXTENT'] = $controlExtent
}
if ($Validate) {
    if ($GpuTransfer) { $start.Environment['VK_LAYER_VALIDATE_SYNC'] = '1' }
    $start.Environment['VK_INSTANCE_LAYERS'] = 'VK_LAYER_KHRONOS_validation'
    $start.Environment['VK_LOADER_DEBUG'] = 'error,warn,layer'
}
$process = [Diagnostics.Process]::Start($start)
try {
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (!$process.WaitForExit(120000)) {
        $process.Kill()
        throw 'Standalone simulator test timed out.'
    }
    $stdout.Result | Set-Content -LiteralPath "$dir\stdout.log"
    $stderr.Result | Set-Content -LiteralPath "$dir\stderr.log"
    Write-Host $stdout.Result
    if ($process.ExitCode -ne 0 -or $stdout.Result -notmatch 'Simulator teardown complete') {
        throw "Simulator test failed ($($process.ExitCode)). See $dir."
    }
    if ($MatchGameApi -and ($stdout.Result -split '\r?\n') -cnotcontains "Vulkan instance API requested: $api") {
        throw 'Simulator test did not confirm the requested game API.'
    }
    $expectedDevices = if ($GpuTransfer) { 2 } else { 1 }
    if ($Validate -and [regex]::Matches($stderr.Result,'Inserted device layer "VK_LAYER_KHRONOS_validation"').Count -lt $expectedDevices) {
        throw "Khronos validation was not confirmed on $expectedDevices device(s). Check Vulkan SDK and loader discovery."
    }
    if (($stdout.Result + $stderr.Result) -match 'Validation (Error|Warning)|VUID-') { throw 'Vulkan validation reported a problem.' }
    $status = Get-Content -Raw -LiteralPath "$dir\flicker_status.json" | ConvertFrom-Json
    # flicker_status.json can lag the final frame. Check both independent counts.
    if ($ReplayFrame) {
        $expected = if ($SplitEmulatedEyes) {
            'Verified first projection: distinct left and right images match their original desktop halves'
        } else {
            'Verified first projection: both acquired images match the desktop bytes'
        }
        $output = $stdout.Result -split '\r?\n'
        if ($output -cnotcontains "desktop replay extent=$extent format=$format bytes=$bytes" -or $output -cnotcontains $expected) {
            throw 'Simulator did not verify the selected desktop image in both swapchains.'
        }
    }
    if ($stdout.Result -notmatch "(?m)^submitted (\d+) $kind frames\r?$") {
        throw 'Missing completed projection count.'
    }
    $submitted = [int]$Matches[1]
    $confirmed = [int]$status.projectionSubmissions
    if ($GpuTransfer -and ($stdout.Result -notmatch '(?m)^GPU handoff verified=90 planes=3 readback_bytes=2160\r?$' -or
        $stdout.Result -notmatch "(?m)^Synthetic packed extent=$controlExtent\r?$" -or
        $stdout.Result -notmatch "(?m)^Synthetic eye source=$EyeSource verified=90\r?$")) {
        throw 'Incomplete GPU handoff or projection/quad verification.'
    }
    if ($ImGuiOverlay -or $GpuTransfer) {
        $ui=Get-Content -Raw -LiteralPath "$dir\ui_flicker_status.json" | ConvertFrom-Json
        if ($submitted -ne 90 -or ($ImGuiOverlay -and $stdout.Result -notmatch '(?m)^ImGui verified alpha/clear/input=90\r?$') -or
            $status.lastLayerCount -ne 2 -or $status.anomalyCount -ne 0 -or $status.failedPaints -ne 0 -or
            $ui.pid -ne $process.Id -or $ui.quadSubmittedFrames -lt 60 -or
            $ui.freshCompositions -ne $ui.quadSubmittedFrames -or $ui.missingAfterProjection -ne 0 -or
            $ui.lastQuadLayers -ne 1 -or $ui.compositionFailures -ne 0 -or $ui.anomalyCount -ne 0) {
            throw "Incomplete projection / quad evidence. Inspect $dir."
        }
    }
    if ($ReplayFrame -and ($submitted -ne 90 -or $status.anomalyCount -ne 0 -or $status.failedPaints -ne 0)) {
        throw ("Desktop replay failed after byte verification: submitted=$submitted anomalies=$($status.anomalyCount) " +
               "failedPaints=$($status.failedPaints) reason=$($status.lastReason). Inspect the local simulator diagnostics.")
    }
    if ($status.pid -ne $process.Id -or $confirmed -lt 60 -or $confirmed -gt $submitted -or
        $status.totalSubmissions -ne $confirmed -or $status.missingProjectionSubmissions -ne 0 -or
        $status.projectionPresenceTransitions -ne 0) {
        throw "Simulator did not confirm at least 60 uninterrupted projections (sampled $confirmed of $submitted)."
    }
    Write-Host "Verified Vulkan $kind, format $format. Runtime sampled $confirmed of $submitted projections."
    if ($SplitEmulatedEyes) { Write-Host 'Offline desktop halves only. No live stereo, head tracking or UI separation.' }
    elseif ($ReplayFrame) { Write-Host 'One flat desktop image in both eyes, not live gameplay or stereo.' }
    else { Write-Host 'No game pixels were read.' }
} finally {
    $process.Dispose()
}
