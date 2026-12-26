# Run explicitly as administrator after entering a CPU exhibition. Never starts from UEVR.
[CmdletBinding()]
param(
    [ValidateRange(15,900)][int]$Seconds = 720,
    [switch]$PinnedOnly,
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'
$wpr = Join-Path $env:SystemRoot 'System32\wpr.exe'
$profile = (Join-Path $PSScriptRoot 'ProSpiShot.wprp') + '!ProSpiShot'
$cpuProfile = (Join-Path $PSScriptRoot 'ProSpiShot.wprp') + '!ProSpiSample'

function Test-Window([string]$Line,[int]$GameId,[bool]$Seat,[double]$Now,[double]$Since) {
    if ($Line -notmatch '\[ProSpi\]\[SlowWindow\] pid=(\d+) sample_ns=(\d+) frame=\d+ pinned=([01]) ') { return $false }
    $stamp = [double]$Matches[2] / 1e9
    return ($Matches[1] -eq [string]$GameId -and (!$Seat -or $Matches[3] -eq '1') -and
        $stamp -ge $Since -and $stamp -le $Now -and $Now - $stamp -lt 20)
}
function QpcSeconds { return [Diagnostics.Stopwatch]::GetTimestamp() / [double][Diagnostics.Stopwatch]::Frequency }

if ($CheckOnly) {
    $line = '[ProSpi][SlowWindow] pid=145 sample_ns=73000000000 frame=1 pinned=0 rig=0'
    if (!(Test-Window $line 145 $false 74 70) -or (Test-Window $line 14 $false 74 70) -or
        (Test-Window $line 145 $true 74 70) -or (Test-Window $line 145 $false 93 70) -or
        !(Test-Window $line 145 $false 85 70) -or
        (Test-Window $line 145 $false 74 73.5) -or !(Test-Window ($line.Replace('pinned=0','pinned=1')) 145 $true 74 70)) {
        throw 'Window selection check failed.'
    }
    & $wpr -profiledetails $profile
    if ($LASTEXITCODE) { throw 'WPR profile verification failed.' }
    & $wpr -profiledetails $cpuProfile
    if ($LASTEXITCODE) { throw 'CPU profile verification failed.' }
    return
}
if (!([Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())).IsInRole(
        [Security.Principal.WindowsBuiltinRole]::Administrator)) { throw 'Run as administrator. No trace started.' }
$games = @(Get-Process -Name prospi-Win64-Shipping -ErrorAction SilentlyContinue)
if ($games.Count -ne 1 -or $games[0].Path -notmatch '\\ebaseball pro spirit\\Game\\prospi\\Binaries\\Win64\\prospi-Win64-Shipping\.exe$') {
    throw 'Expected one Steam eBaseball PRO SPIRIT session.'
}
$game = $games[0]
$log = Join-Path $env:APPDATA 'UnrealVRMod\prospi-Win64-Shipping\log.txt'
$folder = Join-Path $env:LOCALAPPDATA ('UEVR\SupportCaptures\prospi-' + $game.Id + '-' + [guid]::NewGuid().ToString('N'))
if ([IO.DriveInfo]::new([IO.Path]::GetPathRoot($folder)).AvailableFreeSpace -lt 2GB) { throw 'Need 2 GiB free.' }
$null = New-Item -ItemType Directory -Path $folder
$instance = 'ProSpiShot' + [guid]::NewGuid().ToString('N')
$etl = Join-Path $folder 'cpu-gpu.etl'
$trigger = ''
$started = $false
$stream = [IO.File]::Open($log,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
try {
    [void]$stream.Seek(0,'End')
    $reader = [IO.StreamReader]::new($stream)
    & $wpr -start $profile -instancename $instance
    $ring = '256 MiB CPU + GPU'
    if ($LASTEXITCODE -eq 0xc558300c) {
        Write-Warning 'GPU provider unavailable. Trying CPU stacks only in a new named session.'
        $instance = 'ProSpiCPU' + [guid]::NewGuid().ToString('N')
        $ring = '128 MiB CPU only'
        $etl = Join-Path $folder 'cpu.etl'
        & $wpr -start $cpuProfile -instancename $instance
    }
    if ($LASTEXITCODE) { throw "WPR start failed. No other trace will be stopped." }
    $started = $true
    $begin = QpcSeconds
    $since = $begin + 3
    Write-Host "Armed for $Seconds seconds ($ring ring). Enable Record Mode 3 incidents. No manual marker needed."
    Write-Host "Instance $instance. System-wide samples; keep the ETL private."
    $partial = ''
    while (!$game.HasExited -and (QpcSeconds) - $begin -lt $Seconds) {
        Start-Sleep -Milliseconds 200
        if ($stream.Length -lt $stream.Position) { break }
        if ($stream.Position -eq $stream.Length) { continue }
        $lines = ($partial + $reader.ReadToEnd()).Split([char]10)
        $partial = $lines[-1]
        # UEVR can flush multiple markers together. Prefer the freshest one still in the ring.
        for ($i=$lines.Count-2; $i -ge 0; --$i) {
            if (Test-Window $lines[$i] $game.Id $PinnedOnly.IsPresent (QpcSeconds) $since) {
                $trigger = $lines[$i].Trim()
                break
            }
        }
        if ($trigger) {
            Write-Host "Matched: $trigger"
            if ((QpcSeconds) - $begin -lt $Seconds - 2.2) { Start-Sleep -Milliseconds 2200 }
            break
        }
    }
} finally {
    $stream.Dispose()
    if ($started) {
        if ($trigger) {
            & $wpr -stop $etl -instancename $instance
            if ($LASTEXITCODE) { throw "Stop failed. Inspect WPR instance $instance." }
            $trigger | Set-Content -LiteralPath (Join-Path $folder 'trigger.txt') -Encoding UTF8
            Write-Host "Saved $etl. Export the Mode 3 flight CSV for comparison."
        } else {
            & $wpr -cancel -instancename $instance
            if ($LASTEXITCODE) { throw "Cancel failed. Inspect WPR instance $instance." }
            Write-Host 'No matching window. Released this recorder without saving an unrelated trace.'
        }
    }
}
