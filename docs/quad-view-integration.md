# Quad View: integration map

This page is for whoever merges or maintains Quad View. It lists every place
the feature touches, what each piece does, and the rules that keep it from
affecting other rendering methods. Player-facing settings are in
[quad-view.md](quad-view.md); the history of the engine-specific fixes is in
[quad-view-ue4-ue5.md](quad-view-ue4-ue5.md).

## The one rule

Quad View is Rendering Method 3 and is off by default. Every code path it adds
is behind one of two checks:

| Check | Meaning | Used by |
| --- | --- | --- |
| `VR::is_using_quad_view()` | The method is selected and no mode that excludes it is on (AFR, 2D screen, stereo emulation). | Settings, gaze sampling, the cvar overrides. |
| `FFakeStereoRenderingHook::is_quad_view_active()` | The engine is rendering four views this frame. Adds: the Quad-Views-Foveated layer's session is running (without it, or on OpenVR, the game renders Native Stereo), not NASCAR, no SceneView/Splitscreen compatibility, UE4 opt-in and its settle gate. | Every hook, the outline, the submit. |

With any other rendering method both return false and no Quad View code runs,
with one exception: `get_desired_number_of_views_hook` answers 4 during
`PostInitProperties` when Quad View is *configured*, because Unreal sizes
`LocalPlayer::ViewStates` only once.

## Files that belong to Quad View

These are new files. They can be taken as they are.

| File | What it holds |
| --- | --- |
| `src/mods/vr/QuadView.hpp` | Portable math and bookkeeping: slots, atlas layout, sharp window, gaze filter, UE4 call order, LOD offset finder, per-frame snapshot, projection, outline rects. No Windows, D3D or UESDK includes. |
| `src/mods/vr/QuadViewVR.cpp` | The `VR` member functions that exist only for Quad View: cvar overrides, culling driver, snapshot accessors, settings panel. |
| `src/mods/vr/QuadViewCulling.hpp/.cpp` | Experimental small-actor culling for the wide views (off by default). |
| `src/mods/vr/QuadViewLayer.hpp/.cpp` | Finds and configures the Quad-Views-Foveated API layer (see below). |
| `tests/QuadViewTests.cpp` | Unit tests for `QuadView.hpp` and `QuadViewLayer.hpp` (`quad-view-tests` in CTest). |
| `docs/quad-view*.md`, `docs/images/quad-view-*.png` | Documentation. |

## Changes inside existing files

Each block is marked with a `Quad View:` comment. Searching for `quad_view`,
`quadview::` and `QuadView` finds all of them.

### `src/mods/VR.hpp`

- `RenderingMethod::QUAD_VIEW = 3` and its name in the method combo.
- One block of accessors (`is_using_quad_view`, `get_quad_view_settings`,
  `get_quad_view_layout`, `get_quad_view_frame_game/_render/_live`, ...).
- One block of `ModValue` members named `m_quad_view_*`, and their entries in
  the options list. Config keys are `VR_QuadView*`.

### `src/mods/VR.cpp`

| Function | Change |
| --- | --- |
| `initialize_openxr` | Requests `XR_EXT_eye_gaze_interaction` and `XR_FB_eye_tracking_social` only when Quad View with *Follow gaze* is selected, and records which the system supports. Starts OpenXR with the layer when Quad View is selected, and without it if that fails. |
| `update_hmd_state` | One call: `update_quad_view_cvars()`. |
| `on_pre_engine_tick` | One call: `update_quad_view_culling(...)`. |
| `on_draw_sidebar_entry` | Draws `draw_quad_view_ui()` under the method combo when Quad View is selected. |

### `src/mods/vr/FFakeStereoRenderingHook.cpp`

| Function | Change |
| --- | --- |
| `resolve_quad_view_index` (new, static) | The view index 0..3 of a hook call, or -1. UE5 passes the index; UE4 passes the stereo pass, so the call order within the viewport draw is used (`quadview::CallOrder`). |
| `quad_view_declares_four_views`, `is_quad_view_wanted`, `is_quad_view_active` (new) | Configured; configured and the layer runs; the four views are being drawn. |
| `get_desired_number_of_views_hook` | Returns 4 while active, and during `PostInitProperties` when configured. |
| `get_view_pass_for_index_hook` | View 0 is the only primary; with instanced stereo, views 0 and 2. |
| `adjust_view_rect` | Returns the view's rect in the atlas from the frame snapshot. |
| `calculate_stereo_view_offset` | Maps the view to its eye; only the first view of each eye samples the pose; drives the culling swap. |
| `calculate_stereo_projection_matrix` | Sharp views get an off-axis projection around the sharp window. |
| `sceneview_constructor` | UE4: one view state and eye pass per view. Both engines: LOD bias for the wide views. |
| `post_init_properties` | UE4.25/4.26: publishes or replays the four view states. |
| `game_viewport_client_draw_hook` | One line: bumps the draw epoch used by the UE4 call order. |

### `src/mods/vr/runtimes/OpenXR.hpp/.cpp`

| Where | Change |
| --- | --- |
| `PipelineState` | `quad` / `quad_set`: the frame's `quadview::FrameSnapshot`. |
| `initialize_actions` | Creates the eye gaze action and space when the extension is enabled. |
| `ensure_fb_eye_tracker` (new), `OpenXREyeTrackingFB.hpp` (new) | Fallback gaze source `XR_FB_eye_tracking_social`, used only when EXT is unavailable. The bundled OpenXR 1.0.22 headers predate it, so the declarations are copied from the Khronos header. |
| `update_poses` | One call: `update_quad_view_gaze(display_time, pipeline_state)`. |
| `update_quad_view_gaze` (new) | Samples and filters the gaze, places the sharp windows, stores the snapshot with the frame. |
| `get_game_quad_snapshot`, `get_render_quad_snapshot` (new) | Look a snapshot up by frame number, for the game thread and for the outline. |
| `consume_events` | Begins a quad views session when the layer is loaded; falls back to a stereo session. |
| `end_frame` | No depth while active. In a quad views session every projection layer carries four views: the atlas rects, or the stereo pair twice when Quad View is off. |

### `src/mods/vr/D3D12Component.cpp`, `D3D11Component.cpp/.hpp`

| Function | Change |
| --- | --- |
| `on_frame` | With the outline on, draws it into the submitted copy. The atlas itself goes through the existing double-wide copy. |
| `draw_quad_layer_outline` (new) | The outline. |
| `D3D12Component::on_reset` | Releases the outline's descriptor heap. |

### Other files

| File | Change |
| --- | --- |
| `src/mods/PluginLoader.cpp` | Skips plugins whose file name contains `foveat` when the config selects Quad View. |
| `src/mods/vr/runtimes/VRRuntime.hpp` | `rendered_tangents`: the field of view each eye is rendered with. |
| `cmake.toml`, `CMakeLists.txt` | `quad-view-tests` target; new sources are picked up by the existing globs. |
| `.github` workflow | Builds `quad-view-tests` with the other offline tests. |

## How a frame flows

1. **Pose update (game thread, `update_poses`).** The gaze is sampled at the
   predicted display time and filtered. The atlas layout and the two sharp
   windows are stored in that frame's `PipelineState` as one `FrameSnapshot`.
2. **View setup (game thread, stereo hooks).** Unreal asks for four views. Each
   hook resolves the view index, reads the snapshot of the frame being built
   (`get_quad_view_frame_game`) and returns the view's atlas rect, eye offset
   and projection.
3. **Render (Unreal).** Four views into one render target: wide pair on top,
   sharp pair below.
4. **Copy (render thread, `on_frame`).** The atlas is copied to the double-wide
   swapchain image as it is.
5. **Submit (`end_frame`).** One projection layer with four views, each pointing
   at its rect of the atlas, from the snapshot of the frame being presented. No
   depth. The layer upscales, blends and sharpens.

Steps 2 and 5 use the same snapshot for the same frame number. That is the
invariant that keeps the sharp image and its window together.

## The Quad-Views-Foveated API layer

mbucchia's [OpenXR API layer](https://github.com/mbucchia/Quad-Views-Foveated)
(MIT) turns the four views into the stereo image the runtime expects. How to
install it is in [quad-view.md](quad-view.md#installing-the-layer).

- `VR::initialize_openxr` calls `quadview::layer::prepare`, which writes the
  layer's settings, adds its folder to `XR_API_LAYER_PATH` and checks that the
  loader finds it.
- `VRRuntime` keeps the stereo view configuration: poses, sizes and fields of
  view are the eyes' own, and the sharp windows are UEVR's. Only
  `xrBeginSession` and `xrEndFrame` know about four views.
- Sharpening, edge blend and the output size are read when OpenXR starts. A
  density or resolution change made later resizes the views, not the output.
- If the layer is missing or refuses to start, the game renders Native Stereo;
  the panel and the `[QuadView][Layer]` log lines say why.

## Engine state Quad View changes, and restores

All through `QuadViewCVarOverride` in `QuadViewVR.cpp`, which saves the game's
value and puts it back when Quad View or the option is turned off, but only
while the value is still the one Quad View set.

| Console variable | When | Why |
| --- | --- | --- |
| `r.Tonemapper.Quality` → 1 | *Remove vignette* | Each sharp view would get its own vignette. |
| `r.DefaultFeature.AutoExposure`, `r.EyeAdaptationQuality` → 0 | UE5: *Freeze auto-exposure* (off by default). UE4: *Same exposure* (on by default) | Fallback when the four views adapt to different brightness. |
| `foliage.MinimumScreenSize` | *Cull objects smaller than* > 0 | Culls tiny foliage in the wide views. |
| `r.EmitterSpawnRateScale` | *CPU particles* < 1 | Thins Cascade particles. |
| `vr.InstancedStereo` (read only) | UE5 | With it on, the views are drawn as a wide and a sharp pair, each with its own primary. |
| `r.AllowOcclusionQueries`, `r.GPUStatsEnabled` → 0 | UE4 only | Query crash on the first four-view frame. |

## Building and testing

- `build-dll.bat` does an incremental Release build of `UEVRBackend.dll`.
- `quad-view-tests` covers everything in `QuadView.hpp`. The rendering paths
  need a headset; the log lines to look for are listed under *Verification* in
  [quad-view-ue4-ue5.md](quad-view-ue4-ue5.md).
