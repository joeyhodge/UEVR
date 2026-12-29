#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Exe,
    [string[]]$ArgumentList = @(),
    [switch]$Unreal,
    [switch]$Vulkan,
    [switch]$ImageNames,
    [switch]$TraceTransfers,
    [switch]$TraceSlate,
    [switch]$TraceClassic,
    [string]$LiveChannel,
    [string]$LiveControlDirectory,
    [switch]$Tracking,
    [switch]$GpuMailbox,
    [switch]$BackendLayer,
    [switch]$EngineStereo,
    [switch]$OpenXRHost,
    [switch]$AllowSplitViews,
    [switch]$PropagateAlpha,
    [switch]$NoRenderAhead,
    [switch]$ExerciseTracking,
    [ValidateRange(0,50)][int]$DelaySeconds = 0,
    [ValidateRange(0,1000000)][int]$SnapshotAfter = 0,
    [switch]$VerifySmoke,
    [switch]$RuntimeOnly
)

$ErrorActionPreference = 'Stop'
if ($AllowSplitViews -and !$OpenXRHost) {throw 'Split views require the isolated OpenXR host.'}
if ($OpenXRHost -and (!$EngineStereo -or !$BackendLayer -or !$Tracking -or !$GpuMailbox -or
    !$LiveChannel -or $ExerciseTracking -or $SnapshotAfter -or $VerifySmoke)) {
    throw 'The OpenXR host needs a fresh verified Vulkan backend, engine stereo and GPU channel.'
}
if (!$IsWindows -or ![Environment]::Is64BitProcess) { throw 'Use x64 PowerShell 7 on Windows.' }
$program = Get-Item -LiteralPath $Exe
if ($TraceSlate -and (!$Unreal -or !$Vulkan -or !$TraceTransfers -or $VerifySmoke)) {
    throw 'Slate observations require -Unreal -Vulkan -TraceTransfers.'
}
if ($TraceClassic -and (!$TraceSlate -or $SnapshotAfter -or $LiveChannel)) {
    throw 'Classic observations require -TraceSlate and are incompatible with image tests.'
}
if ($SnapshotAfter -and (!$Unreal -or !$Vulkan -or !$TraceTransfers -or $VerifySmoke)) {
    throw 'Single-frame readback is only for explicit -Unreal -Vulkan -TraceTransfers Development tests.'
}
if ($SnapshotAfter -and $program.Name -match '(^|-)Shipping\.exe$') {
    throw 'Use a Development package for pixel capture, or omit -SnapshotAfter for metadata only.'
}
if ($program.PSIsContainer -or $program.Extension -ne '.exe') { throw 'Specify the actual Win64 executable.' }
if ($VerifySmoke -and ($program.Name -ne 'uevr-vulkan-smoke.exe' -or $Unreal -or $Vulkan)) {
    throw 'Use -VerifySmoke only with the bundled hardware exercise.'
}
if ($RuntimeOnly -and (!$VerifySmoke -or $ArgumentList.Count)) {
    throw 'RuntimeOnly is for the standalone -VerifySmoke exercise, never for a game.'
}
$layerDir = $PSScriptRoot
$library = 'UEVRVulkanProbe'
$layer = 'VK_LAYER_UEVR_presentation_probe'
if ($EngineStereo -and (!$BackendLayer -or ($ArgumentList -match 'emulatestereo|EnableStereoEmulation'))) {
    throw 'EngineStereo requires the isolated backend without a stereo override.'
}
if ($BackendLayer) {
    if (!$GpuMailbox -or !$Tracking -or !$LiveChannel -or $env:VK_INSTANCE_LAYERS -match 'VK_LAYER_UEVR_') {
        throw 'BackendLayer requires a fresh tracked GPU session with no other UEVR layer.'
    }
    $config = Split-Path -Leaf $PSScriptRoot
    $library = 'UEVRBackendVulkan'
    $layer = 'VK_LAYER_UEVR_vulkan_backend'
    $layerDir = (Get-Item -LiteralPath "$PSScriptRoot\..\..\vulkan-backend\$config").FullName
    if ((Get-FileHash -LiteralPath "$layerDir\$library.dll").Hash -ne
        (Get-FileHash -LiteralPath "$PSScriptRoot\..\..\bin\uevr\UEVRBackend.dll").Hash) {
        throw 'Stale layer copy. Rebuild uevr-vulkan-backend.'
    }
}
foreach ($name in "$library.dll","$library.json") {
    if (!(Test-Path -LiteralPath (Join-Path $layerDir $name) -PathType Leaf)) {
        throw "Missing $name. Run the script from the built test directory."
    }
}
if ($Vulkan -and ($ArgumentList -match '^[-/](dx1[12]|d3d1[12]|vulkan|opengl|nullrhi)(=|$)')) {
    throw 'Do not combine -Vulkan with a second RHI selection.'
}
if ($Unreal -and ($ArgumentList -match '^[-/](abslog|log)=')) {
    throw 'The -Unreal switch supplies its own fresh log path.'
}
$requested = @($ArgumentList -match '^[-/]sm[56]$')
if (($Tracking -and !$LiveChannel) -or ($ExerciseTracking -and !$Tracking)) {
    throw 'Tracking is only available in the live simulator fixture.'
}
if ($GpuMailbox -and (!$Tracking -or !$LiveChannel)) {
    throw 'GPU mailbox requires the tracked live Development fixture.'
}
if ($LiveChannel) {
    # Only the reviewed UE 5.8.4 Development fixture. Do not infer stereo
    # support in other games from a matching Vulkan API or engine version.
    if ($LiveChannel -cnotmatch '\A[0-9a-f]{32}\z' -or !$TraceSlate -or $SnapshotAfter -or
        $requested.Count -ne 1 -or (!$EngineStereo -and $ArgumentList -cnotcontains '-emulatestereo') -or
        $ArgumentList -notcontains '-NoHMD' -or $program.Name -ne 'UnrealGame.exe' -or
        (Get-FileHash -LiteralPath $program.FullName).Hash -ne '6712567B83BC3030E31783485AEACAB6B440D56CDB3420300124F5AA4F3D77B0') {
        throw 'Live transport requires the verified Development fixture and no snapshot.'
    }
}
if ($Unreal -and $requested.Count -gt 1) { throw 'Specify at most one of -sm5 and -sm6 per run.' }
if ($PropagateAlpha -or $NoRenderAhead) {
    $vars = @()
    if ($PropagateAlpha) { $vars += 'r.PostProcessing.PropagateAlpha=1' }
    if ($NoRenderAhead) { $vars += 'r.OneFrameThreadLag=0' }
    $queries = @($vars | ForEach-Object { $_.Split('=')[0] })
    if (!$BackendLayer -or ($ArgumentList -match '^[-/]ExecCmds=') -or
        ($queries | Where-Object { $ArgumentList -match [regex]::Escape($_) }) -or
        @($ArgumentList -match '^-ini:Engine:').Count -ne 1) {
        throw 'Use the backend fixture, one Engine override and no duplicate CVar or ExecCmds arguments.'
    }
    # A process-only comparison; never write an engine or profile setting.
    $overrides = ($vars | ForEach-Object { ',[SystemSettings]:' + $_ }) -join ''
    $ArgumentList = @($ArgumentList | ForEach-Object {
        if ($_ -match '^-ini:Engine:') { $_ + $overrides } else { $_ }
    }) + ('-ExecCmds=' + ($queries -join ','))
}
$session = Join-Path $env:LOCALAPPDATA ('UEVR\VulkanProbes\' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $session
$ueLog = Join-Path $session 'unreal.log'
$start = [Diagnostics.ProcessStartInfo]::new($program.FullName)
$start.UseShellExecute = $false
$start.WorkingDirectory = $program.DirectoryName
foreach ($arg in $ArgumentList) { $start.ArgumentList.Add($arg) }
if ($Vulkan) { $start.ArgumentList.Add('-vulkan') }
if ($Unreal) { $start.ArgumentList.Add("-abslog=$ueLog") }

# Only modify the child environment. Preserve existing explicit layer paths.
$envMap = $start.Environment
if ($RuntimeOnly) {
    # Do not change this shell, machine layer registration or any game. Isolate
    # the explicit layer search and remove SDK tools from the smoke test PATH.
    foreach ($key in @($envMap.Keys)) {
        if ($key -match '^(VK_|VULKAN_|UEVR_VULKAN_)') { $null = $envMap.Remove($key) }
    }
    $envMap['PATH'] = [Environment]::SystemDirectory
    $envMap['VK_LAYER_PATH'] = $PSScriptRoot
    $start.ArgumentList.Add('--runtime-only')
}
$null = $envMap.Remove('UEVR_VULKAN_TRACK')
if ($Tracking) { $envMap['UEVR_VULKAN_TRACK'] = '1' }
$pathKey = if ($envMap['VK_LAYER_PATH']) { 'VK_LAYER_PATH' } else { 'VK_ADD_LAYER_PATH' }
$envMap[$pathKey] = (@($layerDir, $envMap[$pathKey]) | Where-Object { $_ }) -join ';'
$null = $envMap.Remove('UEVR_VULKAN_BACKEND_LAYER')
$null = $envMap.Remove('UEVR_VULKAN_ENGINE_STEREO')
$null = $envMap.Remove('UEVR_VULKAN_ALLOW_SPLIT')
if ($AllowSplitViews) { $envMap['UEVR_VULKAN_ALLOW_SPLIT']='1' }
if ($EngineStereo) { $envMap['UEVR_VULKAN_ENGINE_STEREO'] = '1' }
if ($BackendLayer) { $envMap['UEVR_VULKAN_BACKEND_LAYER'] = '1' }
$envMap['VK_INSTANCE_LAYERS'] = (@($envMap['VK_INSTANCE_LAYERS'] -split ';') + $layer |
    Where-Object { $_ } | Select-Object -Unique) -join ';'
$envMap['UEVR_VULKAN_PROBE'] = '1'
$envMap['UEVR_VULKAN_IMAGE_NAMES'] = if ($ImageNames -or $VerifySmoke -or $TraceTransfers) { '1' } else { '0' }
$envMap['UEVR_VULKAN_TRANSFERS'] = if ($TraceTransfers) { '1' } else { '0' }
$envMap['UEVR_VULKAN_TRACE_SLATE'] = if ($TraceSlate) { '1' } else { '0' }
$envMap['UEVR_VULKAN_CLASSIC'] = if ($TraceClassic) { '1' } else { '0' }
$envMap['UEVR_VULKAN_SNAPSHOT_AFTER'] = "$SnapshotAfter"
$envMap['UEVR_VULKAN_TARGET'] = $program.FullName
$envMap['UEVR_VULKAN_LOG_DIR'] = $session
$null = $envMap.Remove('UEVR_VULKAN_LIVE')
$null = $envMap.Remove('UEVR_VULKAN_DELAY')
$null = $envMap.Remove('UEVR_VULKAN_GPU')
if ($LiveChannel) {
    if ($GpuMailbox) {
        $envMap['UEVR_VULKAN_GPU'] = '1'
        if (!$OpenXRHost) { $envMap['VK_LAYER_VALIDATE_SYNC'] = '1' }
    }
    $envMap['UEVR_VULKAN_LIVE'] = $LiveChannel
    $envMap['UEVR_VULKAN_DELAY'] = "$DelaySeconds"
    if ($OpenXRHost) {
        $envMap['UEVR_VULKAN_OPENXR']='1'
        Write-Host "Vulkan backend session: $session"
        return [Diagnostics.Process]::Start($start)
    }
    $envMap['VK_INSTANCE_LAYERS'] = (@($layer, 'VK_LAYER_KHRONOS_validation') + @($envMap['VK_INSTANCE_LAYERS'] -split ';') |
        Select-Object -Unique) -join ';'
    $envMap['VK_LOADER_DEBUG'] = 'error,warn,layer'
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
}

Write-Host "Probe session: $session"
$process = [Diagnostics.Process]::Start($start)
try {
    if ($LiveChannel) {
        $output = $process.StandardOutput.ReadToEndAsync()
        $errors = $process.StandardError.ReadToEndAsync()
    }
    if ($ExerciseTracking) {
        # Operate only the simulator's private, one-run control directory.
        $dir = Join-Path $env:LOCALAPPDATA "UEVR\VulkanProbes\live-$LiveChannel"
        $stage = 0
        while ($stage -lt 2 -and !$process.WaitForExit(70)) {
            try {
                $status = Get-Content -Raw -LiteralPath "$dir\runtime_status.json" -ErrorAction Stop | ConvertFrom-Json
                if (!$status -or $status.frame_count -lt @(12,50)[$stage] -or
                    (Test-Path -LiteralPath "$dir\head_pose_command.json")) { continue }
                $command = @{x=@(0.08,0)[$stage]; y=1.7; z=0; yaw=@(0.20943951,0)[$stage]; pitch=0; roll=0}
                $command | ConvertTo-Json -Compress | Set-Content -LiteralPath "$dir\pose.tmp" -Encoding utf8NoBOM
                Rename-Item -LiteralPath "$dir\pose.tmp" -NewName 'head_pose_command.json'
                ++$stage
            } catch { continue } # Runtime status may be in the middle of a write.
        }
    }
    $process.WaitForExit()
    if ($LiveChannel) {
        $output.Result | Set-Content -LiteralPath "$session\game-stdout.log"
        $errors.Result | Set-Content -LiteralPath "$session\game-stderr.log"
    }
    Write-Host "Process $($process.Id) exited with code $($process.ExitCode)."
    if ($VerifySmoke -and $process.ExitCode -ne 0) { throw "Hardware exercise failed: $($process.ExitCode). See $session" }
    $parts = @(Get-ChildItem -LiteralPath $session -File -Filter "presentation-$($process.Id)-*.log" | Sort-Object Name)
    if (!$parts.Count) {
        if ($VerifySmoke) { throw 'Smoke test: no matching layer log.' }
        Write-Warning 'No probe log. Check the actual process path, loader version, layer discovery and selected RHI.'
    } else {
        $events = foreach ($part in $parts) {
            Write-Host "Lifetime: $($part.Name)"
            $lines = @(Get-Content -LiteralPath $part.FullName)
            foreach ($line in $lines) {
                if ($line -match '^event=(instance|device|chain|present|chain_end|device_lost|instance_failed|device_failed|unmatched|chain_untracked|retired|transfer|transfer_summary|snapshot|frame|slate_attachment|slate_summary|live_summary) ') {
                    Write-Host $line
                }
            }
            $lines
        }
        if ($Unreal -and (Test-Path -LiteralPath $ueLog)) {
            $engine = Select-String -LiteralPath $ueLog -Pattern 'LogInit: Engine Version:\s*(\d+\.\d+\.\d+(?:-\d+)?)' |
                Select-Object -First 1
            if ($engine) { Write-Host "Unreal Engine: $($engine.Matches[0].Groups[1].Value)" }
            $rhi = Select-String -LiteralPath $ueLog -Pattern 'LogRHI: Using (Forced|Preferred|Default|Device) RHI:\s*([A-Za-z0-9]+)' |
                Select-Object -Last 1
            if ($rhi) { Write-Host "Unreal RHI selection: $($rhi.Matches[0].Groups[2].Value)" }
            # A forced RHI can fall back after the selection message.
            $active = Select-String -LiteralPath $ueLog -Pattern 'LogRHI: RHI (\w+) with Feature Level (\w+) is supported and will be used\.' |
                Select-Object -Last 1
            if ($active) {
                $feature = $active.Matches[0].Groups[2].Value
                Write-Host "Unreal confirmed: $($active.Matches[0].Groups[1].Value) $feature"
                if ($requested.Count -and $requested[0].Substring(1) -ne $feature) {
                    Write-Warning "Requested $($requested[0]), but Unreal selected $feature."
                }
            } elseif ($requested.Count) {
                Write-Warning 'Requested feature level not confirmed by the engine log.'
            }
        }
        if ($VerifySmoke) {
            $expected = @{
                '^event=instance ' = 2
                '^event=instance .* api=1\.0\.0 ' = 1
                '^event=instance .* api=1\.1\.0 ' = 1
                '^event=instance_end ' = 2
                '^event=device ' = 4
                '^event=adapter device=\d+ uuid=[0-9a-f]{32}$' = 4
                '^event=enabled .* timeline=absent$' = 4
                '^event=device_end ' = 4
                '^event=image_label .* category=SceneColor ' = 4
                '^event=image_label .* category=RenderingBackBuffer ' = 4
                '^event=wsi_label .* category=VulkanBackBuffer ' = 8
                '^event=image_end ' = 8
                '^event=chain .* generation=2 old=1 ' = 4
                '^event=present renderer=vulkan_wsi ' = 8
                '^event=chain_end .* presents=1 matched=1 retired=1$' = 4
                '^event=chain_end .* presents=1 matched=1 retired=0$' = 4
                '^event=(unmatched|device_lost|instance_failed|device_failed|chain_untracked) ' = 0
            }
            foreach ($pattern in $expected.Keys) {
                if (@($events -match $pattern).Count -ne $expected[$pattern]) {
                    throw "Smoke evidence mismatch for $pattern. See $session"
                }
            }
            Write-Host 'Verified Vulkan 1.0/1.1, four logical devices, eight application images and eight labeled swapchains.'
            if ($RuntimeOnly) { Write-Host 'Verified system Vulkan loader without SDK paths or Khronos validation.' }
        } elseif (!($events -match '^event=present ')) {
            Write-Warning 'No matched acquire/present. Device creation alone is not evidence of rendering.'
        } elseif ($Unreal -and (Test-Path -LiteralPath $ueLog)) {
            $vk = Select-String -LiteralPath $ueLog -Quiet -Pattern 'LogVulkanRHI:.*(Initializing (Queue Family|Device) \d+|Creating Vulkan Device|Vulkan RHI ShaderPlatform|Created swapchain|Creating new (VK )?swapchain)'
            $dx = Select-String -LiteralPath $ueLog -Quiet -Pattern 'LogD3D(11|12)RHI:.*(Creating .*Device|Created .*Device|Chosen .*Adapter)'
            if ($vk -and !$dx -and (!$rhi -or $rhi.Matches[0].Groups[2].Value -eq 'Vulkan') -and
                (!$active -or $active.Matches[0].Groups[1].Value -eq 'Vulkan')) {
                Write-Host 'Unreal Vulkan RHI evidence and Vulkan presentation observed. Stereo scene ownership is not verified.'
            } else {
                Write-Warning 'Unreal RHI ambiguous or unconfirmed. Check unreal.log for fallback/translation.'
            }
        } else {
            Write-Host 'Vulkan presentation only; native Unreal RHI not established.'
        }
    }
    if ($process.ExitCode -ne 0) { throw "Application exit code: $($process.ExitCode)" }
    if ($EngineStereo -and @($events -eq 'event=engine_stereo verified=1 state=4').Count -ne 1) {
        throw "Unverified engine stereo creation or restoration. See $session"
    }
    if ($PropagateAlpha -and !(Select-String -LiteralPath $ueLog -Quiet -Pattern 'r\.PostProcessing\.PropagateAlpha\s*=\s*"true"\s+LastSetBy:\s*SystemSettingsIni')) {
        throw "Unreal did not confirm the alpha comparison. Inspect $ueLog"
    }
    if ($NoRenderAhead -and !(Select-String -LiteralPath $ueLog -Quiet -Pattern 'r\.OneFrameThreadLag\s*=\s*"(?:0|false)"\s+LastSetBy:\s*SystemSettingsIni')) {
        throw "Unreal did not confirm the render-ahead comparison. Inspect $ueLog"
    }
    if ($LiveChannel) {
        if ($BackendLayer -and ($errors.Result -notmatch 'Inserted device layer "VK_LAYER_UEVR_vulkan_backend"' -or
            $errors.Result -match 'Inserted .*layer "VK_LAYER_UEVR_presentation_probe"' -or
            @($events -eq "event=backend_tracking owner=UEVRBackend pid=$($process.Id) active=1").Count -ne 1 -or
            @($events -match '^event=tracking_end restored=1 late_poses=\d+$').Count -ne 1)) {
            throw "Missing exclusive backend tracking and restoration evidence. See $session"
        }
        if ($GpuMailbox -and @($events -match '^event=live_gpu .* sent=90 cpu_pixel_mailbox_bytes=0$').Count -ne 1) {
            $detail = ($events -match '^event=tracking_(end|age) ') -join '; '
            throw "Missing tracked GPU publishing evidence. $detail See $session"
        }
        if ($errors.Result -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"') {
            throw 'Game validation layer unavailable.'
        }
        $pattern = 'Validation (Error|Warning)|VUID-'
        $issues = @(Select-String -Path "$session\game-*.log",$ueLog -Pattern $pattern | ForEach-Object Line)
        if ($issues.Count) {
            Write-Warning ($issues -join [Environment]::NewLine)
            # The Development fixture creates a debug messenger with both masks
            # empty even without this layer. Never classify new messages, a
            # different count, or a different feature level as a baseline match.
            if (!$LiveControlDirectory) { throw "Game validation messages require inspection in $session." }
            $control = (Get-Item -LiteralPath $LiveControlDirectory).FullName
            $loader = Get-Content -Raw -LiteralPath "$control\game-stderr.log"
            $baseline = @(Select-String -LiteralPath "$control\game-stdout.log","$control\game-stderr.log","$control\unreal.log" -Pattern $pattern | ForEach-Object Line)
            if ($issues.Count -ne 4 -or $baseline.Count -ne 4 -or
                @($issues -match 'VUID-VkDebugUtilsMessengerCreateInfoEXT-messageSeverity-requiredbitmask').Count -ne 2 -or
                @($issues -match 'VUID-VkDebugUtilsMessengerCreateInfoEXT-messageType-requiredbitmask').Count -ne 2 -or
                ($loader -match 'UEVRVulkanProbe|UEVRBackendVulkan|VK_LAYER_UEVR_') -or
                ($loader -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"') -or
                !(Select-String -Quiet -LiteralPath "$control\unreal.log" -SimpleMatch "RHI Vulkan with Feature Level $feature is supported and will be used.") -or
                !(Select-String -Quiet -LiteralPath "$control\unreal.log" -SimpleMatch $engine.Matches[0].Groups[1].Value) -or
                (Compare-Object -CaseSensitive $issues $baseline)) {
                throw "Game validation differs from the specified control. Inspect $session."
            }
            Write-Warning 'Both debug messenger errors match the no-probe control. Game validation is not clean.'
        }
    }
    if ($LiveChannel -and (!$parts.Count -or !$active -or $active.Matches[0].Groups[1].Value -ne 'Vulkan' -or
        $requested[0].Substring(1) -ne $feature -or !$vk -or $dx -or
        @($events -match '^event=live_summary .*published=[1-9]\d* failed=0$').Count -ne 1 -or
        ($events -match '^event=(device_lost|unmatched|device_failed|instance_failed|chain_untracked) '))) {
        throw "Unverified live stereo-emulation test. Inspect $session"
    }
    if ($TraceSlate -and !($events -match '^event=slate_attachment ')) {
        Write-Warning 'No shared Slate attachment verified. This is inconclusive; check dynamic rendering, full RDG markers and the direct copy path.'
    }
    if ($SnapshotAfter -and !($events -match '^event=frame ')) {
        Write-Warning 'No verified frame saved. Check named direct copy, transfer count, successful present and a subsequent application device-idle call.'
    }
} finally {
    $process.Dispose()
}
