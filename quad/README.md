# OpenXR Quad Views pilot

**Credits:** [Letrange-g](https://github.com/Letrange-g) proposed and implemented the original
UEVR Quad View work in [PR #42](https://github.com/joeyhodge/UEVR/pull/42).
[Matthieu Bucchianeri (mbucchia)](https://github.com/mbucchia) developed
[Quad-Views-Foveated](https://github.com/mbucchia/Quad-Views-Foveated) and provided the
[integration review](https://github.com/joeyhodge/UEVR/pull/42#issuecomment-8215217337),
[settings and viewport guidance](https://github.com/joeyhodge/UEVR/pull/42#issuecomment-8231962130)
and [embedding guide](https://github.com/mbucchia/Quad-Views-Foveated/wiki/Developers:-Embedding-in-your-project).
This pilot adapts that work. It is **not** a merge of the PR's renderer, eye-index heuristics,
actor filters or LOD edits.

## Build and run

- On the `quad` branch, download **uevr-quad-experimental** from the Dev Release workflow.
  The separate **uevr** artifact is the ordinary control, compiled without Quad Views.
  The experimental build includes the layer but does not opt any profile in automatically.
- The CMake switch `UEVR_ENABLE_QUAD_VIEWS` defaults to OFF. Use a separate x64 Release build directory.
  To include the development pilot, configure with `-DUEVR_ENABLE_QUAD_VIEWS=ON` and
  `-DUEVR_QV_EMBED_ZIP=<absolute path to OpenXR-Quad-Views-Foveated-Embed-2.0.1.zip>` using the official
  [2.0.1 release](https://github.com/mbucchia/Quad-Views-Foveated/releases/tag/2.0.1).
  Keep the packaged `quad-views-layer` directory including the notices next to UEVRBackend.dll.
  Only the pilot CI job downloads this pinned archive. CMake checks it before extraction.
  Nothing registers a layer system-wide. A missing layer cannot enable Quad.
- Use the **reviewed Win64 UE5.8.4 Development build** only. The image identity and allocation
  proof are in QuadEngine.cpp. Neither the game name nor the engine version alone is sufficient.
  A different executable needs its own review. The first adapter is D3D12, non-instanced, one
  local player, OpenXR, Native stereo, Game aim, no Native Fix, no roomscale,
  raw projections, zero prediction adjustment, no incompatible plugins or extra rendering experiments.
- The test process used FXAA, fixed exposure and fixed resolution:
  `-ExecCmds="r.AntiAliasingMethod 1,r.EyeAdaptationQuality 0,r.DynamicRes.OperationMode 0,r.ScreenPercentage 100"`.
  The pilot checks these inputs; it does not set them, unload plugins, or edit game settings.
  No temporal upscalers, dynamic gaze, shared eye adaptation or independent depth submission yet.
- Projects built with global clip planes stay in Native. The reviewed deferred renderer limits
  planar reflections to family indices 0 and 1; the focus pair could render different lighting.
  This is a conservative project capability check, not detection of a visible reflection plane.
  Do not disable project features or force the read-only shader flag to bypass it.
- In VR > Unreal, check **Prepare OpenXR Quad Views at startup (pilot)**, save the Native
  profile and restart once so the layer can be loaded when the instance is created.
  This writes a separate `VR_OpenXRQuadViewsV1` preference. **Do not change**
  `VR_RenderingMethod` to a new number: Native stays 0 for compatibility with earlier builds.
  Other methods, DIBR and Mono never select this pilot.
- Injection starts in ordinary Native. After a verified two-eye draw, use **Switch to Quad Views**
  or **Return to Native** without closing the game or reinjecting. Each direction starts a new
  OpenXR session; expect a brief pause, not a seamless frame. Preparation persists, the live
  selection does not. A missing, conflicting, elevated or unverified layer leaves Native selected.
  Do not combine the embedded layer with a system-install variant. No frontend update is required.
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
  the left or right wide view (Auto: right), center-cropped to the desktop aspect ratio. This is
  the scene, not a copy of the layer's final focus composite or separate UI. Native resumes
  your previous mirror mode. A switch, missing projection, changed source or busy command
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
not the frame count. Thus even startup stays below two budgets before the next deadline.
After the first accepted projection there is no extension. This is a trigger,
not a guarantee that the runtime will finish switching in that time. A valid projection or a
non-rendering frame resets the deadline. Never retry Quad automatically or relabel old poses.

Quad estimates render cadence from consecutive visible OpenXR waits in the current session.
The lookahead is limited to two engine frames and eight display periods in total. A gap,
hidden frame, refresh change or clock discontinuity discards the estimate. Submission still
requires the original located pose to be within one period ahead or two periods behind the
runtime's display time. The first unverified frames after a switch can therefore be withheld;
the submitted/withheld counts in VR > Unreal are not a headset FPS counter.

The embedded layer must advertise [XR_EXT_view_configuration_views_change v1](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/extensions/ext/ext_view_configuration_views_change.adoc)
itself to replace these temporary controls with layer-driven sizing. The current pinned
archive does **not** advertise it. A future layer needs separate review, updated package
hashes and an integration test. No private settings IPC is assumed. Layer composition,
blending and sharpening remain the layer's responsibility.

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
| 4.26.2, 4.27 | Ordered insertion and inverse pass mapping need an independent adapter. |
| 5.0-5.5 | Verify indexed growth, call sites, exposure and render layout per binary. |
| 5.6-5.7 | Also verify explicit exposure ownership and producer. |
| 5.8-5.9 | External history ownership. Only the reviewed 5.8.4 Development image is admitted. |
| 6.x, unknown or modified layouts | No adapter. Do not reuse UE5 renderer assumptions. |

## Submission contract

Four non-instanced, independent primary views in order: left/right wide, then left/right focus.
Each uses its own state and projection. The focus pair reuses the physical eye transforms, not
a second pose update. The viewport must verify identity, rectangles, origins and matrices before
a frame can be published. A render-thread confirmation, matching resource generation, successful
D3D12 copy on the bound queue and an exact released swapchain image ticket are all required to
submit one four-view projection. No stale, partial, wrapped or repurposed stereo atlas is eligible.
The target size stays unchanged; per-view recommendations are fitted into one single-slice atlas.
This is a correctness experiment, **not a performance claim**.

The desktop mirror uses the frame's accepted wide rectangles on the engine scene, after
successful submission. It never reads back an XR swapchain image. The desktop read retains
the engine texture and SRV heap until its own fence retires on the bound queue. It uses the
existing spectator draw and nonblocking command slots rather than a fifth Unreal view.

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
