# ProSpi Match Day

Open **VR > Camera > ProSpi Match Day**. Experimental switches default off. No
frontend change is needed. The controls do not select a rendering method,
enable Native Fix, change headset resolution or modify the player list.

## Camera and performance

For camera tools use Match Game FOV, Dolly, Auto Camera Sequencer mode 3 and
Authored Focus. Keep the safety guard on. TV placement and the seat require
supported DX12 Native Stereo, a validated game layout and an automatic camera.
Manual overrides, emulation, split-screen and 2D are not test targets.

- **Player Focus distance** (eBaseball 2.4.0) sets the full defensive orbit
  radius in 0.1 m steps from 3 to 10 m. The default is 5.5 m. After a verified
  orbit, **Override distance here** sets a separate radius for that stadium ID.
  Clear the checkbox to inherit the common distance. Save the UEVR profile to
  keep either setting. The slider does not change headset FOV or Life zoom.
  Use automatic Mode 3, standard safety strength and the outfield safety rule,
  without manual offsets. All nine defensive positions are eligible *only*
  when using the same verified orbit. This is not a general ball camera or
  TV adjustment. Different lenses, unrecognized rigs and replays are skipped.
- **Spectator seat > Keep catcher and plate umpire visible** (experimental,
  default off, eBaseball 2.4.0) requires Balanced player preservation. During a
  CPU exhibition, use the game's standard behind-plate camera and try a pinned
  first-base or third-base seat. Check the two session counters during the
  pre-pitch stance, then release the seat. Counters measure renderer overrides,
  not proof of visible pixels. The close field-level seat is deliberately
  excluded. Neither option is changed by Match Day presets.

- **Ease continuous Mode 3 corrections** (eBaseball) smooths recovery only
  between qualifying corrections with unchanged camera ownership. It does not
  hold a correction on a healthy shot or delay an urgent pullback. A candidate
  must still pass the stereo window and floor tests. It also ignores two
  mismatched learned mounts during high pans. On the verified low home
  introduction, a soft ball-follow label can overshoot the aim point before
  reverting to base. Only this wider lens variant can rejoin the base dolly
  early, with fresh aim, stereo, floor and ownership checks. No general
  smoothing or delayed tracking is applied to ball follow.
- **Per-stadium TV placement** (eBaseball) also requires TV Pitching Placement.
  Use Edit detected TV view on a stationary TV camera. Choose All parks to
  set a default, or a park ID for a specific override. Clear an override to
  inherit. IDs refer to the game's table, not a stadium name guessed from
  scenery. Several stadiums use the same authored pose. All five verified
  mounts have independent rows for pitching and direct-owner TV batting.
  Existing By Ballpark and Overhead pitching values remain the fallback.
  For a closer **Overhead pitching** shot, edit the detected row and move
  Dolly past +1600 cm. This opens up to +2100 cm, stopping at least 10 m
  before the game's aim point. The old combined FOV/dolly travel limits
  still apply at +1600 and below. TV batting and the other four cameras
  have no extra range. This does not change headset projection.
  Unknown wrapper states, behind-plate views, unverified batting cameras,
  camera cuts, non-standby phases and replays are not eligible. Lift and side
  are limited to 30 cm either way. The floor guard is not collision detection.
  The FOV slider uses a dolly equivalent, not a change in headset projection.
- **Slow Shot Shadow Relief** (eBaseball, experimental) also recognizes
  the two fixed upper-deck replay mounts, the middle of a deep outfield pan
  and a lateral high sweep behind home. Only sustained slow frames on a
  qualifying camera can trigger the change. It reduces per-object shadow
  resolution, so near shadows can soften too. It skips custom settings.
  Changing mounts or leaving the eligible view releases the override.
  These extra views never request a crowd LOD change. Pinned seats are
  excluded unless the separate extended shadow option is enabled.
- **Extended slow-shot shadows** (eBaseball, default off,
  `VR_ProSpiMatchDayShadowCoverage`) adds the observed high plate pan, two
  side-deck mounts and opposite outfield pan. Includes pinned seats, using
  the *underlying* qualifying game shot, not the seat location. Requires
  Slow Shot Shadow Relief. Added or pinned views require five consecutive
  intervals >=37.5 ms or six >=35.5 ms. Unknown cameras never authorize a
  change. Pinned seats remain ineligible for adaptive crowd LOD.
- **Small preshadow relief** (eBaseball, default off,
  `VR_ProSpiMatchDayPreshadows`) requires ten more consecutive intervals
  >=37.5 ms with shadow relief active. Tries 12 instead of 8 for
  `r.Shadow.MinPreShadowResolution` with the stock 16-texel fade endpoint.
  Small preshadows can fade sooner. This does not resize the shadow cache,
  modify the headset camera, or change player/crowd visibility. Both stages
  restore only values still owned on the same CVar, and release on a rig,
  world, camera-manager or pin transition. Higher priority settings win.
- [Native Fix page checks](native-fix-page-checks.md) is now under
  **VR > Unreal > Native Stereo Fix**. It is off by default and separate
  from Match Day presets. Re-enable it there for this game if you used
  the previous eBaseball-only experiment. Compare the same shot and seat.
- Hiroshima: the stadium guard leaves the visibility of local, freight
  and Nozomi trains to the game, even after they have previously been seen.
  The railway, towers, roofs, stands and spectator visibility are unaffected.
- **Adaptive crowd LOD** (eBaseball, experimental) needs the existing
  Spectator World Cull and LOD overrides. After six consecutive slow
  intervals (at least 35.5 ms) on the qualified backstop or center-replay
  camera, it scales an existing detail boost towards stock, for that shot
  only. At 0.25 the requested slope becomes 0.375. It does not alter the
  culling angles, depth range, roof or player preservation. It cannot
  guarantee every stadium's distant LOD has the same silhouette. Leave it
  off if any spectators disappear. This is separate from shadow relief.
- **Spectator seat** is for observing a CPU exhibition. Pin saves the current
  game pose and offsets, not the tracked head pose. Return to game camera
  releases it; Recall reuses that seat in the same session. The base view
  affects the headset too, not just the desktop. No extra scene pass. The
  seat survives a camera cut under the same owner, but a cut cannot seed a
  new pin or recall. A world/manager change or prolonged camera gap clears it.
  This does not lock the game's own streaming or visibility selection.
- **Short game rumble** uses 35 ms controller pulses at the selected gain
  instead of the usual UEVR XInput translation. It requires actual motor
  commands and active tracked controllers. It does not infer bat contact,
  catches or other gameplay events from camera movement.

The eBaseball quick presets change only easing, rumble, adaptive LOD and
shadow relief. Performance explicitly opts into both quality trade-offs.
Restore custom reverts those switches to the values preceding the first
preset selection in this session. No preset changes TV offsets.

## Stadium seats (eBaseball and ProSpi 2025)

In a CPU exhibition, expand **Spectator seat (Experimental)** and click
**Detect stadium** during a steady automatic Mode 3 shot. Select a seat,
then **Use starting view** or **Use saved seat**. Changing the dropdown
alone never moves the camera. **Return to game camera** releases the seat
without deleting it. **Recall seat** returns to the last session pin.

- Nine starting cameras: home plate (field level and premium), first- and
  third-base dugout sides, behind the pitcher, first- and third-base stands,
  the park's center-field TV mount, and a high broadcast view. These are
  field-facing positions based on recorded cameras, not individual arena
  seat meshes. The center-field origin follows the game's stadium table.
  Visibility is not guaranteed in every park, weather or camera cut.
- To make your own, use **Pin this view** on an existing camera, or select
  a starting view. **Fine-tune pinned view** changes forward/right/height
  in cm and yaw/pitch in degrees relative to the original pin. Click
  **Apply adjustment** once; repeating it does not stack the movement.
  **Reset adjustment** restores that pin. There is no collision scan.
- Choose a custom slot (four per park) or a starting slot. **Store pinned
  view in selected slot** records the current applied pose, not unapplied
  slider edits. Replacing or clearing a saved slot requires confirmation.
  Clear restores the starting view or empties a custom slot without moving
  the active camera. Save the UEVR profile to persist these changes.
- Slots are scoped to the verified match's park ID, not the camera's
  location. Even parks sharing a TV rig have separate slots. The library
  lives in the active backend profile, not in the shared Match Day presets.
  No automatic activation, tracking data or game addresses are saved.
  Failed verification, camera cuts and stale requests cannot select a new
  park seat. If a request is rejected, try again on a steady shot.
- ProSpi 2025 v2.9.0 uses its own match, stadium and live TV checks. Its
  selector has 21 entries rather than 22. Park IDs 19 and 20 use different
  center-field cameras than the corresponding eBaseball IDs. Saved seats
  and favorites stay separate even in a shared profile. A failed stadium
  check leaves the library unavailable; a session pin still works.

## Season Ticket and Director

These modes are for CPU exhibitions, not player-controlled games. They
do not tell the game to start spectating. Use automatic Mode 3 with Native
stereo on D3D12 and keep the existing player, roof and crowd settings.
Neither mode starts automatically from a saved profile.

1. Detect a park, select a starting or stored view and click **Make
   favorite here**. To keep a custom height, distance or angle, apply
   the adjustment and store the pose in that slot. Save your profile.
2. **Use Season Ticket** holds the favorite across eligible camera cuts.
   **Start Broadcast Director** uses it only during a verified live
   pitching TV shot. At other times it leaves the normal camera path in
   place. A parked replay, unknown phase or similar-looking mount is
   not proof of pitching. There is no guessed between-innings switch.
3. In either game you can also arm either choice for the next verified TV
   pitch. This consumes the park from the existing TV proof, not a
   background object search. With no favorite the game camera stays on.
   **Return to game camera** cancels the request and releases the seat.
   Re-arm after travel, lost ownership or leaving automatic Mode 3. In
   2025 the TV check authorizes seat selection only, never eBaseball's
   TV adjustments. The regular match requires the selected primary camera
   and the local fielding side; direct cameras require pitching role 7.
   Both require a matching current packet and a live, non-replay match.

### Smart Broadcast Director and Stadium Fan

Use **Spectator seat > Detect stadium** during a CPU exhibition. Pick a
starting style under **Smart Broadcast Director / Stadium Fan**:

| Style | Pitching seat | Other views by default |
|---|---|---|
| Traditional TV | Behind pitcher | Game / Mode 3 |
| Immersive | Field level behind home | Game / Mode 3 |
| Premium | Park favorite | Stay for live action, release for shows and replays |
| Cinematic | Premium behind home | Game introductions, walk-ups, replays and interviews |
| Stadium Fan | Park favorite | Remain seated, including unclassified cuts |

Use a TV pitching view in the **game** for pitch detection. These styles
use the park's own slots, including any customizations. Pick which kinds
of shot to keep, and when to return. Use **Start / restart this program**
to apply. When all three hold options are checked, seating is continuous.
Otherwise only a verified TV pitch starts the program. Action/presentation
classification uses Mode 3 hints, not exact game event IDs. On an eligible
handoff the game checks must confirm match, park and replay status. An
uncertain handoff gives control to the game. **Resume at next pitch** is
available while the game has control. **Return to game camera** cancels.

To use the detected park's program automatically, arm **Auto-seat** before
the next verified TV pitch. An unconfigured park uses Traditional TV. Arming
does not persist. Profiles store separate programs for each edition and
park; importing a park card or Match Day preset does not import a program.

**Custom seat rotation** replaces the starting seat with a nine-slot list.
You can repeat seats or skip slots. Save any custom or dugout seats first.
Starting requires every assigned seat to resolve. Use the numbered buttons
for manual inning changes or the existing Next/Previous seat controller
shortcuts to move through the list. Changes to a running list require a
restart. Automatic rotation waits for at least 1.25 seconds away from
verified pitching followed by three consecutive pitching samples. This
is a pitching sequence, **not** identification of an inning or batter.

### Recent cuts, dugouts and aiming

- **Pin previous camera > Remember last 8 cuts** retains bounded, neutral
  camera poses in memory, not screenshots or headset poses. It uses existing
  camera identity changes, discontinuities and large changes of pose. It
  skips short or invalid views. Pin or discard a previous entry on a steady
  shot. To make a pin permanent, store it in a seat slot and save the
  profile. Recording is independent of the incident recorder. **Stop and
  forget views** does not release the active seat.
- **Dugout experience** provides four calibration slots per side: inside,
  manager, top step and on deck. Pin a known cut or start from that side's
  existing baseline seat. Apply small adjustments; **Use current pin as
  adjustment origin** allows another step. Inspect sightlines, players and
  the roof before storing. No unverified interior coordinates are supplied.
  These slots are separate from the nine starting positions and four custom
  seats, and are not exported in park cards.
- **Look toward** turns a pinned base camera toward home or the mound.
  Save a scoreboard heading from an adjusted base view to reuse its
  direction in that park. This is not an automatically detected scoreboard
  position. Restore heading returns to the pre-aim pose. Neither head
  tracking nor the game's audio listener is overridden.

**Controller shortcuts** are unassigned by default. On physical XInput
controller 1 hold the configured modifier, then tap an assigned button.
Each chord fires once until released. Buttons still reach the game. The
overlay suppresses commands. Seated recenter uses UEVR yaw recenter and
sets standing height to the current tracked height while pinned. The mark
shortcut requires recording.

**Camera comfort** is opt-in. The pan controls limit vertical and angular
jolts on qualifying continuous presentation shots, not a general low-pass
filter. They never delay safety pullbacks or smooth headset poses.
Seat dimming requires saving the setting and restarting with a runtime
supporting XR_KHR_composition_layer_color_scale_bias. A large seat change
can dim the existing scene projection for up to 160 ms; this does not add
a layer, draw pass, desktop filter or global compositor fade. No fallback
is forced on unsupported runtimes.

**Share this park** uses `prospi_matchday/park-NAME.txt` (4 KiB maximum).
The edition and park must match. A confirmed import replaces that
one row of seats, favorite and, for eBaseball only, TV trims. It never
contains a live pin, tracking pose, activation, controller bindings or
renderer configuration. Save the profile separately to keep these rows.

## Validation experiments

Both are independent and default off. The Native Fix page-check option
remains separate.

- **RHI command image page checks** (`VR_NativeRHICommandPageChecks`):
  same per-profile setting as **VR > Unreal**. Does not depend on a
  camera layout. Native D3D12 only. Only resident, exact read-only
  vtable and execute-read code pages inside the main Windows image can
  take this path. Other protections, DLLs, Wine and uncertain mappings
  keep normal range validation. Command alignment, stack exclusion,
  whole-command writability and module ownership remain mandatory.
- **Single stadium observation per setter** (`VR_ProSpiStadiumSingleCheck`):
  reuse the just-proven component identity for an existing binding in
  one visibility callback only. Never reuse after a native setter or on
  another callback. The original ownership, life flags, mesh, level,
  visibility, world and restoration rules still apply.

## Incident recording

**Record Mode 3 incidents** is session only. Start and stop without clearing.
Use **Export flight CSV** before exiting. Read it in the active profile's
`prospi_matchday` folder. Event 0 contains the most recent 1,024 samples.
Positive IDs are incident windows (96 newest, up to 15 preceding and 15
following samples). Overlapping incidents can share a window. Recording
continues past capacity. Missing samples are possible if the export thread
holds the snapshot lock. The producer never waits for export.

**Mark last 5 seconds** retains 12 separate retrospective windows, up to
360 samples each, even after the rolling ring wraps. Explicit labels take
priority; automatic labels are estimates from crossings, jumps and timing,
not proof of the player's location. These rows have a nonempty `bookmark`
in the flight CSV.

Stop recording before exiting to automatically write a scorecard in
`prospi_matchday/scorecard-*.csv`, or click **Save scorecard now**.
The summary uses the last 216,000 accepted ticks (two hours at 30 Hz),
not overlapping incidents. Clear between matches. Group rows by camera,
5 m source-mount cells and shadow settings, or the first four ticks of
a transition. The 1% low inverts the average of the slowest 1% of tick
intervals and is blank for fewer than 100 samples. Mount groups report
requested check toggles, not proof a particular fast path qualified.
Validation columns are elapsed time for checks observed between samples,
not synchronized GPU costs. Compare like-for-like mounts with the same
seat, stadium, lighting and shadow settings. Use a separate XR trace to
measure actual headset submission intervals; correlation alone cannot
identify what made a pan slow.

- `tick_ms` is the engine tick interval, not a GPU timer or a compositor FPS.
- Flags are a bit mask: 1 stall (50 ms), 2 sustained below 29 ticks per
  second, 4 passed the aim point, 8 abrupt offsets or different per-eye
  corrections, 16 shadow change, 32 possible cut, 64 crowd budget change,
  128 estimated vertical clip, 256 sustained pressure. A cut alone is not a failure.
- `paired` means both offset callbacks were observed for the same camera
  epoch and frame. `eye_offset_delta` compares automatic translations in
  cm, not IPD, physical eye pose or the final rendered pixels.
- Only interpret depth and projected aim when `aim_valid` is set. The
  game look-at point is not a player's bounds. The recorder reuses existing
  pose evidence, including [Observe](prospi-subject-framing.md) samples when
  available. It does not authorize subject-based motion or scan the roster.

## Optional CPU and GPU capture (Steam eBaseball, Windows)

1. Enable **Record Mode 3 incidents** and close the overlay in an exhibition.
2. In an administrator PowerShell, run `tools/support/capture-prospi.ps1`
   (optionally `-PinnedOnly`). No capture or elevation starts in the backend.
   `-CheckOnly` checks the profile definitions and marker filter without
   enabling providers. It cannot verify that recording will start.
3. Play normally. The first new matching SlowWindow in the log after warm-up
   saves a private system-wide ETL under LocalAppData/UEVR/SupportCaptures,
   plus the matched marker. Budget: two 128 MiB memory rings; allow 2 GiB of
   disk headroom. If WPR rejects a provider with 0xc558300c, the script
   retries once with a separately named CPU-only 128 MiB ring (`cpu.etl`).
   Default timeout 12 minutes. No match cancels this instance
   only. The system trace may contain unrelated process names and paths.
4. Export the flight CSV before quitting. Align its sample_ns with trigger.txt
   (Windows steady clock/QPC). Check for dropped events and overlap before
   attributing a stall. Buffered log markers older than 20 seconds are
   ignored. GPU queue events are not individual draw timings, and missing
   GPU execution data must not be treated as zero GPU work.

The recorder detects at least 12 of 16 paired intervals >=37.5 ms, including
unknown rigs. A source cut, pin change, missing pair or interval over 120 ms
breaks the window. Markers are rate limited. Source columns describe the
original camera, even for a pin. Cull and LOD columns are last-observed
uniform inputs/outputs, not visibility counts. Compare only across advancing
cull_calls; player counters are cumulative and may flush in batches. Compare
the same source and seat with one relief option changed at a time.

## Profiles

Use **Share Match Day settings** to export a new named set or load one in
memory. Exchange files are `prospi_matchday/settings-NAME.txt` under the
active profile. Names are limited to 32 ASCII letters, numbers, dashes and
underscores. An existing set is never overwritten. Import does not enable
the underlying camera system. Save the profile separately to persist it.

With a recognized installation path, **Edition profiles** can optionally
seed two independent backend profiles from the last saved `config.txt`,
`cameras.txt`, `camera_calibration.json` and `camera_presets.json` (if
present). Save first. The roots are `prospi_editions/ebaseball` and
`prospi_editions/2025`. The selection is fixed at startup. To return to
shared settings, close the game and rename `prospi_editions/enabled`.
The launcher, plugins and logs still use the original folder. Backups of
the saved files go under `saved_sets`, or `before_reset` before a backend
reset. No automatic synchronization between editions.
