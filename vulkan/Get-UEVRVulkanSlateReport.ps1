#requires -Version 7.0
# Retrospective comparison only. Neither the sequence nor the presentation
# markers prove that a command buffer is safe to read or submit.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string[]]$Events,
    [Parameter(Mandatory)][string[]]$SimulatorLines
)
$ErrorActionPreference='Stop'
function Read-Fields([string]$Line) {
    $fields=@{}
    foreach ($word in $Line.Split(' ')) {
        $pair=$word.Split('=',2)
        if ($pair.Count -ne 2 -or !$pair[0] -or !$pair[1]) {throw 'Incomplete observer record.'}
        $fields.Add($pair[0],$pair[1])
    }
    return $fields
}

# The Vulkan view/command letters are meaningful ONLY inside one record.
# Compare the Epic 588266 menu signature, not fixed draw counts, resource IDs
# or a numeric difference between game and presentation frame counters.
function Compare-Menu($Row) {
    $n=[int]$Row.passes
    if ($n -lt 4 -or $n -ge 24 -or $Row.copy -ne '1') {return 'incomplete'}
    foreach ($name in 'order','pipelines','draw_counts','loads','shape','indices','views','commands',
                      'vertices','slices','areas','compositing','slate') {
        if ($Row[$name].Length -ne $n+1) {return 'incomplete'}
    }
    if ($Row.order -cnotmatch '^LRRF[FX]*C$' -or $Row.repeated -ne '2' -or $Row.ambiguous -ne '1' -or
        $Row.pipelines -cnotmatch '^ABA' -or $Row.draw_counts -cnotmatch '^111' -or
        $Row.vertices -cnotmatch '^pFp' -or $Row.shape -cnotmatch '^TTTI' -or
        $Row.indices -cnotmatch '^AAAB' -or $Row.compositing -cnotmatch '^WWW') {return 'different-prefix'}
    if ($Row.views -cnotmatch '^ABA+-$' -or $Row.commands -cnotmatch '^ABBC[C-X]*[D-X]$' -or
        $Row.loads -cnotmatch '^CL+-$' -or $Row.slices -cnotmatch '^0+-$' -or
        $Row.areas -cnotmatch '^F+-$') {return 'different-target-or-command'}
    if ($Row.slate -cnotmatch '^\.\.\.S[.S]*-$') {return 'mixed-or-missing-slate'}
    for ($i=3;$i -lt $n;++$i) {
        if ($Row.slate[$i] -ceq 'S') {
            if ($Row.order[$i] -cne 'F' -or $Row.shape[$i] -cne 'I' -or $Row.vertices[$i] -cnotin 's','S','?' -or
                $Row.compositing[$i] -cnotin 'A','P','B') {return 'different-widget-blend'}
        } elseif ($Row.vertices[$i] -cne 'F' -or $Row.shape[$i] -cne 'T' -or
                  $Row.compositing[$i] -cne 'W') {return 'unclassified-effect'}
    }
    return 'menu-pattern'
}

$owner=@($Events -cmatch '^event=backend_observer ')
$chain=@($Events -cmatch '^event=chain ')
$summary=@($Events -cmatch '^event=present_markers ')
if ($owner.Count -ne 1 -or $owner[0] -cnotmatch '^event=backend_observer pid=([1-9]\d*) device=(\d+) ready=1 image_access=0$') {
    throw 'Expected one isolated observer.'
}
$game=$Matches[1]; $device=$Matches[2]
$simOwner=@($SimulatorLines -cmatch '^UEVRBackend camera owner=')
if ($simOwner.Count -ne 1 -or $simOwner[0] -cne "UEVRBackend camera owner=$game" -or
    !($SimulatorLines -cmatch '^camera only .*projections=0 restored=1$') -or
    $summary.Count -ne 1 -or $summary[0] -cnotmatch '^event=present_markers installed=1 restored=1 unreliable=0 .*image_access=0$' -or
    ($Events -cmatch '^event=(live_|device_lost|backend_tracking|snapshot|frame |unmatched)')) {
    throw 'Expected a restored camera-only session with present markers.'
}
if ($chain.Count -ne 1 -or $chain[0] -cnotmatch "^event=chain device=$device generation=([1-9]\d*) old=0 ") {
    throw 'Cannot join presentation numbers across devices or generations.'
}
$generation=$Matches[1]
$acks=@{}; $poses=@{}; $frames=@{}; $seen=@{}
foreach ($line in $SimulatorLines -cmatch '^ack frame=') {
    if ($line -cnotmatch '^ack frame=(\d+) request=(\d+) dx=(-?\d+(?:\.\d+)?) qy=(-?\d+(?:\.\d+)?) ') {
        throw 'Invalid simulator receipt.'
    }
    $moving=[Math]::Abs([double]$Matches[3]) -gt 0.05 -and [Math]::Abs([double]$Matches[4]) -gt 0.07
    $acks.Add($Matches[1],@{Request=$Matches[2]; Moving=$moving})
}
foreach ($line in $Events -cmatch '^event=present_pose ') {
    $entry=Read-Fields $line
    if ($entry.generation -cne $generation -or $entry.image_access -ne '0' -or $entry.handoff -notin '0','1' -or
        $entry.present -cnotmatch '^[1-9]\d*$' -or $entry.frame -cnotmatch '^\d+$' -or
        $entry.request -cnotmatch '^[1-9]\d*$') {throw 'Invalid presentation or generation change.'}
    $frames.Add($entry.frame,$entry.request)
    $ack=$acks[$entry.frame]
    if ($ack -and $ack.Request -cne $entry.request) {throw 'Simulator request mismatch.'}
    $poses.Add($entry.present,$ack)
}
$markers=Read-Fields $summary[0]
if (!$poses.Count -or $poses.Count -ne [Math]::Min(96,[int]$markers.matched)) {throw 'Missing marker observations.'}
foreach ($line in $Events -cmatch '^event=classic_sequence ') {
    $row=Read-Fields $line
    if ($row.triangles -ne '3') {continue}
    if ($row.present -cnotmatch '^[1-9]\d*$' -or $row.source -cnotmatch '^[1-9]\d*$') {throw 'Invalid sequence ID.'}
    $seen.Add($row.present,$true)
    $ack=$poses[$row.present]
    [pscustomobject]@{
        Present=[uint64]$row.present; Source=[uint64]$row.source; Passes=[int]$row.passes
        Comparison=Compare-Menu $row
        Widgets=([regex]::Matches([string]$row.slate,'S')).Count
        Acknowledged=[bool]$ack; Moving=[bool]($ack -and $ack.Moving)
        Ambiguous=$row.ambiguous -ne '0'; RejectedWait=$row.rejected_stage
    }
}
