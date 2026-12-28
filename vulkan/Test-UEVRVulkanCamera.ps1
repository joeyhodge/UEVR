#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Backend,
    [Parameter(Mandatory)][string]$Consumer,
    [Parameter(Mandatory)][string]$Simulator,
    [ValidatePattern('^[0-9a-f]{32}$')][string]$AdapterUUID,
    [string]$ObserverSession,
    [switch]$RequirePresentMarkers,
    [switch]$RequireSlateSamples,
    [switch]$SlateFrames,
    [switch]$LiveSlate,
    [switch]$EngineStereo,
    [switch]$GpuMailbox,
    [switch]$ImGuiOverlay
)
$ErrorActionPreference='Stop'
if ($RequirePresentMarkers -and !$ObserverSession) {throw 'RequirePresentMarkers needs a combined observer session.'}
if ($RequireSlateSamples -and !$RequirePresentMarkers) {throw 'Slate samples need -RequirePresentMarkers.'}
if ($SlateFrames -and !$RequirePresentMarkers) {throw 'Frame capture needs a combined present marker run.'}
if ($LiveSlate -and (!$SlateFrames -or $RequireSlateSamples)) {throw 'Use LiveSlate only with SlateFrames and without metadata-only Slate samples.'}
if ($ImGuiOverlay -and !$LiveSlate) {throw 'ImGui needs LiveSlate.'}
if ($GpuMailbox -and !$LiveSlate) {throw 'GPU transfer needs LiveSlate.'}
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
$manifest=Get-Item -LiteralPath $Simulator
$runtime=(Get-Content -Raw -LiteralPath $manifest.FullName | ConvertFrom-Json).runtime
$tool=(Get-Item -LiteralPath $Consumer).FullName
$sim=$manifest.FullName
if ($manifest.Name -ne 'openxr_simulator.json' -or
    $runtime.name -ne 'OpenXR Simulator' -or $runtime.library_path -ne '.\openxr_simulator.dll' -or
    (Split-Path -Leaf $tool) -ne 'uevr-vulkan-simulator.exe') {throw 'Use the isolated backend and portable simulator.'}
$nonce=[guid]::NewGuid().ToString('N')
$dir=Join-Path $env:LOCALAPPDATA "UEVR\VulkanProbes\camera-$nonce"
$null=New-Item -ItemType Directory -Path $dir
Write-Host "Session: $dir"
$start=[Diagnostics.ProcessStartInfo]::new($tool)
$start.UseShellExecute=$false
$start.WindowStyle='Hidden'
$start.WorkingDirectory=$dir
$start.RedirectStandardOutput=$true
$start.RedirectStandardError=$true
$mode=if($LiveSlate){'factory-live'}else{'camera'}
foreach($arg in $AdapterUUID,'64','1.3',$mode){$start.ArgumentList.Add($arg)}
$start.Environment['SIMXR_DATA_DIR']=$dir
$start.Environment['XR_RUNTIME_JSON']=$sim
$start.Environment['UEVR_VULKAN_LIVE']=$nonce
$start.Environment['UEVR_VULKAN_CAMERA_PID']="$idGame"
$null=$start.Environment.Remove('UEVR_VULKAN_GPU')
if ($GpuMailbox) {
    $start.Environment['UEVR_VULKAN_GPU']='1'
    $start.Environment['VK_LAYER_VALIDATE_SYNC']='1'
}
foreach($key in 'UEVR_VULKAN_FACTORY_PLANES','UEVR_VULKAN_FACTORY_IMGUI') { $null=$start.Environment.Remove($key) }
if($SlateFrames){$start.Environment['UEVR_VULKAN_FACTORY_PLANES']='1'}
if($ImGuiOverlay){$start.Environment['UEVR_VULKAN_FACTORY_IMGUI']='1'}
if (!(Test-Path -LiteralPath "$env:VULKAN_SDK\Bin\VkLayer_khronos_validation.json")) {throw 'Set VULKAN_SDK to the SDK with the validation layer.'}
$start.Environment['VK_LAYER_PATH']="$env:VULKAN_SDK\Bin"
$start.Environment['VK_INSTANCE_LAYERS']='VK_LAYER_KHRONOS_validation'
$start.Environment['VK_LOADER_DEBUG']='error,warn,layer'
$map=[IO.MemoryMappedFiles.MemoryMappedFile]::CreateNew("Local\UEVR_Vulkan_$nonce",20MB)
$lease=$null
$test=$null
try{
  $test=[Diagnostics.Process]::Start($start)
  $err=$test.StandardError.ReadToEndAsync()
  $hello=$test.StandardOutput.ReadLineAsync()
  if(!$hello.Wait(15000)){throw "Simulator did not open the mailbox: $dir"}
  $first=$hello.Result
  if($first -notmatch '^Camera mailbox ready' -or $game[0].HasExited){throw "Unable to arm camera: $first"}
  $lease=[IO.FileStream]::new($token,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,
      [IO.FileShare]::Read -bor [IO.FileShare]::Delete,4096,[IO.FileOptions]::DeleteOnClose)
  $lease.Write([Text.Encoding]::Unicode.GetBytes($nonce))
  $lease.Flush()
  if ($ObserverSession) {
    $trigger=[Threading.EventWaitHandle]::OpenExisting("Local\UEVR_Vulkan_Camera_$idGame")
    try {
      if ($game[0].HasExited -or !$trigger.Set()) {throw 'Camera event unavailable.'}
    } finally {$trigger.Dispose()}
    "Camera test requested via the Vulkan backend PID=$idGame; do not inject." | Tee-Object "$dir\result.txt"
  } else {
    "Ready for isolated UEVR injection PID=$idGame"|Tee-Object "$dir\result.txt"
  }
  $stage=0
  $count=0
  $timer=[Diagnostics.Stopwatch]::StartNew()
  while($true){
    $read=$test.StandardOutput.ReadLineAsync()
    $left=270000-$timer.ElapsedMilliseconds
    if($ObserverSession){$left=30000-$timer.ElapsedMilliseconds}
    if($left -le 0 -or !$read.Wait([int]$left)){throw "Camera exercise timed out: $dir"}
    $line=$read.Result
    if($null -eq $line){break}
    Add-Content "$dir\stdout.log" -Value $line
    if($line -match '^ack '){
      ++$count
      if($stage -lt 2 -and $count -ge @(12,56)[$stage] -and !(Test-Path -LiteralPath "$dir\head_pose_command.json")){
        $cmd=@{x=@(0.08,0)[$stage];y=1.7;z=0;yaw=@(0.20943951,0)[$stage];pitch=0;roll=0}
        $cmd|ConvertTo-Json -Compress|Set-Content -LiteralPath "$dir\pose.tmp" -Encoding utf8NoBOM
        Rename-Item -LiteralPath "$dir\pose.tmp" -NewName 'head_pose_command.json'
        ++$stage
      }
    }
  }
  if(!$test.WaitForExit(5000)){throw "Camera teardown timed out: $dir"}
  if ($ObserverSession) {
    $events=Get-Content -LiteralPath $log
    $samples=@($events -match '^event=classic_camera .*image_access=0$')
    if (!$samples.Count -or ($events -match '^event=(live_|device_lost|backend_tracking|snapshot|frame |unmatched)')) {
        throw "No simultaneous camera and presentation observations, or unexpected image path: $dir"
    }
    $samples | Set-Content -LiteralPath "$dir\camera-observations.log"
    $matchesFound=@($samples -match ' matched_pose=1 ').Count
    Write-Host "Camera observations: $($samples.Count); direct render-thread matches: $matchesFound. Mode: $mode."
    if ($SlateFrames) {
        $capture=@($events -cmatch '^event=factory_capture ')
        if ((Get-Content -LiteralPath "$dir\stdout.log") -cnotcontains $surface -or
            @($events -cmatch '^event=chain ')[-1] -cne $window[-1] -or
            ($events -cmatch "^event=chain_end $identity") -or
            (($events -cmatch '^event=present_pose ') -cnotmatch " generation=$generation ")) {
            throw "Window changed during capture, or no matching surface handshake: $dir"
        }
        Write-Host $surface
        Write-Host $capture
        if ($capture.Count -ne 1 -or $capture[0] -cnotmatch ' published=[1-9]\d* .*failed=0 wsi_reads=0$') {
            throw "No complete app-owned scene pair. Inspect $dir"
        }
    }
    if ($correlate) {
        $summary=@($events -match '^event=present_markers ')
        $joined=@($events -match '^event=present_pose ')
        @($joined + $summary) | Set-Content -LiteralPath "$dir\present-observations.log"
        if ($summary.Count -ne 1 -or $summary[0] -notmatch '^event=present_markers installed=1 restored=1 unreliable=0 .* matched=([1-9]\d*) .*image_access=0$' -or
            $joined.Count -ne [Math]::Min([int]$Matches[1],96)) {
            throw "No reliable Slate presentation correlation. Inspect the local observations: $dir"
        }
        Write-Host $summary[0]
        # The camera mailbox can skip acknowledgments, so intersect exact
        # (UE frame, simulator request) pairs rather than matching by order.
        $receipts=@{}
        foreach ($sample in $joined) {
            if ($sample -notmatch '^event=present_pose present=[1-9]\d* frame=(\d+) request=(\d+) generation=[1-9]\d* handoff=[01] image_access=0$' -or
                $receipts.ContainsKey($Matches[1])) {throw "Malformed or duplicate marker sample: $dir"}
            $receipts.Add($Matches[1],$Matches[2])
        }
        $hits=0; $motion=0
        foreach($line in Get-Content -LiteralPath "$dir\stdout.log") {
            if ($line -notmatch '^ack frame=(\d+) request=(\d+) dx=(-?[\d.]+) qy=(-?[\d.]+) ') {continue}
            if (!$receipts.ContainsKey($Matches[1])) {continue}
            if ($receipts[$Matches[1]] -cne $Matches[2]) {throw "Camera acknowledgment disagrees with the present marker: $dir"}
            ++$hits
            $x=[Math]::Abs([double]$Matches[3])
            $y=[Math]::Abs([double]$Matches[4])
            if ($x -gt 0.05 -and $y -gt 0.07) {++$motion}
        }
        "Exact simulator acknowledgment matches=$hits moving=$motion" | Tee-Object "$dir\result.txt" -Append
        if (!$motion) {throw "No independently acknowledged moving pose in the presentation sample: $dir"}
    }
  }
  $output=Get-Content -LiteralPath "$dir\stdout.log"
  if ($LiveSlate) {
      $journal=& "$PSScriptRoot\Test-UEVRVulkanReceipts.ps1" -Events $events -SimulatorLines $output -Generation $generation -GpuMailbox:$GpuMailbox
      Write-Host $journal.Retired
      Write-Host "Exact presentation / frame / pose joins: $($journal.Matched)"
      if ($count -ne 90 -or !($output -cmatch '^submitted 90 live tracked frames$') -or
          !($output -cmatch '^tracking moved=[1-9]\d* returned=[1-9]\d*$') -or
          !($output -cmatch '^live verified=7 distinct=7 with_ui=7 last_serial=\d+$') -or
          !($output -cmatch '^Factory simulator matte=[1-9]\d* opaque=\d+ restored=1$') -or
          ($ImGuiOverlay -and !($output -cmatch '^ImGui verified alpha/clear/input=90$'))) {
          throw "Incomplete live eye, overlay, motion or retirement check: $dir"
      }
      # A successful xrEndFrame alone is not evidence of composition.
      $s=Get-Content -Raw -LiteralPath "$dir\flicker_status.json" | ConvertFrom-Json
      $ui=Get-Content -Raw -LiteralPath "$dir\ui_flicker_status.json" | ConvertFrom-Json
      if ($s.pid -ne $test.Id -or $s.projectionSubmissions -lt 60 -or $s.projectionSubmissions -gt 90 -or
          $s.totalSubmissions -ne $s.projectionSubmissions -or $s.lastLayerCount -ne 2 -or
          $s.missingProjectionSubmissions -ne 0 -or $s.projectionPresenceTransitions -ne 0 -or
          $s.anomalyCount -ne 0 -or $s.failedPaints -ne 0 -or
          $ui.pid -ne $test.Id -or $ui.quadSubmittedFrames -lt 60 -or $ui.quadSubmittedFrames -gt 90 -or
          $ui.freshCompositions -ne $ui.quadSubmittedFrames -or $ui.missingAfterProjection -ne 0 -or
          $ui.lastQuadLayers -ne 1 -or $ui.compositionFailures -ne 0 -or $ui.anomalyCount -ne 0) {
          throw "Missing runtime projection or fresh quad evidence: $dir"
      }
      "Simulator recorded projections=$($s.projectionSubmissions) fresh quads=$($ui.freshCompositions)"
      $output -cmatch '^(submitted|tracking|live verified|Factory simulator|ImGui verified) '
  } elseif (!($output -cmatch '^camera only .*projections=0 restored=1$') -or
            ($SlateFrames -and !($output -cmatch '^App surfaces matched=[1-9]\d* saved_mask=7$'))) {
      throw "Incomplete camera control: $dir"
  }
  if(!(Select-String -Quiet -LiteralPath "$dir\stdout.log" -Pattern "^UEVRBackend camera owner=$idGame$") -or
     $err.Result -notmatch 'Inserted device layer "VK_LAYER_KHRONOS_validation"' -or
     (Select-String -Quiet -LiteralPath "$dir\stdout.log" -Pattern 'VUID-|Validation (Error|Warning)') -or
     $test.ExitCode -or $err.Result -match 'VUID-|Validation (Error|Warning)|failed at' -or $stage -ne 2){throw "Incomplete camera exercise: $dir"}
  if ($RequireSlateSamples) {
      $report=@(& "$PSScriptRoot\Get-UEVRVulkanSlateReport.ps1" -Events $events -SimulatorLines (Get-Content -LiteralPath "$dir\stdout.log"))
      $report | Export-Csv -LiteralPath "$dir\slate-observations.csv"
      $overlap=@($report | Where-Object { $_.Moving -and $_.Comparison -eq 'menu-pattern' })
      "Menu pattern and moving pose on the same presentation=$($overlap.Count) (metadata only)" | Tee-Object "$dir\result.txt" -Append
      if (!$overlap.Count) {throw "No menu sample with an independently acknowledged moving pose: $dir"}
  }
  "Camera exercise finished; check actual output: $dir"|Tee-Object "$dir\result.txt" -Append
}finally{
  if($lease){$lease.Dispose()}
  $map.Dispose()
  if($test){
    try {
      if(!$test.HasExited -and !$test.WaitForExit(2000)){
        # Only the standalone simulator we started, never the game.
        $test.Kill()
        $test.WaitForExit()
      }
      if($err){$err.Result|Set-Content "$dir\stderr.log"}
    } finally { $test.Dispose() }
  }
}
