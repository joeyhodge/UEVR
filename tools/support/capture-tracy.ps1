#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateRange(1,2147483647)][int]$GameProcessId,
    [Parameter(Mandatory)][string]$CaptureTool,
    [ValidateRange(1,65535)][int]$Port = 8086,
    [ValidateRange(5,120)][int]$Seconds = 35,
    [string]$OutputRoot = (Join-Path $env:LOCALAPPDATA 'UEVR\TracyCaptures')
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'SupportCapture.psm1') -Force

$tool = Get-Item -LiteralPath (Get-LocalFullPath $CaptureTool)
if ($tool.PSIsContainer -or $tool.Name -ine 'tracy-capture.exe') {
    throw 'Use the official Tracy 0.15.1 tracy-capture.exe.'
}

function Invoke-TracyCollector([string[]]$Arguments, [int]$TimeoutSeconds) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $tool.FullName
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    try {
        if (!$process.Start()) { throw 'Could not start the Tracy collector.' }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit($TimeoutSeconds * 1000)) {
            # Only the collector created by this invocation, never the game.
            if (!$process.HasExited) { $process.Kill() }
            throw 'Tracy collector exceeded its time budget. Any partial trace is unverified.'
        }
        return [pscustomobject]@{
            exit = $process.ExitCode
            output = $stdout.GetAwaiter().GetResult() + $stderr.GetAwaiter().GetResult()
        }
    } finally {
        $process.Dispose()
    }
}

$version = Invoke-TracyCollector @('-h') 10
if ($version.output -notmatch 'tracy-capture 0\.15\.1 / 460c346') {
    throw 'Collector version does not match the pinned Tracy client.'
}
$observed = Get-InjectedBackend $GameProcessId
function Assert-TracyListener {
    $listeners = @(Get-NetTCPConnection -State Listen -LocalAddress '127.0.0.1' -LocalPort $Port -OwningProcess $GameProcessId -ErrorAction SilentlyContinue)
    if ($listeners.Count -ne 1) {
        throw "No verified loopback listener on port $Port belongs to the selected process. Use the diagnostic backend and its actual Tracy port."
    }
}
Assert-TracyListener

$out = Join-Path (Get-LocalFullPath $OutputRoot) ("tracy-$GameProcessId-" + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmssZ') + '-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $out -Force | Out-Null
$trace = Join-Path $out 'capture.tracy'
$record = [ordered]@{
    schema_version = 1
    pid = $observed.pid
    executable = $observed.executable
    process_start_filetime = $observed.started
    backend = $observed.pair.image
    backend_sha256 = $observed.pair.image_sha256
    pdb_sha256 = $observed.pair.pdb_sha256
    codeview = $observed.loaded
    tool = $tool.FullName
    port = $Port
    requested_seconds = $Seconds
    started_utc = $null
    stopped_utc = $null
    trace_sha256 = $null
    collector_exit = $null
    post_capture_identity_verified = $false
    game_exited = $false
    error = $null
    note = 'CPU-zone capture only. Diagnostic instrumentation has overhead. No game settings changed. Finish before exiting the game; review local paths and metadata before sharing.'
}
try {
    Assert-SameProcess $observed (Get-InjectedBackend $GameProcessId)
    Assert-TracyListener
    $record.started_utc = [DateTime]::UtcNow.ToString('o')
    Write-Host "Recording up to $Seconds seconds from the selected game on loopback. Keep settings unchanged."
    $capture = Invoke-TracyCollector @('-a','127.0.0.1','-p',"$Port",'-s',"$Seconds",'-m','10','-o',$trace) ($Seconds + 60)
    $record.collector_exit = $capture.exit
    $capture.output | Set-Content -LiteralPath (Join-Path $out 'collector.log') -Encoding utf8
    if ($capture.exit -ne 0 -or !(Test-Path -LiteralPath $trace -PathType Leaf) -or (Get-Item -LiteralPath $trace).Length -eq 0) {
        throw 'Tracy collector did not save a valid capture file.'
    }
    $observed.game.Refresh()
    $record.game_exited = $observed.game.HasExited
    if (!$record.game_exited) {
        Assert-SameProcess $observed (Get-InjectedBackend $GameProcessId)
        $record.post_capture_identity_verified = $true
    }
    $record.trace_sha256 = (Get-FileHash -LiteralPath $trace).Hash.ToLowerInvariant()
    Write-Host "Capture saved: $trace"
    if ($record.game_exited) { Write-Warning 'Game exited during capture; final frames may be incomplete.' }
} catch {
    $record.error = $_.Exception.Message
    throw
} finally {
    $record.stopped_utc = [DateTime]::UtcNow.ToString('o')
    $record | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $out 'capture.json') -Encoding utf8
}
