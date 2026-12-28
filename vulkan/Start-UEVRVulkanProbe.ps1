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
    [ValidateRange(0,1000000)][int]$SnapshotAfter = 0,
    [switch]$VerifySmoke
)

$ErrorActionPreference = 'Stop'
if (!$IsWindows -or ![Environment]::Is64BitProcess) { throw 'Use x64 PowerShell 7 on Windows.' }
$program = Get-Item -LiteralPath $Exe
if ($TraceSlate -and (!$Unreal -or !$Vulkan -or !$TraceTransfers -or $VerifySmoke)) {
    throw 'Slate observations require -Unreal -Vulkan -TraceTransfers.'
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
foreach ($name in 'UEVRVulkanProbe.dll','UEVRVulkanProbe.json') {
    if (!(Test-Path -LiteralPath (Join-Path $PSScriptRoot $name) -PathType Leaf)) {
        throw "Missing $name. Run the script from the built probe directory."
    }
}
if ($Vulkan -and ($ArgumentList -match '^[-/](dx1[12]|d3d1[12]|vulkan|opengl|nullrhi)(=|$)')) {
    throw 'Do not combine -Vulkan with a second RHI selection.'
}
if ($Unreal -and ($ArgumentList -match '^[-/](abslog|log)=')) {
    throw 'The -Unreal switch supplies its own fresh log path.'
}
$requested = @($ArgumentList -match '^[-/]sm[56]$')
if ($Unreal -and $requested.Count -gt 1) { throw 'Specify at most one of -sm5 and -sm6 per run.' }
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
$pathKey = if ($envMap['VK_LAYER_PATH']) { 'VK_LAYER_PATH' } else { 'VK_ADD_LAYER_PATH' }
$envMap[$pathKey] = (@($PSScriptRoot, $envMap[$pathKey]) | Where-Object { $_ }) -join ';'
$layer = 'VK_LAYER_UEVR_presentation_probe'
$envMap['VK_INSTANCE_LAYERS'] = (@($envMap['VK_INSTANCE_LAYERS'] -split ';') + $layer |
    Where-Object { $_ } | Select-Object -Unique) -join ';'
$envMap['UEVR_VULKAN_PROBE'] = '1'
$envMap['UEVR_VULKAN_IMAGE_NAMES'] = if ($ImageNames -or $VerifySmoke -or $TraceTransfers) { '1' } else { '0' }
$envMap['UEVR_VULKAN_TRANSFERS'] = if ($TraceTransfers) { '1' } else { '0' }
$envMap['UEVR_VULKAN_TRACE_SLATE'] = if ($TraceSlate) { '1' } else { '0' }
$envMap['UEVR_VULKAN_SNAPSHOT_AFTER'] = "$SnapshotAfter"
$envMap['UEVR_VULKAN_TARGET'] = $program.FullName
$envMap['UEVR_VULKAN_LOG_DIR'] = $session

Write-Host "Probe session: $session"
$process = [Diagnostics.Process]::Start($start)
try {
    $process.WaitForExit()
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
                if ($line -match '^event=(instance|device|chain|present|chain_end|device_lost|instance_failed|device_failed|unmatched|chain_untracked|retired|transfer|transfer_summary|snapshot|frame|slate_attachment|slate_summary) ') {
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
    if ($TraceSlate -and !($events -match '^event=slate_attachment ')) {
        Write-Warning 'No shared Slate attachment verified. This is inconclusive; check dynamic rendering, full RDG markers and the direct copy path.'
    }
    if ($SnapshotAfter -and !($events -match '^event=frame ')) {
        Write-Warning 'No verified frame saved. Check named direct copy, transfer count, successful present and a subsequent application device-idle call.'
    }
} finally {
    $process.Dispose()
}
