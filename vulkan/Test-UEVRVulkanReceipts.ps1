#requires -Version 7.0
# Validate the full transfer journal, not just the shorter marker sample.
param(
    [Parameter(Mandatory)][string[]]$Events,
    [Parameter(Mandatory)][string[]]$SimulatorLines,
    [Parameter(Mandatory)][uint64]$Generation,
    [switch]$GpuMailbox
)
$ErrorActionPreference='Stop'
$gpu=[int]$GpuMailbox.IsPresent
$retired=@($Events -cmatch '^event=factory_retire ')
$transport=@($SimulatorLines -cmatch '^Live GPU ')
if ($retired.Count -ne 1 -or $retired[0] -cnotmatch "^event=factory_retire gpu=$gpu " -or
    $transport.Count -ne $gpu -or ($gpu -and
        $transport[0] -cnotmatch '^Live GPU frames=90 cpu_pixel_mailbox_bytes=0 input_verification_bytes=[1-9]\d*$')) {
    throw 'Missing or inconsistent GPU transport or retirement evidence.'
}
$pairs=@{}
foreach ($pair in ($Events -cmatch '^event=factory_pair ')) {
    if (!$Generation -or $pair -cnotmatch "^event=factory_pair present=([1-9]\d*) frame=([1-9]\d*) request=([1-9]\d*) generation=$Generation$" -or
        $pairs.ContainsKey($Matches[1])) {throw 'Invalid or duplicate published pair.'}
    $pairs.Add($Matches[1],($Matches[2]+':'+$Matches[3]))
}
$lastPresent=$lastFrame=[uint64]0
$joined=0
foreach ($ack in ($SimulatorLines -cmatch '^ack ')) {
    if ($ack -cnotmatch '^ack frame=(\d+) request=(\d+) dx=-?[\d.]+ qy=-?[\d.]+ present=(\d+)$' -or
        [uint64]$Matches[3] -le $lastPresent -or [uint64]$Matches[1] -le $lastFrame -or
        $pairs[$Matches[3]] -cne ($Matches[1]+':'+$Matches[2])) {
        throw 'Missing or mismatched presentation for an acknowledged pose.'
    }
    $lastFrame=[uint64]$Matches[1]
    $lastPresent=[uint64]$Matches[3]
    ++$joined
}
if ($joined -ne 90) {throw 'Incomplete receipt set.'}
[pscustomobject]@{ Retired=$retired[0]; Matched=$joined }
