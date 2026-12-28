#requires -Version 7.0
$ErrorActionPreference='Stop'
$sample='event=classic_sequence present=55 source=7 passes=4 triangles=3 copy=1 rejected_stage=0x2000 ambiguous=1 repeated=2 order=LRRFC pipelines=ABAC- draw_counts=11120 loads=CLLL- shape=TTTI- indices=AAAB- views=ABAA- commands=ABBCD vertices=pFps- slices=0000- areas=FFFF- compositing=WWWA- slate=...S-'
$ack='ack frame=100 request=9 dx=0.0800 qy=0.1045 yaw=54.0'
$pose='event=present_pose present=55 frame=100 request=9 generation=2 handoff=0 image_access=0'
$events=@(
    'event=backend_observer pid=3 device=7 ready=1 image_access=0'
    'event=chain device=7 generation=2 old=0 extent=1280x720'
    'event=present_markers installed=1 restored=1 unreliable=0 matched=1 image_access=0'
    $sample
    $pose
)
$sim=@('UEVRBackend camera owner=3',$ack,'camera only centered=1 moved=1 returned=1 projections=0 restored=1')
function Report($lines=$events,$receipts=$sim) {
    & "$PSScriptRoot\Get-UEVRVulkanSlateReport.ps1" -Events $lines -SimulatorLines $receipts
}
function Reject($lines,$receipts=$sim) {
    try { $null=Report $lines $receipts } catch {return}
    throw 'Ambiguous or mismatched input was not rejected'
}
$result=Report
if (!$result.Moving -or !$result.Acknowledged -or !$result.Ambiguous -or
    $result.Comparison -ne 'menu-pattern' -or $result.Widgets -ne 1 -or $result.RejectedWait -cne '0x2000') {
    throw 'Lost exact overlap or repeated-right/transfer warning'
}
$late=Report ($events -replace 'sequence present=55','sequence present=56')
if ($late.Acknowledged -or $late.Moving) {throw 'Adjacent presentation inherited a pose'}
$absent=Report $events ($sim -notmatch '^ack ')
if ($absent.Acknowledged -or $absent.Moving) {throw 'Missing receipt inherited a pose'}
foreach ($bad in @('order=LRFFC','commands=ABBBD','draw_counts=12120','views=ABAB-','vertices=FFps-',
                   'slices=00V0-','areas=FRFF-','loads=CLCL-','slate=...M-','compositing=WWWX-','slate=...')) {
    $field=$bad.Split('=')[0]
    $row=Report ($events -creplace "$field=\S+",$bad)
    if ($row.Comparison -eq 'menu-pattern') {throw "Unexpected menu signature: $bad"}
}
Reject ($events + $sample)
Reject ($events + $pose)
Reject $events ($sim + $ack)
Reject $events ($sim -replace 'owner=3','owner=4')
Reject $events ($sim -replace 'request=9','request=8')
Reject ($events -replace 'generation=2 handoff','generation=1 handoff')
Reject ($events + 'event=chain device=7 generation=3 old=2')
Reject ($events -replace 'restored=1','restored=0')
Reject ($events + 'event=device_lost device=7')
'Offline Slate sequence and simulator correlation tests passed.'

$pairs=foreach ($i in 1..90) {
    "event=factory_pair present=$(100+2*$i) frame=$(1000+$i) request=$(10+3*$i) generation=3"
}
$acks=foreach ($i in 1..90) {
    "ack frame=$(1000+$i) request=$(10+3*$i) dx=-0.0100 qy=0.0000 present=$(100+2*$i)"
}
$cpu=$pairs+'event=factory_retire gpu=0 aged=0'
$gpu=$pairs+'event=factory_retire gpu=1 aged=0'
$lines=$acks+'Live GPU frames=90 cpu_pixel_mailbox_bytes=0 input_verification_bytes=12'
function CheckPairs($log,$output,[switch]$external,[switch]$bad) {
    try {
        $journal=& "$PSScriptRoot\Test-UEVRVulkanReceipts.ps1" -Events $log -SimulatorLines $output -Generation 3 -GpuMailbox:$external
    } catch { if ($bad) {return}; throw }
    if ($bad -or $journal.Matched -ne 90) {throw 'Unexpected live receipt result'}
}
CheckPairs $cpu $acks
CheckPairs $gpu $lines -external
CheckPairs $gpu $acks -external -bad
CheckPairs $cpu $lines -bad
CheckPairs $gpu ($lines -creplace 'request=13 ','request=12 ') -external -bad
CheckPairs ($gpu+$pairs[0]) $lines -external -bad
CheckPairs $gpu ($lines[1..90]) -external -bad
CheckPairs ($gpu -creplace 'generation=3','generation=2') $lines -external -bad
'Host and GPU receipt correlation tests passed.'
