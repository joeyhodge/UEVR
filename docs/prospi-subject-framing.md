# ProSpi subject framing experiment

Subject Framing is a default-off option inside the advanced Mode 3 Authored
Focus controls. It is separate from player preservation, camera calibration,
and the existing authored look-at guard. The two editions share an executable
basename, so the option uses a different setting for each independently
validated camera layout:

- `VR_ProSpiSubjectFramingEBaseball`
- `VR_ProSpiSubjectFraming2025`

**Observe** does not change the image or enable other diagnostics. With Match
Game FOV and Dolly enabled in DX12/OpenXR Native Stereo, it records at most two
`[ProSpi][SubjectFraming]` samples per second in the normal UEVR log. Play the
walk-up and interview cuts normally; no manual markers are required. Include
the stadium and which cut you saw when sharing the log. Turn Observe off for
performance comparisons.

The sample includes the current input pose, applied and manual offsets, native
camera status and lens, and raw XR tangents when available without waiting.
`matched` means the sampled authored pose agrees with the input position and
rotation. It does not establish the exact rendered eye pair or the subject
owner. The native camera address can be reused across cuts; view/frame/epoch
fields are correlation aids, not authored shot IDs.

## Correction gates

**Correct is locked in this build.** A profile with mode 2 saved still only
observes. The installed eBaseball and ProSpi 2025 binaries match their
existing camera-path code witnesses. The native player bounds contracts
describe player geometry, not the batter or the interview participants for
a given cut. Known camera categories, authored look-at points, the nearest
player, and the final camera pointer do not prove that binding.

The offline policy in `src/mods/vr/ProSpiSubjectFraming.hpp` can evaluate a
verified packet. It requires all participants, the exact cut/scene/frame and
main stereo family, and a valid floor. Use whole-body bounds only when the
stock camera shows them fully; an intentional close-up needs separately
verified head/torso bounds. Both eyes must retain every required subject.
When the baseline fully shows the subjects, a headroom or size difference
alone does nothing. On a definite crop, the policy prefers the closest fit
within the safe dolly/lift window, without changing the authored aim, roll,
lens or manual offsets. It rejects results outside the 3% edge margin,
5 percentage-point headroom tolerance, or 75-125% authored height range.

A lateral fallback is limited to the smallest feasible signed 5-20 cm step
at cut entry, only after dolly/lift fails on a horizontal crop. It needs a
current stadium-specific static clear-space certificate that excludes
participants and unknown movers along the full swept path of both eyes. An
accepted side does not change within a cut. If proof is lost or the baseline
recovers, the side is retired until another cut. Neither camera proximity nor
an unverified geometry query can grant clearance.

## Before live correction

1. Trace the native sequence and participant selection independently in both
   installed editions. Capture a batter walk-up, an interview including all
   intended participants, and same-location gameplay/replay controls. Bind
   model and region to the same generation as the actual camera publish.
2. Join that binding to the exact neutral left/right main-view packet before
   either eye can consume a correction. A missing frame, extra view family,
   level or mode transition, or unsupported lens must keep the existing shot.
   Measure observation overhead separately from stock performance.
3. Use repeatable, read-only stadium geometry evidence for lateral. Keep
   lateral locked until both editions and each eligible variant are checked.

The framing suite exercises synthetic complete packets and the existing
recorded camera fixtures. These tests are not proof of a live role binding,
an actual viewport pair, or a stadium clearance certificate.
