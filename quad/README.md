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
  Nothing registers a layer system-wide. A missing layer cannot enable Quad. During
  discovery and instance creation only, suppress the matching implicit copy of
  Quad-Views-Foveated. Other implicit layers are not disabled or reordered. Existing
  explicit path/list overrides still block the pilot; they are not overwritten.
- Use a **verified Win64 layout**: UE5.7 Shipping (see below), UE5.8.4 Development
  (CL 58902052) or UE5.9.0 Development or Shipping (CL 61469031).
  Neither a game name nor a version or changelist alone is sufficient.
  The pilot requires D3D12, non-instanced, one
  local player, OpenXR, Native stereo, Game aim, no Native Fix, no roomscale,
  raw projections, zero prediction adjustment, no incompatible plugins or extra rendering experiments.
- The 5.8/5.9 test process used FXAA, fixed exposure and fixed resolution:
  `-ExecCmds="r.AntiAliasingMethod 1,r.EyeAdaptationQuality 0,r.DynamicRes.OperationMode 0,r.ScreenPercentage 100"`.
  The pilot checks these inputs; it does not set them, unload plugins, or edit game settings.
  For the supported 5.7 layout, omit the exposure override first (see below). Forcing it to
  zero can wash out even the Native baseline. No temporal upscalers, dynamic gaze,
  instancing, shader conversion, constant-buffer rewriting or independent depth submission.
- Projects with global clip planes need additional proof of the deferred planar path. Wait
  for the Native renderer check below. Do not change the read-only shader setting to bypass it.
- In VR > Unreal, check **Prepare OpenXR Quad Views at startup (pilot)**, save the Native
  profile and restart once so the layer can be loaded when the instance is created.
  This writes a separate `VR_OpenXRQuadViewsV1` preference. **Do not change**
  `VR_RenderingMethod` to a new number: Native stays 0 for compatibility with earlier builds.
  Other methods, DIBR and Mono never select this pilot.
- **Linked lighting (UE5.7 Shipping, restart required)** is a separate, default-off
  preference (`VR_OpenXRQuadLinkedLighting57`). Enable before saving the Native profile if
  four-view lighting differs from Native. This can improve color and reflections at a
  substantial GPU cost. If the extra checks fail, disable it and restart for ordinary Quad.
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
Neither case extends the 16-frame cap or authorizes a late image.
After the first accepted projection there is no extension. This is a trigger,
not a guarantee that the runtime will finish switching in that time. A valid projection or a
non-rendering frame resets the deadline. Never retry Quad automatically or relabel old poses.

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
| 4.26.2, 4.27 | Ordered insertion and inverse pass mapping need an independent adapter. Neither sampled 4.27 layout has a separate eye index. Both LocalPlayer and the render-thread shader setup use the inverse mapping. |
| 5.0 | Indexed views with initial allocation and growth. The sampled 5.0.3 viewport uses a self-resolve, not the 5.1+ explicit transition. Verify the final resource state and legacy command list submission separately. |
| 5.1-5.5 | Verify indexed growth, draw and Present call sites per binary. Family and State fields move in 5.1 and 5.5. AllViews appears in 5.4 and RenderTargetDepth in 5.5. |
| 5.6 | No verified exposure and submission adapter. |
| 5.7.0-5.7.4 | One monolithic Win64 Shipping code layout. Tested on 5.7.0 and 5.7.4, not every patch or compiler configuration. The Editor layout differs. |
| 5.8 | External state ownership. Only the reviewed 5.8.4 Development image. |
| 5.9 | Reviewed 5.9.0 Development and Shipping images only. Distinct Draw, allocation, constructor and renderer evidence; screen-percentage interface at +0x178 vs +0x168. |
| 6.x | The sampled renderer constructs from render inputs on the render thread. Do not reuse the synchronous UE5 family witness. |
| Unknown or modified layouts | No adapter. |

The 5.7 adapter uses the engine version only to select a one-time check at opt-in
startup. It walks bounded Win64 unwind records, not a list of game names, PDB IDs or
absolute addresses. The Draw and LocalPlayer allocation code, constructor call and
layout, viewport owner and getter, renderer and shader slots, and direct Present
chain must agree. Missing, ambiguous or incompatible evidence keeps Native. New
compiler layouts require independent verification. No discovery runs per frame.

The live checks still require a direct DXGI call chain, single GPU, and the separated
viewport texture in graphics SRV access with the expected native owner. The local
player must already have storage for four view states; the pilot does not force
relocation of existing linked state references. The texture state is
not inferred from the desktop backbuffer. The 5.1-5.6 sources also use SRVMask, but
this does not prove the same compiled owners or queue ordering. Do not use the 5.7
offsets there. For 4.27.2, a self-resolve alone is not evidence of SRV access.

On the verified 5.7 layout, with nonzero eye adaptation, verify the original
Native pair first. For each Quad family, pass the first wide view's exposure owner
through Unreal's dedicated InitOptions field during the other three local-view
constructors. Restore the caller's field immediately. Each view is constructed as primary
with a separate temporal state. Reject an existing override, unexpected caller,
out-of-order view, mismatched family, duplicate state or divergent final owner.
Other adapters retain the manual exposure requirement. Compare both eyes before,
during and after the switch, especially on bright exteriors. Shared adaptation
does not guarantee matching local exposure, screen-space effects or translucency.

**Lighting:** UE5.7 can disable Lumen in a four-view family. In a comparison scene,
disabling Lumen in Native reproduced the cooler lighting seen with Quad. The pilot
does not raise the engine's two-view Lumen limit or change lighting settings.
The optional linked path requires separate evidence for the Shipping renderer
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

Construct four non-instanced, independent primary views in order: left/right wide, then left/right focus.
Each uses its own state and projection. The focus pair reuses the physical eye transforms, not
a second pose update. The viewport must verify identity, rectangles, origins and matrices before
a frame can be published. A render-thread confirmation, matching resource generation, successful
D3D12 copy on the bound queue and an exact released swapchain image ticket are all required to
submit one four-view projection. No stale, partial, wrapped or repurposed stereo atlas is eligible.
The target size stays unchanged; per-view recommendations are fitted into one single-slice atlas.
This is a correctness experiment, **not a performance claim**.

The desktop mirror uses the frame's accepted rectangles and asymmetric FOVs on the engine
scene after successful submission. The wide crop is mapped through the matching focus
projection in one scene draw. Missing evidence, lower focus density, unsupported formats
or an unavailable PSO keep the existing wide-only path. It never reads an XR swapchain
image after release. The desktop read retains the engine texture, SRV heap and composite
PSO/root until its own fence retires. No fifth view, readback, additional copy or wait.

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
