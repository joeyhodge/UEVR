#requires -Version 7.0
# Dot-sourced from the camera diagnostic and OpenXR launcher. Keep the
# process/module and latest SDR swapchain checks identical for both.
$game=@(Get-Process FactoryGameEGS-Win64-Shipping -ErrorAction SilentlyContinue)
if ($game.Count -ne 1) {throw 'Launch just one Satisfactory Epic instance in Vulkan and wait for its menu.'}
$idGame=$game[0].Id
$line=(Get-CimInstance Win32_Process -Filter "ProcessId=$idGame").CommandLine
if ($line -match '(?i)(^|\s)"?-(?:d3d1[12]|dx1[12]|nullrhi|opengl|vr|hmd)"?(?=\s|$)') {throw 'Conflicting RHI or headset options.'}
if ($EngineStereo -and (!$ObserverSession -or !$LiveSlate -or $line -match 'emulatestereo|EnableStereoEmulation')) {
    throw 'EngineStereo requires the live isolated backend without any stereo override.'
}
$required=@('-vulkan','-NoHMD')
if (!$EngineStereo) { $required+='-emulatestereo' }
foreach($flag in $required){
    if ($line -notmatch ('(?i)(^|\s)"?'+$flag+'"?(?=\s|$)')) {throw "Missing $flag"}
}
$loaded=$game[0].Modules
$modules=$loaded.ModuleName
if ($modules -contains 'UEVRBackend.dll' -or $modules -contains 'UEVRVulkanProbe.dll' -or
    $modules -notcontains 'FactoryGameEGS-VulkanRHI-Win64-Shipping.dll' -or $modules -notcontains 'vulkan-1.dll') {
    throw 'Need a clean Epic Vulkan process without another backend or probe.'
}
$dll=Get-Item -LiteralPath $Backend
if ($ObserverSession) {
    $layer=@($loaded | Where-Object ModuleName -eq 'UEVRBackendVulkan.dll')
    if ($dll.Name -ne 'UEVRBackendVulkan.dll' -or $layer.Count -ne 1 -or $layer[0].FileName -ne $dll.FullName) {
        throw 'The isolated Vulkan backend is not loaded from this build. Do not inject it.'
    }
    $logs=@(Get-ChildItem -LiteralPath $ObserverSession -File -Filter "presentation-$idGame-*.log" |
        Where-Object { Select-String -LiteralPath $_.FullName -Quiet -Pattern "^event=backend_observer pid=$idGame device=\d+ ready=1 image_access=0$" })
    if ($logs.Count -ne 1) {throw 'Expected one camera observer in this session.'}
    $log=$logs[0].FullName
    $events=Get-Content -LiteralPath $log
    if ($EngineStereo -and @($events -ceq 'event=factory_engine state=4 verified=1').Count -ne 1) {
        throw 'Missing game-thread stereo owner or startup restoration. No camera was started.'
    }
    if ([bool]$GpuMailbox -ne [bool]($events -cmatch '^event=factory_gpu available=1 armed=0$')) {
        throw 'GPU export must be supported and selected at both launch and camera start.'
    }
    $correlate=($events -match '^event=present_marker_test armed=1 image_access=0$').Count -eq 1
    if ($RequirePresentMarkers -and !$correlate) {throw 'The combined observer is not armed for present markers.'}
    if ([bool]$SlateFrames -ne [bool]($events -cmatch '^event=factory_planes available=1 armed=0$')) {
        throw 'Slate frame access must be selected at both launch and camera start.'
    }
    if ($SlateFrames) {
        $window=@($events -cmatch '^event=chain ')
        if (!$window.Count -or $window[-1] -cnotmatch '^event=chain device=(\d+) generation=([1-9]\d*) old=\d+ extent=(\d+)x(\d+) format=64 colorspace=0 layers=1 ') {
            throw 'Waiting for an unambiguous SDR window. No camera was started.'
        }
        $device,$generation,$width,$height=$Matches[1],$Matches[2],[int]$Matches[3],[int]$Matches[4]
        $identity="device=$device generation=$generation "
        if (($width % 2) -or $width -lt 640 -or $width -gt 2048 -or $height -lt 360 -or $height -gt 1152 -or
            ($events -cmatch "^event=chain_end $identity") -or
            !($events -cmatch "^event=present renderer=vulkan_wsi $identity")) {
            throw 'Need a stable single window with an even width, 640x360 through 2048x1152. No camera was started.'
        }
        $surface="Factory surface generation=$generation extent=${width}x$height"
    }
    if ($RequireSlateSamples -and !($events -cmatch '^event=classic_sequence .* slices=\S+ areas=\S+ compositing=\S+ slate=')) {
        throw 'Wait for the new Slate diagnostic fields. No camera was started.'
    }
    $gpu=@($events -match '^event=adapter device=\d+ uuid=[a-f0-9]{32}$')
    if ($gpu.Count -ne 1 -or !($events -match '^event=present ') -or
        !($events -match '^event=classic_sequence .*order=LR.* shape=') -or
        ($events -match '^event=(live_|device_lost|backend_tracking|snapshot|classic_camera|frame |unmatched)')) {
        throw 'Wait for the stereo menu, or inspect the Vulkan session. No camera was started.'
    }
    $uuid=$gpu[0].Split('=')[-1]
    if ($AdapterUUID -and $AdapterUUID -ne $uuid) {throw 'Unexpected adapter.'}
    $AdapterUUID=$uuid
} elseif ($dll.Name -ne 'UEVRBackend.dll' -or !$AdapterUUID -or $modules -contains 'UEVRBackendVulkan.dll') {
    throw 'Use the isolated camera DLL and AdapterUUID, or specify the active observer session.'
}
$token=Join-Path $dll.DirectoryName 'UEVRVulkanCamera.test'
