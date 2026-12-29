#requires -Version 7.0
# One client, one target, no system OpenXR or Vulkan registration changes.
[CmdletBinding()]
param(
    [Parameter(Mandatory,ParameterSetName='Development')][string]$Exe,
    [Parameter(Mandatory,ParameterSetName='Development')][string[]]$ArgumentList,
    [Parameter(ParameterSetName='Development')][ValidateRange(0,50)][int]$DelaySeconds=0,
    [Parameter(Mandatory,ParameterSetName='Epic')][string]$ObserverSession,
    [switch]$Headset,
    [string]$Simulator,
    [ValidateRange(30,1800)][int]$Frames=300,
    [switch]$OpenMenu,
    [switch]$ColorMatte,
    [switch]$Timing,
    [switch]$ExerciseTracking,
    [switch]$VerifyDraw,
    [ValidateSet('Native','NativeFix','Synced',IgnoreCase=$false)][string]$RenderMode='Native',
    [switch]$Validation
)
$ErrorActionPreference='Stop'
if ($RenderMode -ne 'Native') { $VerifyDraw=$true }
if (!$IsWindows -or ![Environment]::Is64BitProcess -or
    $Headset.IsPresent -eq [bool]$Simulator -or
    ($Headset -and ($ExerciseTracking -or $PSBoundParameters.ContainsKey('Frames') -or $Validation -or $VerifyDraw -or $Timing))) {
    throw 'Select exactly one: -Headset, or -Simulator <portable manifest> for a bounded check.'
}
if ($env:XR_RUNTIME_JSON -or $env:VK_INSTANCE_LAYERS -or (Get-ChildItem Env:UEVR_VULKAN_*) -or
    (Get-Process uevr-vulkan-openxr,uevr-vulkan-simulator -ErrorAction SilentlyContinue)) {
    throw 'Run in a clean shell outside the game. A single OpenXR client is required.'
}
$config=Split-Path -Leaf $PSScriptRoot
$root=(Get-Item -LiteralPath "$PSScriptRoot\..\..").FullName
$Backend="$root\vulkan-backend\$config\UEVRBackendVulkan.dll"
$client=Get-Item -LiteralPath "$root\vulkan\$config\uevr-vulkan-openxr.exe"
if ((Get-FileHash -LiteralPath $Backend).Hash -ne
    (Get-FileHash -LiteralPath "$root\bin\uevr\UEVRBackend.dll").Hash) { throw 'Stale Vulkan backend copy.' }
$idGame=0
$AdapterUUID=$null
if ($ObserverSession) {
    $RequirePresentMarkers=$SlateFrames=$LiveSlate=$EngineStereo=$GpuMailbox=$true
    $RequireSlateSamples=$false
    . "$PSScriptRoot\Confirm-UEVRVulkanCamera.ps1"
    if (!(Select-String -LiteralPath $log -Quiet -SimpleMatch 'event=host_ready protocol=1')) {
        throw 'Launch Epic with Start-UEVRVulkanFactory.ps1 -OpenXRHost first.'
    }
} else {
    if (Get-Process UnrealGame -ErrorAction SilentlyContinue) { throw 'Close the previous Development fixture first.' }
    $AdapterUUID='-'
}
$nonce=[guid]::NewGuid().ToString('N')
$dir=Join-Path $env:LOCALAPPDATA "UEVR\VulkanProbes\openxr-$nonce"
$null=New-Item -ItemType Directory -Path $dir
Write-Host "OpenXR session: $dir"
$start=[Diagnostics.ProcessStartInfo]::new($client.FullName)
$start.WorkingDirectory=$dir
$start.UseShellExecute=$false
$start.WindowStyle='Hidden'
$start.RedirectStandardOutput=$true
$start.RedirectStandardError=$true
$m=$start.Environment
$m['UEVR_VULKAN_OPENXR']='1'
$m['UEVR_VULKAN_GPU']='1'
$m['UEVR_VULKAN_LIVE']=$nonce
if ($ColorMatte) { $m['UEVR_VULKAN_COLOR_MATTE']='1' }
if ($Headset) {
    $mode='--headset'
    $limit='0'
} else {
    $mode='--simulator'
    $limit="$Frames"
    $manifest=Get-Item -LiteralPath $Simulator
    $runtime=(Get-Content -LiteralPath $manifest.FullName -Raw | ConvertFrom-Json).runtime
    if ($manifest.Name -ne 'openxr_simulator.json' -or $runtime.name -ne 'OpenXR Simulator' -or
        $runtime.library_path -ne '.\openxr_simulator.dll' -or
        !(Test-Path -LiteralPath "$($manifest.DirectoryName)\openxr_simulator.dll")) {
        throw 'Use the portable OpenXR Simulator manifest.'
    }
    $m['XR_RUNTIME_JSON']=$manifest.FullName
    $m['SIMXR_DATA_DIR']=$dir
    if ($Timing) { $m['UEVR_VULKAN_TIMING']='1' }
    if ($VerifyDraw) { $m['UEVR_VULKAN_VERIFY_DRAW']='1' }
    if ($RenderMode -ne 'Native') { $m['UEVR_VULKAN_SPLIT']=$RenderMode }
    if ($Validation) {
        if (!(Test-Path -LiteralPath "$env:VULKAN_SDK\Bin\VkLayer_khronos_validation.json")) {throw 'Validation layer missing.'}
        $m['VK_LAYER_PATH']="$env:VULKAN_SDK\Bin"
        $m['VK_INSTANCE_LAYERS']='VK_LAYER_KHRONOS_validation'
        $m['VK_LOADER_DEBUG']='error,warn,layer'
        $m['VK_LAYER_VALIDATE_SYNC']='1'
    }
}
foreach ($a in $mode,"$idGame",$AdapterUUID,$limit,([string][int]$OpenMenu.IsPresent)) {$start.ArgumentList.Add($a)}
$map=[IO.MemoryMappedFiles.MemoryMappedFile]::CreateNew("Local\UEVR_Vulkan_$nonce",20MB)
$child=$lease=$dev=$null
try {
    $child=[Diagnostics.Process]::Start($start)
    $err=$child.StandardError.ReadToEndAsync()
    $hello=$child.StandardOutput.ReadLineAsync()
    if (!$hello.Wait(15000) -or $hello.Result -cne 'UEVR OpenXR mailbox ready') {throw 'OpenXR client startup failed.'}
    $stdout=$child.StandardOutput.ReadToEndAsync()
    if ($ObserverSession) {
        $lease=[IO.FileStream]::new($token,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,
            [IO.FileShare]::Read -bor [IO.FileShare]::Delete,4096,[IO.FileOptions]::DeleteOnClose)
        $lease.Write([Text.Encoding]::Unicode.GetBytes($nonce))
        $lease.Flush()
        $trigger=[Threading.EventWaitHandle]::OpenExisting("Local\UEVR_Vulkan_Camera_$idGame")
        try {
            if ($game[0].HasExited -or $trigger.WaitOne(0) -or !$trigger.Set()) {
                throw 'Satisfactory has exited or this one-shot camera listener was already claimed.'
            }
        } finally { $trigger.Dispose() }
    } else {
        $options=@{
            Exe=$Exe;ArgumentList=$ArgumentList;DelaySeconds=$DelaySeconds;LiveChannel=$nonce
            Tracking=$true;GpuMailbox=$true;BackendLayer=$true;EngineStereo=$true;OpenXRHost=$true
            AllowSplitViews=($RenderMode -ne 'Native')
        }
        $dev=& "$PSScriptRoot\Start-UEVRVulkanProbe.ps1" -Unreal -Vulkan -TraceTransfers -TraceSlate @options
        if ($dev -isnot [Diagnostics.Process]) {throw 'Expected a single Development process.'}
        $idGame=$dev.Id
    }
    Write-Host "Game PID $idGame. Do not inject. Insert toggles the headset panel; End with panel open stops VR."
    $stage=0
    while (!$child.WaitForExit(100)) {
        if ($ExerciseTracking -and $stage -lt 2) {
            try {
                $state=Get-Content -Raw -LiteralPath "$dir\runtime_status.json" | ConvertFrom-Json
            } catch {continue}
            if ($state.frame_count -lt @(15,55)[$stage] -or (Test-Path -LiteralPath "$dir\head_pose_command.json")) { continue }
            $pose=@{x=@(0.08,0)[$stage];y=1.7;z=0;yaw=@(0.20943951,0)[$stage];pitch=0;roll=0}
            $pose | ConvertTo-Json -Compress | Set-Content -LiteralPath "$dir\pose.tmp" -Encoding utf8NoBOM
            Rename-Item -LiteralPath "$dir\pose.tmp" -NewName 'head_pose_command.json'
            ++$stage
        }
    }
    $out=$stdout.Result
    Write-Host $out
    if ($child.ExitCode -ne 0 -or $out -notmatch "(?m)^UEVR Vulkan connected pid=$idGame " -or
        $out -notmatch '(?m)^OpenXR finished fresh=[1-9]\d* .* verification_bytes=0 lost=0\r?$') {
        throw "Incomplete headset session; inspect $dir"
    }
    if ($Simulator -and ($out -notmatch "(?m)^OpenXR finished fresh=$Frames " -or
        ($VerifyDraw -and $out -notmatch '(?m)^OpenXR viewport verified=[1-9]\d* refused=0 last_reason=0\r?$') -or
        ($RenderMode -ne 'Native' -and $out -notmatch "(?m)^OpenXR split mode=$RenderMode draws=[1-9]\d* calls=[1-9]\d*") -or
        ($ExerciseTracking -and $out -notmatch 'moved=[1-9]\d* returned=[1-9]\d*') -or
        ($OpenMenu -and $out -notmatch 'overlay=[1-9]\d* verification_bytes='))) {
        throw "Simulation checks failed: $dir"
    }
    if ($Validation -and ($err.Result -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"' -or
        ($out+$err.Result) -match 'Validation (Error|Warning)|VUID-')) {throw "Vulkan validation failed: $dir"}
    if ($Simulator) {
        if ($Timing -and ($out -notmatch '(?m)^OpenXR timing rows=[1-9]\d* dropped=0 ' -or
            !(Test-Path -LiteralPath "$dir\timing.csv" -PathType Leaf))) {
            throw "Missing or truncated timing report: $dir"
        }
        $scene=Get-Content -LiteralPath "$dir\flicker_status.json" -Raw | ConvertFrom-Json
        $hud=Get-Content -LiteralPath "$dir\ui_flicker_status.json" -Raw | ConvertFrom-Json
        if ($scene.pid -ne $child.Id -or $hud.pid -ne $child.Id -or
            !$scene.projectionSubmissions -or !$hud.quadSubmittedFrames -or
            $hud.missingAfterProjection -ne 0 -or $hud.compositionFailures -ne 0 -or
            $out -notmatch '(?m)^OpenXR teardown tracking=2 exited=0 timeout=0\r?$') {
            throw "Unverified stereo, quad composition or camera restoration: $dir"
        }
        if ($scene.missingProjectionSubmissions -ne 0 -or $out -notmatch '(?m)^OpenXR finished .* empty=0 ') {
            throw "Simulator detected a projection gap. Inspect stdout.log and flicker_status.json in $dir"
        }
        if ($scene.anomalyCount -or $hud.anomalyCount) {
            Write-Warning "Simulator flagged a visual incident. Check both eye images, optics and UI reports in $dir"
        }
    }
} finally {
    if ($lease) {$lease.Dispose()}
    if ($dev -is [Diagnostics.Process]) {$dev.Dispose()}
    if ($child) {
        if (!$child.HasExited) {
            # Interrupt only the private channel, never the game or launcher.
            $control=$map.CreateViewAccessor(0,8)
            try { $control.Write(4,[int]1) } finally { $control.Dispose() }
            $null=$child.WaitForExit(3000)
        }
        if ($child.HasExited -and $err) {$err.Result | Set-Content -LiteralPath "$dir\stderr.log"}
        if ($child.HasExited -and $stdout) {$stdout.Result | Set-Content -LiteralPath "$dir\stdout.log"}
        $child.Dispose()
    }
    $map.Dispose()
}
