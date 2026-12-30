# Quad View (experimental)

Quad View is a fourth Rendering Method. Instead of two full-resolution eye
images, Unreal renders four views per frame:

| View     | What it covers                                      | Resolution                        |
| -------- | --------------------------------------------------- | --------------------------------- |
| Wide L/R | the whole per-eye field of view                     | `Quad View Wide Scale` of native  |
| Sharp L/R| a small window around where you look                | `Focus Width/Height` × density    |

UEVR places all four in one atlas render target and sends them to mbucchia's
[Quad-Views-Foveated](https://github.com/mbucchia/Quad-Views-Foveated) OpenXR
layer, which puts them together into one image per eye. The point is to spend
pixels where the eye can resolve them: the periphery is cheap and low
resolution, while the sharp window keeps text and detail crisp.

With the default settings (wide 0.2, focus 0.35, density 1.0) the atlas costs
about 16% of the pixels of native stereo at 3840×3552. The panel prints the
atlas size and its share of native stereo pixels for the current headset.

The engine-specific workarounds and the issues that needed them are recorded
in [Quad View on UE4 and UE5](quad-view-ue4-ue5.md).

## Requirements

- **OpenXR.** On OpenVR Quad View does not start: the game renders plain
  Native Stereo and the panel says so.
- **The Quad-Views-Foveated layer**, version 2.0 or later. Put its files in a
  `quad-views-layer` folder next to `UEVRBackend.dll` (see
  [Installing the layer](#installing-the-layer)). Without it the game renders
  plain Native Stereo and the panel says why.
- **D3D12 (preferred) or D3D11.**
- **Eye tracking is optional.** When the runtime exposes
  `XR_EXT_eye_gaze_interaction` (Steam Frame, Pimax, Varjo, Virtual Desktop,
  SteamVR eye-tracking drivers), the sharp window follows the gaze. Where it
  does not, `XR_FB_eye_tracking_social` is used as a fallback (Quest Pro on
  Meta's own PC runtime; untested). The panel shows which source is in use. Without it the window stays centred, or where the offset
  sliders put it. Turn *Follow gaze* on and restart the game: the extension is
  requested when the runtime starts.

### Unreal Engine 4

UE4 games need *Allow on Unreal Engine 4 (experimental)*, and should use
D3D12. **UE4 + D3D11 can crash with four views** (D3D11 query error); two
UE4.26 D3D11 games have since run with it, so it is worth a try.

*UE4: keep occlusion culling* (`QuadViewUE4KeepOcclusion`, on by default)
leaves the game's occlusion queries on. Turning them off was the first
workaround for the query crash, but without occlusion culling Unreal draws
hidden objects in all four views: in one UE4.26 D3D11 game the draw time went
from 28 ms to 14 ms with culling kept, and the crash did not return. Untick it
only if a game crashes with a D3D11 query error.

The UE4 path uses float view math, declares four views before Unreal allocates
`LocalPlayer::ViewStates`, gives each view its own stereo pass (1–4) and view
state, and maps views by call order because UE4's `GetViewPassForIndex` cannot
tell the four views apart. While Quad View runs on UE4, GPU stats (and occlusion
queries, if you untick the option above) are turned off, and the four views start
only after 60 settled frames.
These workarounds, and the reason each one exists, are in
[Quad View on UE4 and UE5](quad-view-ue4-ue5.md).

## Installing the layer

Take the x64 files of the layer's `Embed` download and put them in a folder named
`quad-views-layer` next to `UEVRBackend.dll`:

- `XR_APILAYER_MBUCCHIA_quad_views_foveated.dll` and `.json`
- `LICENSE` and `THIRD_PARTY`

Leave the `-32` files out: their manifest has the same layer name. UEVR writes
`settings-quadviews.cfg` in that folder each time OpenXR starts. A copy of the
layer installed on the PC works too, and is then used with its own settings.

Do not run the game as administrator: Windows OpenXR then ignores the folder.

## How to enable

1. Use the OpenXR runtime and install the layer (above).
2. In the UEVR menu, set **Rendering Method** to **Quad View (Experimental)**.
3. Restart the game. The layer is loaded when OpenXR starts; until then the game
   renders Native Stereo and the panel says so.
4. Adjust the sharp window and the wide views; watch the atlas line in the
   panel to see the pixel cost.
5. Optional: enable *Follow gaze* under *Sharp views* and restart the game.

Quad View turns itself off while Extreme Compatibility Mode, Native Stereo
Fix, SceneView compatibility, Splitscreen compatibility or stereo emulation is
active, and it does not use the depth buffer (the atlas layout is not the
stereo layout the runtime would reproject with).

## Settings

### Sharp views (where you look)

| Setting | Default | Description |
| --- | --- | --- |
| Width / Height with eye tracking | 0.35 | Share of the eye's field of view covered by the sharp window while it follows the gaze. |
| Width / Height without eye tracking | 0.5 / 0.45 | Used when the runtime started without eye tracking (or *Follow gaze* is off). The window cannot follow the eyes, so it is larger. Chosen once per session, so a blink never resizes the views. |
| Pixel density | 1.0 | Sharp window resolution relative to the headset's native density. |
| Offset left/right, down/up | 0 | Moves the window for trackers that sit slightly off-centre. |
| Follow gaze | on | Use `XR_EXT_eye_gaze_interaction` to place the window. |
| Gaze smoothing | 0.15 ms | Low-pass time constant for the gaze. The default is close to raw (a median of three still rejects spikes); raise it to a few ms for a noisy tracker. `0` follows the raw gaze. |
| Gaze dead zone | 0 (off) | Tangent units (~1.7°) the gaze must move before the window follows. |

The gaze filter averages the eye-tracker signal over the smoothing time (with a
median of three to reject single-frame spikes), so tracking noise is smoothed
without the window trailing a saccade. A dead zone can hold the window for small
movements. When the gaze is lost (a blink, a dropout) the window holds its
place for 500 ms, then eases back to the centre over 150 ms instead of jumping.

### Wide views (periphery cost)

| Setting | Default | Description |
| --- | --- | --- |
| Resolution | 0.2 | Wide view size as a share of the headset's per-eye resolution. |
| LOD scale | 0.5 | Unreal LOD bias for the wide views. Nanite ignores it. |
| Cull objects smaller than | 0 (off) | Sets `foliage.MinimumScreenSize` for the wide views; the sharp area keeps small objects. |
| Also cull small actors | off | Experimental: hides small actors in the wide views through `HiddenActors`. |
| CPU particles | 1.0 | `r.EmitterSpawnRateScale` for Cascade particles. It is a whole-image setting, so it also thins particles in the sharp window. |

### Blending

| Setting | Default | Description |
| --- | --- | --- |
| Edge blend | 0.2 | Share of the sharp window that fades into the wide view. Applies after a restart. |
| Sharpen the sharp views | 0.5 | Contrast-adaptive sharpening of the sharp window, 0 to 1. `0` turns it off. Applies after a restart. |
| Show sharp area outline | off | Green outline for tuning the window. |
| Remove vignette | on | Sets `r.Tonemapper.Quality` while Quad View runs so each sharp view does not get its own dark edges. |
| Freeze auto-exposure (UE5) | off | Sets `r.DefaultFeature.AutoExposure` and `r.EyeAdaptationQuality` to 0. When off, exposure adapts as the game intends and follows the first view rendered (wide left, or sharp left with *Render sharp views first*). |
| Same exposure in the four views (UE4) | on | Freezes the same two variables; UE4 cannot share live exposure here. |
| Render sharp views first | off | Renders the sharp pair as views 0/1. Workaround for games whose Groom hair only draws in the first two views. |

Log lines are prefixed with `[QuadView]`; those about the layer with
`[QuadView][Layer]`.

## Known limitations

- The feature is experimental and is not enabled by default.
- OpenVR is not supported; it falls back to Native Stereo.
- The sharp area is a rectangle; the layer has no other shape.
- Games that draw both eyes in one pass (instanced stereo) may flicker or miss
  scenery. The panel warns about it; use Native Stereo there.
- UE4 support is opt-in and should use D3D12; UE4 + D3D11 crashes with four
  views. See [Quad View on UE4 and UE5](quad-view-ue4-ue5.md) for the full
  engine-specific list.
- Foveated rendering plugins (for example Cheeky Foveated DLSS) fight Quad View
  over the views and render targets. When Quad View is the selected Rendering
  Method, UEVR skips plugins whose file name contains `foveat`.
- Games whose post-process effects only run for the first two views may need
  *Render sharp views first*.
- Nanite meshes ignore the wide-view LOD scale; their detail follows the wide
  views' resolution instead.

## Configuration keys

The settings are stored in `config.txt` like other UEVR options:

`VR_RenderingMethod=3`, `QuadViewWideScale`, `QuadViewFocusWidth`,
`QuadViewFocusHeight`, `QuadViewFixedWidth`, `QuadViewFixedHeight`,
`QuadViewFocusDensity`, `QuadViewFollowGaze`,
`QuadViewGazeDeadZone`, `QuadViewGazeSmoothingMs`, `QuadViewWideLODScale`, `QuadViewSharedExposure`, `QuadViewFreezeExposure`,
`QuadViewEdgeBlend`, `QuadViewShowOutline`, `QuadViewOffsetX`, `QuadViewOffsetY`,
`QuadViewWideMinPixels`, `QuadViewCullSmallActors`, `QuadViewCPUParticles`,
`QuadViewSharpFirst`, `QuadViewAllowUE4`, `QuadViewUE4KeepOcclusion`, `QuadViewDisableVignette`,
`QuadViewSharpen`.

Keys of removed options (`QuadViewCompose`, `QuadViewUseLayer`, `QuadViewFocusShape`,
`QuadViewWideBicubic`, `QuadViewExposureBias`, `QuadViewDebug*`) are ignored.
