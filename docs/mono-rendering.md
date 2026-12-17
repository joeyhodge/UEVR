# Mono rendering (experimental)

This opt-in feature is available on `eBaseballfocused`, `uevr-dibr-optin-safe`, and
`UEVRMono+DIBR+UEVR`. It does not change the default
rendering method. Select **Mono (Experimental)** in the injector or in
**VR / Unreal / Rendering Method**. Its saved `VR_RenderingMethod` ID is **5**;
Native, Synced, AFR and the two DIBR IDs remain 0 through 4.

## What it does

- Renders one centered, head-tracked engine view and copies that current image
  into both OpenXR eye regions every frame. It does not alternate eyes, reuse
  the previous eye, or synthesize depth like DIBR.
- Uses a symmetric union projection with separately validated per-eye crops.
  Both submitted views describe the same centered rendered pose. Calibrated
  eye rotations are transformed into that common optical basis, not discarded.
  Submitted FOVs match the actual integer-pixel crops, including rounded edges.
- Retains UEVR's double-wide engine allocation to avoid a new engine render
  target layout/lifetime contract. Only the left region supplies scene pixels.
  This reduces scene-view work but does not halve allocation size or guarantee
  an FPS improvement.
- Leaves UI extraction and spectator routing in their existing paths. Native
  Fix, Ghost Fix/bootstrap, DIBR and scene-depth submission are ineffective in
  Mono; their saved preferences are not erased.

There is no binocular scene depth. Compositor UI may still have separate depth.
Image quality, comfort and performance require testing in each game/headset.

## Supported path and rejection behavior

Implemented for **DX11 or DX12 with OpenXR** and a validated single-view main
family/scene source. Eye calibration/cant is supported when both frusta fit a
finite forward-facing common perspective; horizon-crossing rays fail closed.
The engine renders in the left optical orientation at the midpoint of the eyes.
OpenXR maps the submitted common-pose crops to each physical display (as allowed
by [XrCompositionLayerProjectionView](https://registry.khronos.org/OpenXR/specs/1.1/man/html/XrCompositionLayerProjectionView.html)).
OpenVR Mono is not implemented. Extreme Compatibility, split-screen, 2D Screen Mode,
SceneView compatibility, stereo emulation, and the restricted NASCAR rendering
paths are not eligible.

Dune's separate **Dune OpenVR World-Off Menus (Experimental)** option is for
Steam DX12 Native Stereo, not Mono. It leaves the rendering method alone.
Only a live viewport whose verified Draw path reports world rendering disabled
can submit the menu by itself. Ordinary menus with a rendered world and
unrecognized builds retain the original path.

The scene copy requires a matching, single-sample, single-mip, non-array BGRA8
source/destination on the same device. Unexpected formats, missing hooks,
ambiguous/auxiliary views and stale frame identities fail closed rather than
submitting an unrelated or previous eye. No new engine-layout offsets or UI
scanner exceptions are introduced.

A rejected request leaves the previous rendering method running. If a required
capability disappears while Mono is already active, submission stops with an
in-game status; select a supported method to exit through the same retirement
transaction. An unsupported saved mode ID is preserved and explicitly reported,
not silently converted to another mode.
While awaiting a valid scene, a ready Mono backbuffer is still cleared to avoid
desktop feedback/flicker. No new clear work is queued during resource retirement.

## Startup and live switching

ImGui, config reload and Lua/API requests all use the same transition:

1. Stop new component copies and wait for an in-flight Native Fix OpenXR worker
   to finish, if present.
2. Poll existing DX12 consumer fences, or an immediate-context DX11 event query.
   A changed/cancelled request cannot reuse an earlier retirement acknowledgement.
3. Commit the method and generation together at a game-frame boundary.
4. Rebuild component resources and projection history, clear old parity/capture
   state, and wait for a fresh matching main-view pose, projection and scene.

Starting with Mono selected uses this same transaction; it does not require
manually selecting another renderer first. Live transitions do not intentionally
require reinjection. They can remain waiting while gameplay/rendering is stopped
or required evidence is unavailable. A paused game may need to resume to finish
the switch. DX11 retains source ownership through image reuse and retires copies
before rebuilding; DX12 retains each source through its image's command fence.

## Verification and first HMD test

Offline checks cover stable IDs, old-mode policy outcomes, unknown profile values,
startup/live/config transitions, rapid cancellation, concurrent method/generation
publication, geometry/crops and stale-frame rejection. Geometry fixtures include
the captured WMR 0.4-degree inter-eye calibration, yaw/pitch/roll, asymmetric FOV,
quaternion signs, stage/view-space agreement, pixel rounding and horizon rejection.
DX11 and DX12 WARP tests
execute the actual copy helpers and read back both output regions across resize,
including invalid-source rejection. DX12 also tests state restoration and checks
the debug message queue when the debug layer is available. Frontend ID tests run
for both DIBR and non-DIBR option lists.

These checks are **not** HMD/game validation. Before treating the mode as stable:

1. Record a working Native/Synced baseline in a DX11 game and a DX12 game.
2. Switch into Mono during gameplay; check current identical scene content,
   tracking, head turns, UI, spectator, controller attachments and recentering.
3. Switch back to Native, Synced/Ghost and DIBR where supported; confirm their
   saved settings and rendering recover. Repeat several times, including quick
   cancelled requests and config reload.
4. Test injection with Mono saved, menu/pause/inventory, level travel, resolution
   changes and session loss/re-entry. Repeat with One Frame Lag on and off.
5. Export Hook Provenance/diagnostics if a transition remains waiting. The support
   bundle includes requested/effective mode, generation and Mono status. Compare
   CPU/GPU timings at identical resolution/settings before judging performance.

## Dune UI-only menus

Dune: Awakening (validated Steam UE5.2.1, DX12/OpenXR) can deliberately stop
rendering the world for inventory/settings screens. Those frames do not enter
`BeginRenderingViewFamily`, so they cannot satisfy Mono's real-scene gate.
An independent, read-only Draw/getter/setter contract identifies the viewport's
world-suppression bit; live engine ownership and class layout must also match.
This reader is not enabled for an unverified image/layout or the GDK executable.

While that suppression is current, Mono submits the game's full UI image in the
normal runtime UI layer for both eyes, without copying or projecting a world
image. It does not force world rendering, call `SetEnableWorldRendering`, alter
menu behavior or change saved settings. UI alpha inversion, normal layer shape
and placement, ImGui and the enabled desktop mirror are retained. UI-only menus
use runtime layers rather than the optional per-eye UI projection experiment.

Each UI-only frame uses its own normal OpenXR wait/begin/end lifecycle and
display time, independently of game-thread scene-pose extrapolation. It never
publishes a scene pose or projection. Source/device/extents are checked, source leases survive through
copy retirement, and a layer is submitted only after a confirmed queued copy and
image release. Uncertain images are quarantined instead of entering the legacy
indefinite-fence recovery. Returning to the world requires a newly rendered
scene with a newer pose; an old scene is never retimed to a UI-only wait.
UI drawing buffers are committed on this path, and retiring UI consumers retain
their resources and descriptor heaps across menu closure and resolution changes.

No extra checkbox is needed: this path is limited to the already opt-in Mono
method and the validated suppression case. Main/pause menus with a rendered
background keep the existing Mono scene path. Other games, DIBR, Native,
Native Fix and Synced keep their existing paths.

Offline contract, owner/clock/transition and DX12 WARP pixel/state checks do not
replace the HMD test: compare inventory/settings, background-rendered Escape
menu, repeated close/reopen, head movement, ImGui, resize and switching back to
Native. Status distinguishes an active UI-only menu from a fresh world scene.

## Optional per-eye UI composition (Mono/DIBR)

In **Overlay Options**, select **UI Composition (Mono/DIBR) -> Per-eye projection
(experimental)** to test an alternative to the normal runtime quad layers.
The default remains **Runtime layers (default)**; the profile key
`UI_PerEyeComposition_MonoDIBR` enables this only with the explicit value `1`.
Native, Native Fix, Synced, AFR, OpenVR and 2D Screen Mode do not use this path.

For OpenXR DX11/DX12, this copies acquired, validated game-UI and ImGui images
into owned snapshots, then renders each quad separately for the actual XR eyes.
Those transparent projection layers follow scene processing: they never enter
DIBR's depth warp or alter the scene texture. Original placement, physical size,
input hit testing, layer order and selected alpha handling are retained. The
original quads are replaced only when every selected UI layer is ready, avoiding
duplicate or partially missing UI.

Only full-image, both-eye, premultiplied-alpha BGRA8 quad layers in UEVR's stage
or view space are supported initially. Cylinders, unknown formats/spaces/flags,
missing poses, resource limits and unavailable images retain the original layers.
A runtime submission rejection disables this optional generation until toggled.
Copy/projection resources retire before reuse or destruction; switching the
option off polls retirement without waiting on the render thread.

This adds GPU work and VRAM use, and is **not a confirmed fix for HMD waviness**.
It is not supersampling or a runtime reprojection control. Projection coverage is
limited to the submitted eye FOV; late head motion can expose its boundaries.
Existing runtime quads remain preferable when this path offers no improvement.

For the first test, leave alpha handling **Unchanged** and compare only this
option on/off in the same scene. Check HUD/menu borders, ImGui, transparency,
head motion, UI placement and mouse/controller hits in both Mono and DIBR. Also
check repeated toggles, resize, level travel and returning to Native/Synced. The
DX11/DX12 WARP pixel/lifecycle tests do not replace those HMD/runtime checks.

The implementation follows OpenXR's
[projection layer pose/space contract](https://registry.khronos.org/OpenXR/specs/1.1/man/html/XrCompositionLayerProjection.html)
and [swapchain retirement requirements](https://registry.khronos.org/OpenXR/specs/1.1/man/html/xrDestroySwapchain.html).

## Attribution

The feature concept and single-centered-view integration are adapted from
[Noniv's UEVR Mono proposal, praydog/UEVR PR #442](https://github.com/praydog/UEVR/pull/442)
(reviewed revision `566ffc4fb52ffdd73f00c0b49a869470e8b3d9e3`). This fork adds separate
DX11/DX12 copy/lifetime paths, stable ID 5 alongside DIBR, guarded transitions,
frame/geometry validation, frontend integration and offline tests rather than
applying the upstream patch wholesale. Existing project licensing applies.
