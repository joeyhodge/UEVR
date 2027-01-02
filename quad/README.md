# OpenXR Quad Views pilot

**Credits:** [Letrange-g](https://github.com/Letrange-g) proposed and implemented the original
UEVR Quad View work in [PR #42](https://github.com/joeyhodge/UEVR/pull/42).
[Matthieu Bucchianeri (mbucchia)](https://github.com/mbucchia) developed
[Quad-Views-Foveated](https://github.com/mbucchia/Quad-Views-Foveated) and provided the
[integration review](https://github.com/joeyhodge/UEVR/pull/42#issuecomment-8215217337),
[settings and viewport guidance](https://github.com/joeyhodge/UEVR/pull/42#issuecomment-8231962130)
and [embedding guide](https://github.com/mbucchia/Quad-Views-Foveated/wiki/Developers:-Embedding-in-your-project).
The optional settings client and duplicate-layer handling follow his
[integration demo](https://github.com/joeyhodge/UEVR/pull/42#issuecomment-8240840388).
This pilot adapts that work. It is **not** a merge of the PR's renderer, eye-index heuristics,
actor filters or LOD edits.

## Before switching: check Console/CVars and user_script.txt

**Check the values the game is using, not just the saved profile.** Start
in Native and check again after loading a level or applying graphics settings.
A title can restore 70% resolution in gameplay while a frozen slider still
shows 100%. Changing the OpenXR layer's resolution is not a substitute for
Unreal's 100% screen percentage.

1. **Game settings / Engine.ini, before launch:** choose a supported AA mode,
   100% scale, dynamic resolution off, no vendor upscaler or frame generation.
   Make startup-only changes here, not in a post-injection script. Back up
   existing settings first. See the version and title notes below.
2. **VR > Console/CVars > CVars > Display Console:** type the CVar name
   and inspect the exact matching row. Clear and retype it to refresh.
   Test one command at a time. Editing a CVar slider instead **freezes** it:
   check the Frozen CVars list and the profile's `cvars_standard.txt` and
   `cvars_data.txt` for conflicting values. Don't clear unrelated settings.
3. **Repeat only the commands that worked** in
   `%APPDATA%\UnrealVRMod\<EXE name without .exe>\user_script.txt`, next to
   `config.txt` (not in a `console` or Lua scripts subfolder). For example:
   `%APPDATA%\UnrealVRMod\REANIMAL\user_script.txt`. Use one trusted
   console command per line. Spaces, not INI equals signs; `#` and `;`
   start comments. Do not put a second command after a semicolon.

Example for a game that accepts runtime changes to these two settings:

```text
r.DynamicRes.OperationMode 0
r.ScreenPercentage 100
```

The script runs on a game tick after profile load, **not continuously or
on every map change**. It uses Unreal's console execution path, not the
same setter as UEVRConsole. A Shipping game can reject it. Frozen values
can be reapplied on later ticks. Avoid setting one CVar in multiple places.
The log's "Loading user_script.txt" alone does not prove the file exists
or that the commands took effect. Recheck the live values, the Quad status
in VR > Unreal, and actual gameplay before treating a setup as working.

For comparison, these are **game Engine.ini** lines for built-in TAA on
a verified UE5.2 / 5.3.2 / 5.4.2 / 5.4.4 temporal layout, **not** a user script:

```ini
[SystemSettings]
r.AntiAliasingMethod=2
r.TemporalAA.Upsampling=0
r.DynamicRes.OperationMode=0
r.ScreenPercentage=100
r.EyeAdaptationQuality=2
```

Pick one configuration route for each setting. Use the game's normal exposure
where supported; forcing manual exposure or lowering tonemapper quality can
change Native too. Change AA before injection and restart to compare methods.
To revert, close the game, restore only the settings and profile entries you
changed, then restart in Native. Quad doesn't install a script or edit the INI.

## Build and run

- On `ebaseballquad`, download **uevr-ebaseball-quad-experimental** from the Dev Release workflow.
  The separate **uevr** artifact is the ordinary control, compiled without Quad Views.
  The experimental build includes the layer but does not opt any profile in automatically.
- The CMake switch `UEVR_ENABLE_QUAD_VIEWS` defaults to OFF. Use a separate x64 Release build directory.
  To include the development pilot, configure with `-DUEVR_ENABLE_QUAD_VIEWS=ON` and
  `-DUEVR_QV_EMBED_ZIP=<absolute path to OpenXR-Quad-Views-Foveated-Embed-2.0.1.zip>` using the official
  [2.0.1 release](https://github.com/mbucchia/Quad-Views-Foveated/releases/tag/2.0.1).
  Keep the packaged `quad-views-layer` directory including the notices next to UEVRBackend.dll.
  Only the pilot CI job downloads this pinned archive. CMake checks it before extraction.
  Nothing registers a layer system-wide. A missing layer cannot enable Quad. During
  discovery and instance creation only, suppress the matching implicit copy of
  Quad-Views-Foveated. Other implicit layers are not disabled or reordered. Existing
  explicit path/list overrides still block the pilot; they are not overwritten.
- Use a **verified Win64 layout**: UE4.27.2, UE5.2, UE5.3.2, UE5.4.2, UE5.4.4 or UE5.7 Shipping (see below), UE5.8.4 Development
  (CL 58902052) or UE5.9.0 Development or Shipping (CL 61469031).
  Neither a game name nor a version or changelist alone is sufficient.
  The pilot requires D3D12, non-instanced, one
rendering local player, OpenXR, Native stereo, Game aim, no Native Fix, no roomscale,
  raw projections, zero prediction adjustment, no incompatible plugins or extra rendering experiments.
- The 5.8/5.9 test process used FXAA, fixed exposure and fixed resolution:
  `-ExecCmds="r.AntiAliasingMethod 1,r.EyeAdaptationQuality 0,r.DynamicRes.OperationMode 0,r.ScreenPercentage 100"`.
  The pilot checks these inputs; it does not set them, unload plugins, or edit game settings.
  On UE4.27.2 use `r.DefaultFeature.AntiAliasing` instead of `r.AntiAliasingMethod`.
  UE4.27.2 keeps 100% screen percentage and dynamic resolution off. In addition to
  Off or FXAA, verified layouts can use built-in TAA (`2`) with
  `r.TemporalAA.Upsampling=0`. No DLSS, DLAA, FSR or other temporal upscaler.
  On layouts with the additional TAA history and driver match, choose AA before
  injection. Quad rechecks the actual Native pair at switch time and all four
  renderer views during play. It requires independent histories, standard TAA,
  jitter and unscaled output, including any per-view postprocess multiplier.
  An atlas, history, scene or session change requests a camera cut, not a
  manual history clear. A 100% screen percentage setting alone is not proof.
  Prefer the game's exposure at `r.EyeAdaptationQuality=2` on verified layouts.
  Only use manual exposure (`0`) if the Native image looks correct with it.
  Some Shipping builds ignore console overrides.
- **UE5.2, UE5.3.2, UE5.4.2 and UE5.4.4:** Off and FXAA remain available. With a matching
  **TAA/TSR constructor** in `quad-preflight`, try built-in TAA
  (`r.AntiAliasingMethod=2`, `r.TemporalAA.Upsampling=0`) or built-in TSR
  (`r.AntiAliasingMethod=4`). Choose before injection and restart to change
  temporal method. This is **native-resolution AA**, not a resolution upscaler.
  Use `r.DynamicRes.OperationMode=0`, `r.ScreenPercentage=100` and the game's
  normal `r.EyeAdaptationQuality=2` or manual exposure (0). TSR history can
  be more expensive than TAA; `r.TSR.History.ScreenPercentage=100` is a
  separate, optional GPU cost/quality trade-off if the game uses 200.
  In Expedition, 70% spatial scaling showed bands even in Native and misplaced
  views in Quad despite valid output rectangles. The game can reapply 70%
  on level load even if a frozen slider says 100. Check the actual console
  value after loading, then switch. Quad never forces it.
- For the supported 5.7 layouts, omit the exposure override first (see below). Forcing it to
  zero can wash out even the Native baseline. No TAAU, DLSS, FSR, dynamic gaze,
  instancing, shader conversion, constant-buffer rewriting or independent depth submission.
- **UE5.7.3 / SubwaySim 2:** Select FXAA and 100% resolution scale before
  injection. The game can override the startup `Engine.ini` values. Check
  `My Games\SubwaySim 2\settings.lua` in the Windows Documents folder
  (which can be redirected). In `settings.video` the tested fields are
  `AntiAliasingMethod = 1,` and `resolutionScale = 100,`, not the separate
  `antiAliasing` quality field. Prefer the game menu; if editing, close the
  game, back up the file, edit those existing values only, and restart.
  Restore the backup with the game closed to undo the test. Verify in
  gameplay as well as the menu. UEVR never edits the file.
- **UE5.3.2 / LIFTED:** For the spatial control select **Off** in the game's AA settings
  (no FXAA option). For temporal testing select **TAA** or **TSR** with the settings above.
  If UEVR reports **FidelityFX proxy Present**, turning off frame generation alone
  may not restore direct presentation. Close the game, back up its per-user
  `Engine.ini`, set `r.FidelityFX.FI.OverrideSwapChainDX12=0` under
  `[SystemSettings]` and restart with frame generation off. This changes the
  [FidelityFX swapchain choice](https://gpuopen.com/learn/ue-fsr3/) for that game,
  not just VR. Restore the previous value to undo it. UEVR does not edit the file.
  If the focus rectangle has a dark outline, try `r.Tonemapper.Quality=0`
  in the same section. In this menu the outline remained with manual exposure
  and with tonemapper quality 2, but disappeared at 0 with automatic exposure.
  This also removes film grain and changes the look of Native; it is optional.
- Projects with global clip planes need additional proof of the deferred planar path. Wait
  for the Native renderer check below. Do not change the read-only shader setting to bypass it.
- In VR > Unreal, check **Prepare OpenXR Quad Views at startup (pilot)**, save the Native
  profile and restart once so the layer can be loaded when the instance is created.
  This writes a separate `VR_OpenXRQuadViewsV1` preference. **Do not change**
  `VR_RenderingMethod` to a new number: Native stays 0 for compatibility with earlier builds.
  Other methods, DIBR and Mono never select this pilot.
- **Linked lighting (UE5.2 or UE5.7 Shipping, restart required)** is a separate,
  default-off preference (`VR_OpenXRQuadLinkedLighting52` or
  `VR_OpenXRQuadLinkedLighting57`). Enable before saving the Native profile if
  four-view lighting differs from Native. This can improve color and reflections at a
  substantial GPU cost. If the extra checks fail, disable it and restart for ordinary Quad.
- **Limit spotlight shadow cache resizing** (`VR_OpenXRQuadSpotCache52`, default off)
  is a separate UE5.2 linked-lighting experiment. Wide and focus views can keep
  requesting different shadow map sizes. This allows UE to reuse a valid cached
  spotlight map instead of rebuilding it for a resolution change. It can keep a
  softer shadow when moving closer. It does not disable lights, shadows or Lumen.
  Try it in the same shot with the same resolution. It is not expected to help
  virtual shadow maps or scenes without cacheable spotlights.
  Only the untouched constructor default of
  `r.Shadow.MaxNumSpotShadowCacheUpdatesPerFrame` (-1) is eligible. The game
  thread requests 0 at that same priority while linked Quad is active, and
  restores -1 on disable or return if the console object and setting still match.
  No continuous writes, priority override, or changes to game config files.
- Injection starts in ordinary Native. After a verified two-eye draw **and a submitted scene**, use **Switch to Quad Views**
  or **Return to Native** without closing the game or reinjecting. Each direction starts a new
  OpenXR session; expect a brief pause, not a seamless frame. Preparation persists, the live
  selection does not. A missing, conflicting, elevated or unverified layer leaves Native selected.
  Do not combine the embedded layer with a system-install variant. No frontend update is required.
  The switch needs a successful D3D12 copy and release followed by an accepted two-view
  projection from the same packed swapchain. A UI-only frame, placeholder or an old
  submission after resize cannot establish readiness. This is not a check of pixel content.
- **VR > Runtime > Resolution Scale** rebuilds the whole render target. In Quad, use
  **Return to Native to resize**, adjust the slider once Native is ready, then switch back in
  **VR > Unreal** after the replacement target is verified. No reinjection is required.
  The separate **Reinitialize Runtime** action requires restarting the game while the layer is prepared.
- **VR > Runtime > OpenXR Options** shows the actual wide and focus dimensions for each eye.
  With the pinned 2.0.1 layer, **Wide scale** and **Focus scale** reduce each pair independently
  to 50-100% of its initial recommendation. Click **Apply view scales** once after adjusting.
  **Reset to 100%** undoes both changes. They are temporary and reset when leaving Quad.
  Changing pixel count can briefly stall the engine. It does not change field of view,
  the full target, sharpening, gaze, exposure or the underlying OpenXR session.
- **Desktop Spectator View** can stay enabled. During Quad, **Desktop Spectator Eye** chooses
  the left or right eye (Auto: right), center-cropped to the desktop aspect ratio. On
  supported 8-bit or RGB10A2 UNORM backbuffers the same frame's higher-density focus is feathered into
  that eye. The periphery and fallback use the wide view. This is not a capture of the
  layer's final output. Full overlays a private copy of the matching dedicated Slate image
  (single BGRA surface up to 16 megapixels). Unverified UI falls back to the scene.
  Scene Only and Off skip that copy. A switch, missing projection, changed source or busy command
  slot can leave the desktop without a mirror for a frame; never fall back to half an atlas.
- The **UEVR menu** is independent of the game scene and the spectator eye. If the profile
  starts with the menu closed, focus the game and press **Insert** (or your configured menu
  key). Switching sessions does not force the menu open or change the saved preference.
- Switching is unavailable if an external client has borrowed Native session or space handles.
  The pilot does not lend these handles during a transition or four-view session. A
  refused request keeps the running session. A lost device, timeout, uncertain GPU ownership or
  failed reconstruction can require a restart. If recovery is necessary, close the game,
  set `VR_OpenXRQuadViewsV1=false` in its profile, then restart. Do not use the trial for normal play.

## Live transitions

Keep the instance, graphics binding, runtime object and action set. Validate the current four
recommendations and atlas again before leaving Native. Only the Present owner requests exit.
Wait for STOPPING, end the old session and wait for EXITING. Retire GPU readers and acquired
images before replacing swapchains and session. Restore spaces and attach actions once on the
new session. READY selects its primary view configuration. On return, wait for a matching
two-view render echo before using the previous atlas resource for stereo. Never restart on
unsolicited EXITING or session loss. Do not reset the shared runtime from Present.

The first verified Draw is specific to one session. A late result from the previous session
cannot qualify the new one. After 16 consecutive missed visible projections or 350 ms without
progress on the runtime's predicted display clock, request a return to Native. At startup only,
the first matching four-view render echo before the deadline restarts the 350 ms clock once,
not the frame count. With verified planar renderer copies the first matching echo can arrive
after 350 ms during pipeline creation, but the deadline is 700 ms from the **original** miss.
On verified UE4.27.2, after 16 successful submissions, two consecutive, fully
rendered but late frames can exhaust the clock during level loading. If both
poses were at least 350 ms late, on the same target generation with advancing
frame, serial and sample time, and the misses are at most two seconds apart,
allow one fresh attempt. Neither late projection is submitted. A third miss
still returns to Native; another allowance requires 16 more submissions.
Neither case extends the 16-frame cap or authorizes a late image.
The deadline is a trigger,
not a guarantee that the runtime will finish switching in that time. A valid projection or a
non-rendering frame resets the deadline. Never retry Quad automatically or relabel old poses.

On verified UE5.4.2, UE5.4.4 and UE5.7 Shipping, Slate can keep presenting while a synchronous
map load stops the game tick. After 16 successful projections, a Present
without a render-frame ticket may submit just the current dedicated game
UI. Require a fresh copy and release, a single whole binocular UI layer in
the current session, and the same stalled tick (50 ms to under 90 seconds).
Only an accepted UI-only submission interrupts the missed-projection count.
This does not require desktop mirroring, add a GPU copy, replay the last
scene or count as a four-view submission. ImGui alone cannot qualify.
During a return to Native the same bounded tick check pauses the 600-Present
watchdog, but a newly verified stereo pair is still required.

On verified UE5.4.2 and UE5.4.4 only, for five seconds after a verified UI-only load, 16 fresh
projections can qualify a short burst of two or three late four-view renders
for one final attempt. Require uninterrupted advancing frame, serial and
sample time in the same session and storage, with no pending image or linked
renderer. The burst must reach the 350 ms deadline within 700 ms of the
original miss. This does not submit a late projection or reset the deadline.

Quad estimates render cadence from consecutive visible OpenXR waits in the current session.
The lookahead is limited to two engine frames and eight display periods in total. A gap,
hidden frame, refresh change or clock discontinuity discards the estimate. The original
prediction window is one period ahead to two periods behind. On a miss within 12 periods
and 125 ms, re-locate at the actual wait time. Only submit this same frame if all four
poses and fields of view still match exactly in both reference spaces. This is not a
last-frame cache. Motion, invalid tracking or a changed view cannot authorize a late copy.
Reconfirmed submissions are a subset of submitted frames, not an FPS counter.

### Embedded settings preview (local builds only)

The official 2.0.1 package has **no IPC controls**. To test the
[reviewed client](https://github.com/mbucchia/Quad-Views-Foveated/tree/ab57115a32ed5c7d06a8cfa52bcd186ca69d5657)
use a separate clean checkout at that revision with its pinned submodules. Build
the vendor solution's openxr-api-layer target for x64 ReleaseEmbed (restore
packages.config first). Verify that build independently; do not use a DLL from another
package. In a new UEVR build tree set UEVR_ENABLE_QUAD_VIEWS=ON,
UEVR_QV_PREVIEW_ROOT to that checkout and UEVR_QV_PREVIEW_DLL_SHA256 to the SHA256 of
that exact build. Leave UEVR_QV_EMBED_ZIP unset. Both builds check the DLL and
manifest before loading. The preview also requires the matching local IPC configuration.

After a successful four-view submission open **VR > Runtime > OpenXR Options >
Embedded Quad Views settings (preview)**. The panel reads once on opening for a new
session. **Reload layer settings** discards edits; **Apply layer settings** sends a
validated draft through the vendor client. There is no polling or per-frame IPC in
UEVR. If the mapping is unavailable or belongs to another process, do not edit it.
Settings last for the current OpenXR instance; they are not written into profiles.
Offset, sharpening and focus tint do not require a resize. Density and focus section
changes require [XR_EXT_view_configuration_views_change v1](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/extensions/ext/ext_view_configuration_views_change.adoc)
advertised by the layer. A request is not proof of rendered dimensions. Check the
actual wide/focus rectangles after the event. The full target does not grow.
Layer composition, blending and sharpening remain the layer's responsibility.

On a matching event the presentation owner re-queries all four recommendations, not the
stereo pair. Duplicate events are coalesced. We retain the session's original pixel density
and fit aligned rectangles inside the existing atlas. Bad counts, different limits, unsupported
sample counts or oversized layouts retain the previous sizes. A valid change takes effect
on the next pose sample, not halfway through an Unreal Draw. Queued frames can only submit
with their own original rectangles and matching poses. No swapchain is resized or destroyed.
The event path is covered by mock OpenXR tests; the manual controls exercise the same layout
handoff with the pinned layer.

Pilot builds also serialize installation and removal on shared SafetyHook pages. This lock
is separate from the exception handler and is not taken by the draw or presentation callbacks.
The default build does not compile this guard. Run the quad startup, contract, and layer tests
using `ctest -C Release -R '^quad-' --output-on-failure` from the pilot build directory.

## Engine coverage

All unverified builds retain their existing rendering method. These are distinct validation
requirements, **not** an engine-version whitelist. See the version rejection and layout checks
in `QuadEngine.hpp` and `QuadEngine.cpp`. Tests exercise each UE4 minor from 4.8 through 4.27,
UE5.0 through 5.9, UE6.0 and unknown versions, including missing or conflicting evidence.

| Family | Current disposition |
| --- | --- |
| 4.8-4.19 | No proven four-state allocator. Earlier sampled releases have named stereo states. |
| 4.20-4.25, 4.26.0-1 | Verify preallocation and pass-to-index rules before any additional view. |
| 4.26.2, 4.27.0-1 | No verified pass mapping, history allocation and submission contract. |
| 4.27.2 | Four reviewed monolithic Win64 Shipping layouts with synchronous D3D12 Present. Separate checks for clip planes, TAA and per-pair exposure. No D3D11 or linked lighting. |
| 5.0 | Indexed views with initial allocation and growth. The sampled 5.0.3 viewport uses a self-resolve, not the 5.1+ explicit transition. Verify the final resource state and legacy command list submission separately. |
| 5.1 | No verified layout. Family and State move relative to 5.0. |
| 5.2.0-5.2.1 | One monolithic Win64 Shipping layout. Optional built-in TAA/TSR and linked lighting; no global clip planes. The reviewed 5.2.0 source matches the 5.2.1 paths, not a separate runtime test. |
| 5.3.2 | One monolithic Win64 Shipping layout, direct single-GPU D3D12 only. Optional built-in TAA/TSR; no linked lighting or global clip planes. Other 5.3 builds stay Native. |
| 5.4.2, 5.4.4 | One monolithic Win64 Shipping layout per patch. Direct single-GPU D3D12 and built-in AA only, no linked lighting. Global clip planes require the additional 5.4.2 planar checks below. Both patches require a matching renderer copy even with Off or FXAA. |
| Other 5.4 and 5.5 | No approved adapter. Verify indexed growth, Draw, renderer copies and Present per layout. RenderTargetDepth appears in 5.5. |
| 5.6 | No verified exposure and submission adapter. |
| 5.7.0-5.7.4 | Three monolithic Win64 Shipping code shapes for one ABI, not every patch or compiler configuration. See the 5.7 checks below. The Editor layout differs. |
| 5.8 | External state ownership. Only the reviewed 5.8.4 Development image. |
| 5.9 | Reviewed 5.9.0 Development and Shipping images only. Distinct Draw, allocation, constructor and renderer evidence; screen-percentage interface at +0x178 vs +0x168. |
| 6.x | The sampled renderer constructs from render inputs on the render thread. Do not reuse the synchronous UE5 family witness. |
| Unknown or modified layouts | No adapter. |

**Offline screening (developers).** Configure the Quad pilot with
`-DUEVR_BUILD_COMPATIBILITY_TESTS=ON`. On Win64 with the Visual Studio generator:

```powershell
cmake --build build --config Release --target quad-preflight
& .\build\quad\Release\quad-preflight.exe 'D:\path\Game-Win64-Shipping.exe'
```

Use the original game binary under Binaries/Win64, not a launcher or a memory dump.
The tool reads the PE and its version resource without launching the game. It accepts
multiple paths in argument order. For 4.27.2 it reports the base layout, AA/exposure
and the additional temporal history/driver evidence separately. Product version
metadata alone never establishes a 4.27.2 match. For UE5.0 it reports the separate resolve requirement;
for 5.1-5.5 it compares the 5.2 anchor groups except for 5.3.2, 5.4.2 and 5.4.4, and for 5.6-5.7 the 5.7 groups.
The 5.3.2, 5.4.2 and 5.4.4 comparisons check viewport dispatch, indexed player allocation, culling, paired exposure,
screen drivers, viewport, texture ownership and direct Present independently.
Both an ordinary texture and a back-buffer wrapper can use the same native
getter. A getter match alone never identifies which one the game is presenting.
Group counts are leads for source review, **not** a compatibility score. A completed
review (exit code 0) may legitimately find no adapter. Even a full static match
still needs the live Native checks and a separate visual test. This tool is not shipped
with the backend and never changes a profile or the runtime allowlist.

**5.7 layout checks.** Test the binary, not just the patch number. The original
constructor occurs with the classic Draw shape (Venice 5.7.0 and Marblearium
5.7.4). A second compiler splits construction across chained unwind entries.
Both the classic Draw (End of Abyss 5.7.4) and extended Draw (SubwaySim 2
5.7.3) have been checked offline. Each has its own exact fragment boundaries,
primary-index site, presentation chain and linked-lighting call sites. Do not
combine individual offsets from a near match. The one-time discovery must
prove the constructor's caller, complete chain and matrix initialization.
The live checks for scene ownership, viewport access and view copies still
apply. SubwaySim 2 also passed a D3D12 OpenXR simulator check with FXAA,
100% scale and linked lighting: Berlin, return to menu, Hamburg and live
Native/Quad switches. End of Abyss is an offline match only. These variants
do not add 5.7 temporal upscaler support.

On linked UE5.2, interleaved late projections can cause flicker without hitting
the consecutive miss limit. After the first accepted projection, two consecutive
16-sample windows with at least three late pose rejections each request a return
to Native. Hidden frames and independent movies reset this check. This does not
relax pose validity, reuse a frame, or switch back to Quad automatically.

The 4.27.2, 5.2, 5.3.2, 5.4.2, 5.4.4 and 5.7 adapters use the engine version only to select a one-time check at opt-in
startup. It walks bounded Win64 unwind records, not a list of game names, PDB IDs or
absolute addresses. The Draw and LocalPlayer allocation code, constructor call and
layout, viewport owner and getter, renderer and shader slots, and direct Present
chain must agree. Missing, ambiguous or incompatible evidence keeps Native. New
compiler layouts require independent verification. No discovery runs per frame.

Some UE4 releases use a product version instead of an engine version. For the two
reviewed product layouts, require a separate read-only exception directory and
three matching Unreal build-settings getters in the primary image. Their strings
identify the 4.27 branch, **not** the patch or ABI. Each layout must also match
its constructor, scene fields, engine member at all three stereo calls, viewport,
flush and Present chain. Never use supplementary code as engine evidence or
override an explicit incompatible Unreal version.

Keep a working profile's **AHUD UI Compatibility** selection, including for
P3R. Quad accepts that redirect only on the reviewed viewport slot with
UEVR's own hook and the exact original getter. It does not enable AHUD
globally or treat a half of the scene texture as a HUD. On a verified
4.27.2 OpenXR/D3D12 request an empty extension array must use engine
storage even if layer attachment fails and rendering remains Native.

UE4.27.2 uses float poses and one-based stereo passes. Require both unmodified
device mappings and four distinct view histories in the local player's existing
storage. A second UE4 local player is permitted only when its viewport is
fully dormant: the active player fills the screen, the other rectangle is all
zero, and both use the same verified CalcSceneView with zero-size early exits.
Both iterations and the resulting single player's views must still match on
every draw. Active split screen is unsupported.
Automatic exposure uses one history per pair, not one shared by all four views.
The verified renderer constructor checks the copied views and, when needed, redirects
only the focus right exposure reader to the focus left history before queuing work.
The four temporal histories remain distinct. Wide and focus brightness may still
differ; test both in a scene with strong contrast.
The two Present shapes differ in whether PresentChecked is inlined.
Require single GPU, the matching direct resource and uniform RENDER_TARGET state
at every handoff; restore that state for both the XR copy and desktop read.
Full spectator mode also accepts the independent UE4 Slate texture created during
stereo allocation, never a provider or scene fallback. A UI-only screen can appear
black with Scene Only selected. Keep Desktop Spectator View on Full for menus.
If a prediction misses the XR deadline before a scene image is claimed, the
desktop alone can consume the same frame's complete four-view render record.
This does not submit an old projection or count as an accepted XR frame.

For Dispatch on D3D12, enable **Dispatch World-Locked Movies** explicitly to
use the dedicated movie source. Only after successful four-view startup can
an independently verified opaque stage-space movie replace a projection.
Slate and the UEVR overlay stay separate. The desktop uses a private copy on
the same graphics queue, not a decoder surface or a released OpenXR image.
The movie does not supply four-view or live-switch evidence. When disabled or
unavailable, this feature does not attempt to extract a movie from the atlas.

**UE4.27.2 simulator coverage (D3D12):** P3R switched Native to Quad and back
at the title and in a loaded game with **AHUD UI Compatibility** on and the
desktop set to **Full**. A thin black edge was visible on the title's UI
in both modes, but not on the in-game HUD. Dispatch passed the same switch
at the main menu with **Dispatch World-Locked Movies** on. The callbacks
registered, but this screen had no movie. Episode playback, its pause menu
and physical headset output still need separate checks.

**eBaseball 2.4.0 (combined branch only):** On the verified D3D12 build,
keep AHUD on and use Raw horizontal and vertical projection without rectangle
growth for Quad. The Symmetrical horizontal setting used for the ordinary
Native comparison is not required here. In **ProSpi Telephoto Performance**, enable **Per-view crowd**
and then **Quad: Align strike zone, pitch cursor and crowd** before entering
Quad. Both are experimental and default off. The first option submits the
crowd to visible views, but cannot expand a GPU visibility list computed
from the first view. The second renders four independent views with shared
angular coverage and equal pixel grids. The marker shader reads both
normalized coordinates and integer pixel neighbors. OpenXR and the desktop
mirror use each view's own crop. This compatibility mode trades away
the center's higher pixel density, can cost GPU time and applies any live
resolution reduction to all four grids. It does not change the swapchain size,
the camera controls, or Native Fix/Synced rendering.

The simulator showed the crowd, a single strike zone and the pitch cursor in
both eyes on this build. This is not a physical headset test or a guarantee
of a steady frame rate. Return to Native before changing the two options.

On 5.4.2 and 5.4.4 the OpenXR instance can precede UESDK's tagged console interface check.
Keep the first session Native and verify the project and graphics settings during Native Draw.
An unreadable setting is not zero. The two renderer-owned views must match the
Native pair before a switch, including for spatial AA. The game-thread family
must have an empty `AllViews`; on the renderer, require the ordered `Views`
prefix in `AllViews`. Never treat appended captures or custom render passes as eyes.

The 5.4 adapters also cross-check the postprocess blend, quality and
show-flag paths for the vignette intensity. Quad centers four independent
vignettes on different rectangles. Remove just that effect on the four
verified main views before the renderer copies them, preserving grain, the
global tonemapper quality, Native and non-gameplay captures.

The two 5.4 layouts differ in view initialization, constructor code and
PresentChecked. Require the entire matching layout; never substitute missing
sites from the other patch. Silent Hill f already snapshots the viewport
before submission. With Quad attached, verify the original engine texture,
retain it until its copy slot retires and check the copy fence on the XR queue.
Only this Present can associate that snapshot with the original render ticket.
The mirror and headset read the owned copy, not the volatile engine resource.

For built-in temporal AA, Silent Hill f can supply a different BGRA texture
on **every** Draw. Treating that address as a camera cut destroys all four
histories. After two different verified inputs reach the same owned output
on the bound queue, use the output identity and dimensions **only** for the
history comparison. Keep the original resource in the render packet and require
an exact match at Present. A different viewport, generation, scene, layout,
view state, mode or interrupted Draw still requests a cut. Never clear a cut
requested by the game. No previous image or render ticket is reused.

Silent Hill f can replace the scene with a prerendered movie for longer than
the Native return timeout. During its automatic 2D interval, do not render or
submit a four-view projection. Require the verified desktop-sized movie source,
an ordered copy on the bound queue, both eye images drawn and released this
Present, and two full matching eye layers in the current session. Only a
successful presentation can interrupt the missed-frame count. If returning to
Native, it can renew the wait but cannot complete the stereo ticket. The first
3D frame still needs fresh engine and submission evidence. Manually selecting
2D is not an exception to the Quad settings checks. For a verified 16:9
movie expanded across twice the desktop width, fit the full picture once;
mirror the newly drawn image before adding Slate for Full spectator mode.
To check this path, enter Quad at the title screen, start a new game and let
the opening movie play through. Check both eyes and the mirror on return to
gameplay. Compare stationary foliage in Quad, Native and Quad again, using
the same screen percentage. Confirm actual AA in the renderer log rather
than trusting the saved menu setting. In the 5.4.2 simulator test the
game selected TSR at 100%. Repeated full-frame flashing stopped, but fine
foliage can still shimmer in the lower-resolution wide portion of the mirror.
This check does not establish physical headset or vendor upscaler support.

On 5.2, 5.3.2, 5.4.2 and 5.4.4, recheck a fresh Native pair and submission when switching, since a level
can change the menu's resolution settings. Verify the live local player methods,
preallocated storage, indexed history selection and primary view index. Follow the
engine's own OpenXR Quad pass order: primary/secondary for wide and again for
focus. Each pair reads its primary's exposure, not one shared writable state
across both pairs. This can leave different brightness between wide and focus.
Only the two verified monoscopic culling call sites may query an extra pose
and projection, once per constructed view. They never consume a display slot.

The stock fixed resolution driver must belong to the same family and report
1.0 for the primary fraction, upper bound and secondary fraction. Check the
final unscaled rectangles, not scaled internal shading sizes. Reject raw
output, TAAU and custom upscalers. At Present require the original direct
submission chain, texture owner and scalar SRV mask (0x30). The desktop mirror
can use the independently allocated Slate texture, not a scene fallback.

For built-in temporal AA on these two indexed layouts, prove the packed
Native pair on both threads before switching. Recheck the renderer's actual
views after extensions, including the selected AA, resolution method,
jitter permission, rectangles and unique
history owners. TSR selects Unreal's temporal resolution method even at 1:1.
Linked lighting must echo both pairs in order. When the atlas, session or
history owners change, flag a camera cut on the verified source views and
require the renderer to echo it for every affected view. Unreal resets its
own histories; UEVR does not clear, copy or share them.
The same OpenXR timing and pose checks still apply.

**Temporal simulator coverage (D3D12):** Both TAA and TSR switched from
Native to Quad and back in Expedition gameplay (5.2.1, linked lighting)
and the LIFTED menu (5.3.2). Those are not headset tests. Under load in
Expedition, some frames during simulated head movement were withheld when
the rendered views could not be verified for display. The pilot does not
reuse stale poses to cover those gaps.

**UE5.3.2:** Verify the split unwind ranges, local-player slots, constructor,
driver and texture lifetimes independently of 5.2. Before loading the API layer,
require the direct caller as well as the stack above it: an interposed swapchain
can still have the engine calls on the stack. A loaded FidelityFX DLL alone is
not a rejection. An incompatible caller leaves ordinary Native in place rather
than preparing a session that can submit only UI. The per-frame queue, texture
and access checks still apply. On cold startup the first readable target can
have only its left half drawn. Defer that first handoff once if the pair is not
yet verified. This neither authorizes a switch nor changes the return-to-Native check.

**UE5.3.2 simulator coverage (D3D12):** LIFTED menu only, Native to Quad
and back, with a 1280x720 and a 1920x1080 desktop and 1280x1400 per eye.
Verified both scene views, four render views, independent Slate, focused
desktop mirror, ImGui and repeated session changes. A separate proxy run
retained Native stereo. Gameplay, level travel, other binaries and a physical
headset still need separate checks.

On UE5.2 the optional linked path intercepts the static renderer builder **after**
the game-thread extensions have run. Check the completed four-view family, then
split only while UE constructs its own two renderers. The focus pair loads the
atlas rather than clearing it. The original Context retains all four views. Keep
the same frame number and deferred renderer, and verify both copied families and
their own fixed spatial drivers before publishing. Never raise MaxLumenViews.
This is a different ABI and callback order from UE5.7.

Full-screen lens effects can warp the focus image differently from the wide
image. In The Complex: Expedition, try `r.PostProcessing.DisableMaterials 1`
if objects appear twice. This also removes unrelated post-process materials;
restore the previous value (normally 0) to undo it. Quad never forces this CVar.
This addresses distortion, not missing lighting.

In Expedition's locker room, a cyan tint on the right side of the stereo
pair was also visible in Native before switching. In a stationary Native
comparison, `r.VolumetricFog 0` removed the tint and restoring it to 1
brought the tint back. Use this only as a diagnostic: it removes volumetric
fog from the scene. Quad does not change this setting.

The 5.7 live checks still require a direct DXGI call chain, single GPU, and the separated
viewport texture in graphics SRV access with the expected native owner. The local
player must already have storage for four view states; the pilot does not force
relocation of existing linked state references. The texture state is
not inferred from the desktop backbuffer. The 5.1-5.6 sources also use SRVMask, but
this does not prove the same compiled owners or queue ordering. Do not use the 5.7
offsets there. For 4.27.2, a self-resolve alone is not evidence of SRV access.

On the verified 5.7 layouts, with nonzero eye adaptation, verify the original
Native pair first. For each Quad family, pass the first wide view's exposure owner
through Unreal's dedicated InitOptions field during the other three local-view
constructors. Restore the caller's field immediately. Each view is constructed as primary
with a separate temporal state. Reject an existing override, unexpected caller,
out-of-order view, mismatched family, duplicate state or divergent final owner.
UE4.27.2, UE5.2 and UE5.3.2 use paired exposure contracts. UE5.8 and UE5.9
retain the manual exposure requirement. Compare both eyes before,
during and after the switch, especially on bright exteriors. Shared adaptation
does not guarantee matching local exposure, screen-space effects or translucency.

**Lighting:** UE5.2 and UE5.7 can disable Lumen in a four-view family. In a UE5.7 comparison scene,
disabling Lumen in Native reproduced the cooler lighting seen with Quad. The pilot
does not raise the engine's two-view Lumen limit or change lighting settings.
The optional 5.7 linked path requires separate evidence for the Shipping renderer
builder, family copy/destruction, and fork of the fixed 100% screen-percentage
driver. Observe a real Native pair first. Only during synchronous renderer
construction, group the four verified views into wide and focus stereo families.
Each has a primary and secondary eye so UE can share view-dependent shadows
within that pair. The second family preserves the first one's atlas contents.
Restore original view ownership, indices, passes and count before returning
to UE. Only the temporary base family is destroyed; it never owns the views.

Check both renderer-owned copies and require both render callbacks, in order,
on the same scene, target, generation and frame. Never submit half a pair, issue
a second pose update, or retry a builder that has already run. The two-view
families use the normal local planar slots 0 and 1, not the four-view remap below.
This is not a guarantee that a project uses Lumen or that lighting will be identical.

### Planar reflections

The verified engines capture two planar eyes, even for a family of four. In projects with
global clip planes the pilot requires exact constructor, destructor, visibility, uniform
writer and call-site checks. It must then see a completed Native renderer with both eye
slots and both visibility queries. An absent check leaves the game in Native.

UE4.27.2 uses the seven-argument view-uniform writer (including the scene
render targets), a family without a vtable and one-based CPU eye passes.
Verify the engine pointer and device offset against the local-player draw,
the shared constructor/destructor table, the visibility call and the
two-slot shader store. Do not substitute the UE5 writer or change the
device's view-index mapping; local-player history still needs four indices.

UE5.4.2 has a separate six-argument writer. Check both calls to the visibility
query, the two-eye capture limit, the uniform output store and the lifetime of
the same renderer. Require the four private view copies to have distinct
histories and primary indices 0, 0, 2, 2. Never use this contract for 5.4.4.
On Silent Hill f the simulator reported visibility and uniform masks of 3
in Native and 15 in Quad. This verifies routing, not reflection quality.

Only the main renderer's private copies qualify. The source and copied families must
agree on viewport, scene, count, order, pass and histories. The fixed-size table never
evicts live renderers; the destructor retires the entry even across a session change.
Focus uses the wide frustum of the same eye for the original visibility query. The pilot
maps only the checked shader output index (2 to 0, 3 to 1), never the view's logical index,
pose, history or projection. A contradictory uniform disables Quad for the process. No extra
reflection captures are requested. Projects without clip planes do not install these hooks.

The D3D12 simulator checks included a reflective floor, switching back to Native and
desktop/overlay verification. These are not physical-headset tests. Screen-space effects
can still outline the focus region. For comparison only, disabling bloom, lens flare and
tonemapper vignette together reduced the border in the gym test. The pilot does not apply
these overrides or guarantee a seamless composite.

## Submission contract

Construct four non-instanced views in order: left/right wide, then left/right focus.
Use the adapter's verified pass order (two primary/secondary pairs on 5.2 and 5.3.2).
Each uses its own state and projection. The focus pair reuses the physical eye transforms, not
a second pose update. The viewport must verify identity, rectangles, origins and matrices before
a frame can be published. A render-thread confirmation, matching resource generation, successful
D3D12 copy on the bound queue and an exact released swapchain image ticket are all required to
submit one four-view projection. No stale, partial, wrapped or repurposed stereo atlas is eligible.
The target size stays unchanged; per-view recommendations are fitted into one single-slice atlas.
This is a correctness experiment, **not a performance claim**.

The scene mirror uses the current frame's verified rectangles and asymmetric FOVs.
The wide crop is mapped through the matching focus
projection in one scene draw. Missing evidence, lower focus density, unsupported formats
or an unavailable PSO keep the existing wide-only path. It never reads an XR swapchain
image after release. The desktop read retains the engine texture, SRV heap and composite
PSO/root until its own fence retires. Focus blending needs no fifth view, readback,
extra copy or wait. Independent Slate and movie layers use the separate copies above.

Render callbacks confirm a published frame against the session epoch, frame number, viewport,
scene and target generation. The callback only records that observation; it does not access
an XR handle or take the headset pose update lock. This does not grant permission to draw,
copy or submit. The game-thread and Present checks remain independent.

One separate Native fix also applies with Quad compiled out: the exact reviewed UE5.8.4
Development image uses graphics PRESENT for its OpenXR viewport scene. This path requires
the live synchronous Present chain, Development texture layout, tracked graphics access,
and resource identity. It is not a blanket state override for UE5.8 or Shipping builds.

Keep the pilot isolated until physical-headset validation, bright/dark scene and exposure
comparisons, resize/travel/device-loss tests, plugin/overlay compatibility, sustained GPU timing,
and separate branch-family regression checks pass. Do not infer headset acceptance from a simulator.
