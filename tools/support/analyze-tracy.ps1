#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Trace,
    [Parameter(Mandatory)][string]$CsvExport,
    [string]$Baseline,
    [string]$EventsFor,
    [string]$OutputRoot = (Join-Path $env:LOCALAPPDATA 'UEVR\TracyReports')
)
$ErrorActionPreference = 'Stop'

function Resolve-Trace([string]$Path) {
    $item = Get-Item -LiteralPath $Path -ErrorAction Stop
    if ($item.PSIsContainer -or $item.Extension -ine '.tracy' -or $item.Length -eq 0) {
        throw "Expected a nonempty .tracy file: $Path"
    }
    return $item.FullName
}

$traceFile = Resolve-Trace $Trace
$baseFile = if ($Baseline) { Resolve-Trace $Baseline } else { $null }
$tool = Get-Item -LiteralPath $CsvExport
if ($tool.PSIsContainer -or $tool.Name -ine 'tracy-csvexport.exe') {
    throw 'Point CsvExport to the official Tracy 0.15.1 tracy-csvexport.exe.'
}
$version = (& $tool.FullName --version | Out-String).Trim()
if ($LASTEXITCODE -ne 0 -or $version -notmatch '^tracy-csvexport 0\.15\.1 / 460c346') {
    throw "Capture tool does not match the pinned Tracy client: $version"
}

$root = [IO.Path]::GetFullPath($OutputRoot)
$out = Join-Path $root ('tracy-report-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmssZ') + '-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $out -Force | Out-Null

function Export-TraceStats([string]$InputTrace, [string]$Label) {
    $exports = [ordered]@{
        frames = @('-F')
        inclusive = @()
        self = @('-e')
    }
    if ($EventsFor) { $exports.events = @('-u', '-f', $EventsFor) }
    foreach ($kind in $exports.Keys) {
        $file = Join-Path $out "$Label-$kind.tsv"
        # Tabs preserve commas in C++ zone names and source paths.
        & $tool.FullName '-s' "`t" @($exports[$kind]) $InputTrace |
            Set-Content -LiteralPath $file -Encoding utf8
        if ($LASTEXITCODE -ne 0) { throw "Tracy export failed ($Label/$kind)." }
    }
    $rows = @(Import-Csv -LiteralPath (Join-Path $out "$Label-inclusive.tsv") -Delimiter "`t")
    if ($rows.Count -gt 0 -and $rows[0].PSObject.Properties['max_ns']) {
        $rows | Sort-Object { [double]$_.max_ns } -Descending | Select-Object -First 25 |
            Export-Csv -LiteralPath (Join-Path $out "$Label-slowest-zones.tsv") -Delimiter "`t"
    }
}

Export-TraceStats $traceFile 'current'
if ($baseFile) { Export-TraceStats $baseFile 'baseline' }

[ordered]@{
    schema_version = 1
    tool = $version
    trace = $traceFile
    trace_sha256 = (Get-FileHash -LiteralPath $traceFile).Hash.ToLowerInvariant()
    baseline = $baseFile
    baseline_sha256 = $(if ($baseFile) { (Get-FileHash -LiteralPath $baseFile).Hash.ToLowerInvariant() } else { $null })
    event_filter = $EventsFor
    note = 'Times are nanoseconds. CPU zones measure elapsed time, including waits. Inclusive totals overlap. Compare equivalent steady-state windows; startup/partial frames can skew frame statistics. No GPU timestamps are supplied by the UEVR client.'
} | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'report.json') -Encoding utf8
Write-Host "Offline Tracy report: $out"
