[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$UE6Source,

    [string]$BaselineSource,

    [string]$ManifestPath
)

$ErrorActionPreference = 'Stop'

function Get-SnapshotHash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
    finally { $sha.Dispose(); $stream.Dispose() }
}

if ([string]::IsNullOrWhiteSpace($ManifestPath)) {
    $ManifestPath = Join-Path $PSScriptRoot 'ue6-snapshot.json'
}

function Resolve-SourceRoot {
    param([string]$Path, [string]$Label)

    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        throw "$Label source root does not exist: $Path"
    }

    return (Resolve-Path -LiteralPath $Path).Path
}

function Get-SnapshotVersion {
    param([string]$Root)

    $versionPath = Join-Path $Root 'Engine\Build\Build.version'
    if (-not (Test-Path -LiteralPath $versionPath -PathType Leaf)) {
        throw "Build.version is missing: $versionPath"
    }

    return Get-Content -LiteralPath $versionPath -Raw | ConvertFrom-Json
}

function Test-ExpectedVersion {
    param(
        [object]$Actual,
        [object]$Expected,
        [string]$Label,
        [System.Collections.Generic.List[string]]$Failures
    )

    if ($Actual.MajorVersion -ne $Expected.major -or
        $Actual.MinorVersion -ne $Expected.minor -or
        $Actual.PatchVersion -ne $Expected.patch) {
        $Failures.Add(
            "$Label version is $($Actual.MajorVersion).$($Actual.MinorVersion).$($Actual.PatchVersion); expected $($Expected.major).$($Expected.minor).$($Expected.patch)")
    }
}

if (-not (Test-Path -LiteralPath $ManifestPath -PathType Leaf)) {
    throw "Snapshot manifest does not exist: $ManifestPath"
}

$manifest = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json
if ($manifest.schemaVersion -notin @(1, 2, 3)) { throw 'Unsupported UE6 snapshot manifest schema' }
$paths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($entry in $manifest.files) {
    if ([IO.Path]::IsPathRooted($entry.path) -or $entry.path -notmatch '^Engine/' -or
        $entry.path -match '(^|[/\\])\.\.([/\\]|$)' -or $entry.path -match ':' -or
        -not $paths.Add($entry.path)) { throw "Unsafe or duplicate snapshot path: $($entry.path)" }
    $targetAbsent = $manifest.schemaVersion -eq 3 -and $null -eq $entry.targetSha256
    $baselineUnrecorded = $manifest.schemaVersion -eq 3 -and $entry.baselineCoverage -eq 'unrecorded'
    if (-not $entry.PSObject.Properties['targetSha256'] -or -not $entry.PSObject.Properties['baselineSha256'] -or
        ($targetAbsent -and $null -eq $entry.baselineSha256) -or
        (-not $targetAbsent -and $entry.targetSha256 -notmatch '^[0-9a-fA-F]{64}$') -or
        ($baselineUnrecorded -and $null -ne $entry.baselineSha256) -or
        ($null -ne $entry.baselineSha256 -and $entry.baselineSha256 -notmatch '^[0-9a-fA-F]{64}$') -or
        ($manifest.schemaVersion -eq 1 -and $null -eq $entry.baselineSha256)) { throw "Invalid hash for $($entry.path)" }
}
$targetRoot = Resolve-SourceRoot -Path $UE6Source -Label 'UE6'
$baselineRoot = if ($BaselineSource) {
    Resolve-SourceRoot -Path $BaselineSource -Label 'Baseline'
} else {
    $null
}

$failures = [System.Collections.Generic.List[string]]::new()
$warnings = [System.Collections.Generic.List[string]]::new()
$results = [System.Collections.Generic.List[object]]::new()

Test-ExpectedVersion -Actual (Get-SnapshotVersion $targetRoot) -Expected $manifest.target.version -Label $manifest.target.name -Failures $failures
if ($baselineRoot) {
    Test-ExpectedVersion -Actual (Get-SnapshotVersion $baselineRoot) -Expected $manifest.baseline.version -Label $manifest.baseline.name -Failures $failures
}

foreach ($entry in $manifest.files) {
    $relativePath = $entry.path -replace '/', [IO.Path]::DirectorySeparatorChar
    $targetPath = Join-Path $targetRoot $relativePath
    $targetStatus = 'match'

    if ($manifest.schemaVersion -eq 3 -and $null -eq $entry.targetSha256) {
        $targetStatus = if (Test-Path -LiteralPath $targetPath) { 'unexpected' } else { 'reviewed-absent' }
    } elseif (-not (Test-Path -LiteralPath $targetPath -PathType Leaf)) {
        $targetStatus = 'missing'
    } else {
        $targetHash = Get-SnapshotHash $targetPath
        if ($targetHash -ne $entry.targetSha256) {
            $targetStatus = 'changed'
        }
    }

    $baselineStatus = 'not-checked'
    if ($baselineRoot) {
        $baselinePath = Join-Path $baselineRoot $relativePath
        if ($manifest.schemaVersion -eq 3 -and $entry.baselineCoverage -eq 'unrecorded') {
            $baselineStatus = 'not-recorded'
        } elseif ($null -eq $entry.baselineSha256) {
            $baselineStatus = if (Test-Path -LiteralPath $baselinePath) { 'unexpected' } else { 'reviewed-absent' }
        } elseif (-not (Test-Path -LiteralPath $baselinePath -PathType Leaf)) {
            $baselineStatus = 'missing'
        } else {
            $baselineHash = Get-SnapshotHash $baselinePath
            $baselineStatus = if ($baselineHash -eq $entry.baselineSha256) { 'match' } else { 'changed' }
        }
    }

    $results.Add([pscustomobject]@{
        Severity = $entry.severity
        Area = $entry.area
        Target = $targetStatus
        Baseline = $baselineStatus
        Path = $entry.path
    })

    foreach ($snapshot in @(
        [pscustomobject]@{ Label = 'target'; Status = $targetStatus },
        [pscustomobject]@{ Label = 'baseline'; Status = $baselineStatus }
    )) {
        if ($snapshot.Status -in @('match', 'not-checked', 'not-recorded', 'reviewed-absent')) {
            continue
        }

        $message = "$($entry.area): $($snapshot.Label) $($snapshot.Status) ($($entry.path))"
        if ($entry.severity -eq 'critical') {
            $failures.Add($message)
        } else {
            $warnings.Add($message)
        }
    }
}

$results | Format-Table -AutoSize

if ($warnings.Count -gt 0) {
    Write-Warning ("Support-file drift detected:`n - " + ($warnings -join "`n - "))
}

if ($failures.Count -gt 0) {
    Write-Error ("UE6 snapshot validation failed:`n - " + ($failures -join "`n - "))
    exit 1
}

Write-Host "UE6 snapshot validation passed for $($manifest.target.name) ($($manifest.target.archiveCommit))."
if ($baselineRoot) {
    Write-Host "Baseline validation passed for $($manifest.baseline.name) ($($manifest.baseline.archiveCommit))."
    $unrecorded = @($results | Where-Object Baseline -eq 'not-recorded').Count
    if ($unrecorded) {
        Write-Host "$unrecorded target paths had no recorded baseline hash; only their target hashes were checked."
    }
}

exit 0
