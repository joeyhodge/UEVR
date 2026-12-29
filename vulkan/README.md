# UEVR Vulkan: Win64 experimental OpenXR host and diagnostics

## Satisfactory headset quick start

Epic CL 588266 only. Native stereo only. This is not a verified headset
release. The game can crash on exit even without UEVR. Use an offline
test save, PowerShell 7 x64 and a Vulkan-capable system OpenXR runtime.

1. Extract **all** of the `uevr-vulkan-experimental` ZIP. Close Satisfactory
   and exit Epic from the tray. Double-click **Start Satisfactory VR.cmd**.
2. In the Epic window it opens, set Satisfactory launch arguments to
   `-vulkan -NoHMD -windowed -ResX=1280 -ResY=720` and launch only this game.
   Do not add `-emulatestereo` or use the ordinary injector.
3. Once both side-by-side views are stable, finish resizing/loading and
   press **Enter** in the starter. Keep it open. Insert opens the headset
   panel; with it open, F5 recenters and End disconnects.

Quit Satisfactory and Epic completely after each test. Restore your old
launch arguments. The starter never edits these or changes the XR runtime.
For a preflight without starting anything, run `"Start Satisfactory VR.cmd" /check`
from Command Prompt. For a nonstandard Epic launcher location, use the
manual steps below with `-Launcher` on the Factory script.

## Scope

This is a diagnostic build, **not a general Vulkan headset release**. The explicit loader layer
observes startup, queues and window-system presentation. By default it
does not record commands or read pixels. The explicit Phase 2 snapshot
adds a one-shot readback. The live simulator fixture also records temporary
image transitions and copies, and submits completion fences. Neither enables
device extensions, changes image creation flags or calls OpenXR/OpenVR in
the game. Do not inject UEVR alongside the layer. The Development-only
-BackendLayer test and the opt-in Epic menu observer replace the probe
with the Vulkan-enabled UEVR backend itself. The original diagnostic
scripts are still simulator-only. The following **separate** opt-in path
does not start the normal Framework, desktop injector or profile.

## Continuous Native Stereo (experimental)

Only the exact two builds in [Compatibility.md](Compatibility.md) have
camera adapters. This is not a general game launcher. The external host
uses real OpenXR calls, not stereo screenshots. Tested with OpenXR
Simulator 1.7.1, **not yet on a physical HMD**. A passing simulator test
does not prove hardware timing or motion comfort. Use an offline game.

The experimental `vulkan` branch defaults to ON for a **new** CMake build
directory. Other branches default to OFF. Existing CMake caches retain
their value; pass `-DUEVR_ENABLE_VULKAN=ON` or `OFF` explicitly to change it.
This only selects build targets. It never changes the game's RHI or
registers a system Vulkan layer. For a DX-only build, configure with
`-DUEVR_ENABLE_VULKAN=OFF` and use the regular injector.

For the `vulkan` branch CI package, extract the entire
`uevr-vulkan-experimental` artifact, keeping the directory layout. Start
in `vulkan-probe/Release` and follow the launch examples below. Do not
mix the DLL with a different host or inject over an active layer.

For a source build, use `-DUEVR_ENABLE_VULKAN=ON`, Vulkan headers, the Win64 Vulkan
import library and glslc. Build `uevr-vulkan-backend` and
`uevr-vulkan-openxr` in Release. From `<build>/vulkan-probe/Release`
in PowerShell 7, use one of the following (do not inject another backend):

```powershell
$sim = @{ Simulator='D:\Sim\openxr_simulator.json'; Frames=600; ExerciseTracking=$true; OpenMenu=$true }
# Epic closed, Satisfactory options: -vulkan -NoHMD -windowed -ResX=1280 -ResY=720
$run = .\Start-UEVRVulkanFactory.ps1 -GameDirectory 'D:\Games\Satisfactory' -OpenXRHost
# Launch ONLY Satisfactory from this Epic session. Wait for two stable
# views. Finish loading a save and/or maximizing the window before attaching.
.\Start-UEVRVulkanOpenXR.ps1 -ObserverSession $run.ObserverSession @sim
# Exit game and Epic completely after the run, and restore launch options.
```

```powershell
# Alternative: the exact Robot Wars Development package, SM5 or SM6
$game = @('..\..\..\RobotsWarsTemplate\RobotsWarsTemplate.uproject',
    '-sm6','-NoHMD','-windowed','-ResX=1280','-ResY=720','-NoSaveConfig',
    '-ini:Engine:[SystemSettings]:r.RDG.Events=3,[SystemSettings]:r.OneFrameThreadLag=0',
    '-forcevulkandrawmarkers')
.\Start-UEVRVulkanOpenXR.ps1 -Exe 'D:\Package\Windows\Engine\Binaries\Win64\UnrealGame.exe' -ArgumentList $game @sim
```

* Neither example uses `-emulatestereo`. The verified startup adapter
  requests Unreal's built-in two-view device; `-NoHMD` keeps Unreal
  from claiming the headset. On disconnect the camera overrides retire,
  but Unreal retains the split device until the game exits.
* Epic's `-OpenXRHost` listener can stay idle through a long world load.
  It sleeps on a single-use event until attach or device cancellation.
  Start the client only after the game has settled: it verifies the
  current process and gives the listener 15 seconds to claim a fresh
  camera lease. A missing host heartbeat still retires the active
  camera after 10 seconds. A second attach requires a new game process.
* Add `-Validation` for SDK checks on the **simulator client**. Only the
  host uses the portable runtime. The script checks per-process projection
  and quad reports in the new local run directory, including missing
  layers, and fails the test on a gap. Simulator instrumentation may read
  pixels; the host's normal GPU handoff does not. Check the initial
  optical centers when comparing asymmetric views. The final pose-age
  summary measures sample to host release for fresh pairs only, not
  display latency. The Epic observer reports transfer timings on retirement.
* Optional `-VerifyDraw` is **simulator only**. It negotiates VXR6 with
  the backend; a VXR5 peer cannot silently downgrade this check. On the
  exact Development and Epic builds only, the game-thread viewport call
  must see the tracked stereo pair before **and** after the original
  renderer runs. The check covers family and view ownership, pass and
  index, distinct view states, origins, rectangles, scene and targets.
  Only the pose and packed extent survive that call. A rejected draw
  fails the test; the hook does not rewrite a family, draw another view
  or establish GPU completion. Other calls go to the original renderer.
  Check `OpenXR viewport verified=... refused=0 last_reason=0` as well
  as frame, layer and validation results. A clean draw count alone does
  not prove that the compositor received every frame.
* For the simulator only, select `-RenderMode NativeFix` or
  `-RenderMode Synced` on Start-UEVRVulkanOpenXR.ps1. For Epic, **also**
  add `-AllowSplitViews` when starting the launcher with `-OpenXRHost`.
  Choose just one mode per launch. Native (the default) never splits a
  family. Both experimental modes require the draw check above, plus
  their own backend/host protocol; neither falls back to a Native image.
  These are Vulkan experiments, not the DirectX capture or tick hooks.
  See [split-view limits and measurements](Compatibility.md#split-view-tests).
  For example, with Epic closed, the launch options above, and the
  simulator splat already defined:

  ~~~powershell
  $run = .\Start-UEVRVulkanFactory.ps1 -GameDirectory 'D:\Games\Satisfactory' -OpenXRHost -AllowSplitViews
  # Launch Satisfactory and wait for a stable outdoor gameplay HUD.
  .\Start-UEVRVulkanOpenXR.ps1 -ObserverSession $run.ObserverSession -RenderMode Synced -ColorMatte @sim
  ~~~

  For the lower-latency comparison enter `r.OneFrameThreadLag 0` in
  Satisfactory's console after the world loads, then close the console
  **before** starting the host. This is optional and can reduce throughput.
  Neither the launcher nor the backend sets or persists this value.
  Relaunch the game for the next mode. The backend reports up to eight
  rejected draw layouts on retirement (`event=host_layout_rejected`).
  They describe ordering and equality within one presentation only;
  no image handles, pixel dumps or persistent shader IDs.
* Optional `-Timing` is **simulator only** and off by default. Add it to
  `Start-UEVRVulkanOpenXR.ps1`, not to the game's command line. This
  writes [timing.csv](Compatibility.md#reading-the-timing-report) in the
  printed OpenXR session directory when the run ends. Use matched host
  and backend builds: VXR5-8 use QPC microseconds for frame age, and
  refuse VXR1-4 peers. Timing is not required for the precise clock.
* To explicitly try the system OpenXR runtime, replace the entire
  `@sim` splat with `-Headset`. No `XR_RUNTIME_JSON`, test motion, frame
  limit or validation layer is accepted there. No runtime registration,
  device-extension changes or persistent game/profile edits are made.
  This requires XR_KHR_vulkan_enable2, matching game GPU and driver,
  timeline/Win32 sharing, SRGB RGBA8 or BGRA8, and opaque stereo plus a
  quad. Unsupported configurations stop; there is no DirectX fallback.
* With the game focused: Insert toggles the headset ImGui panel. While
  open, F5 recenters, F6 cycles neutral, opaque and experimental tint
  fitting, F7/F8 adjust width, F9/F10 adjust distance and End disconnects.
  Keys are not swallowed;
  they may also activate game bindings. These are session-only controls,
  not the complete UEVR menu or controller support.
* The OpenXR projection uses the rendered eye poses and FOVs. At a
  missed game refresh only the complete projection and its own quad can
  repeat, within 90 ms of release and 150 ms of the pose sample.
  Recenter or tracking loss invalidates prior requests. A stale GPU
  transfer is returned, not displayed. The camera worker retires on
  disconnect or heartbeat expiry. Use one session per game process.
  On Epic the first request alone can spend up to a 120 ms polling
  budget filling the pipeline. At elapsed display intervals the host
  locates fresh views for subsequent draws, without changing the poses
  on already-rendered images. The log reports this startup wait and
  request count separately. It does not retry the wait on a gap.
* The pre-Slate A2B10G10R10 SDR image supplies both eye rectangles.
  The GPU writes a fresh premultiplied UI layer, optionally fitting
  neutral translucent pixels against the original image. `-ColorMatte`
  starts in experimental tint mode. For changed pixels with clear
  source alpha and partial final alpha, it also checks whether adjacent
  colors fit a common blend within the same eye. This is not lossless
  Slate isolation: ambiguous pixels retain their composited color.
  Width, height, generation and device identity are fixed during the run.
  Restart after a resize or ownership change. This path does not select
  HMD-recommended render dimensions or handle HDR.

## Renderer choice and Satisfactory

Select the renderer in the game and restart it before loading a backend.
There is no in-place DX/Vulkan device switch. An explicit Vulkan launch
is never a request to start DXGI. The experimental backend checks the
command line and, on modular FactoryGame builds, the owner of the active
RHI's virtual table once at startup. A loaded D3D or Vulkan loader by itself
is not sufficient. Unknown layouts never authorize a camera hook.

* A verified DirectX renderer without a conflicting Vulkan flag follows
  normal UEVR startup. The standard build does not contain this experiment.
* Explicit Vulkan without authorization stops before Framework, DX hooks,
  input and profile writes. No UEVR in-game overlay is expected. The initial
  scope is **not** automatic detection of ini-selected Vulkan on every game.
* Epic and Steam share the startup policy, not the authorization to use
  private layouts. For a new distribution run Get-UEVRVulkanInventory.ps1
  with -GameDirectory pointing at the game root or Engine\Binaries\Win64
  in PowerShell 7. The JSON contains PE identities only. No DLL is loaded,
  the game need not run, and the output contains no PDB paths or command
  lines. The same changelist or file names are not proof of compatible code.
* Standalone camera exercise: Epic CL 588266 only. Use a separate injector folder with
  the experimental DLL and no active probe. Start at the menu with
  -vulkan -emulatestereo -NoHMD -windowed -ResX=1280 -ResY=720. Run
  Test-UEVRVulkanCamera.ps1 with -Backend (isolated DLL), -Consumer (test
  simulator executable), -Simulator (portable simulator JSON) and
  -AdapterUUID (32 lowercase hex characters from a previous capture).
  Wait for the PID, then use that injector once on the matching process.
  The temporary lease is bound to that game PID. The script exercises a
  short pose excursion and return and requires confirmed hook restoration.
  Camera-only means **zero** XR projection layers. Exit normally and remove
  test launch options before returning to ordinary play.

### Combined Epic camera and presentation check

For the same reviewed build and flags, fully exit Epic first. From the
staged vulkan-probe/Release directory in PowerShell 7, use the following
**instead of** an injector. Only launch Satisfactory in this Epic session.
The isolated backend watches metadata; the camera remains idle until
the script claims a fresh PID-bound lease and signals the diagnostic
observer within five minutes of readiness. A missing lease, mismatched module, DX
RHI, second backend or probe is not a fallback to injection.

```powershell
$test = .\Start-UEVRVulkanFactory.ps1 -GameDirectory 'D:\Games\Satisfactory' -CorrelatePresent
# Launch Satisfactory in Epic and wait for the split menu.
.\Test-UEVRVulkanCamera.ps1 -ObserverSession $test.ObserverSession -RequirePresentMarkers -Backend $test.Backend -Consumer '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json'
```

Omit both -CorrelatePresent and -RequirePresentMarkers for the original
direct render-thread check. With them
the test verifies SlateRHIRenderer, RHI, Engine and Core identities and
temporarily observes just Slate's two present latency imports. It forwards
both original calls. The camera and marker slots must be restored before
success. A bounded journal correlates an exact pose request at **both**
markers with one successful, generation-matched queue presentation. An
RHI worker handoff is counted separately; it does not authorize pixels.
Rejected or missing evidence, a stale catalog entry or a failed present
cannot produce a match. The test independently checks the exported
frame/request pairs against the simulator log and requires at least one
acknowledged moving pose. This measures the presentation, not the completion
of rendering or the ownership of the repeated right-eye draw.

For a non-destructive UI comparison, let the menu settle, open Options
without editing anything, close Options, and inspect the exit confirmation.
Allow each state to settle for several frames. Compare the classic_sequence
entries in the observer session, not a screenshot of the side-by-side
desktop window. See [Compatibility.md](Compatibility.md) for field meanings
and limitations. To require at least one menu-pattern sample during a
verified camera move, add `-RequireSlateSamples` to the combined camera test.
The script writes slate-observations.csv in its camera session. This is an
offline join by presentation number, game frame and simulator request.
A nearby frame, a camera move without a receipt or evidence from another
swapchain generation cannot satisfy it. These summaries are metadata,
not a Slate capture. Missing overlap is inconclusive, not a broken camera.

To include menu changes made **after** the camera exercise, rerun just
the report with the finished observer log (the one with backend_observer)
and the matching camera session's stdout.log. No game or SDK required:

~~~powershell
.\Get-UEVRVulkanSlateReport.ps1 -Events (Get-Content -LiteralPath $observerLog) -SimulatorLines (Get-Content -LiteralPath $cameraLog) | Format-Table
~~~

Exit the game, fully quit this Epic instance, and reopen Epic normally
afterward. This build has a known shutdown fault in RHIFinalizeContext
even without the observer. Remove the stereo test flags before ordinary
play. Neither metadata check submits projections or changes the XR runtime.

### Satisfactory: pre-Slate scene and live simulator

Epic CL 588266, Vulkan SM6, same launch options as
above. **Do not use a second backend or injector.** Start a fresh Epic
session for each run and leave the scene stationary during the exercise.
Start at 1280x720. To test a maximized client, maximize **before**
starting the camera test, then wait for the new window to settle. The
game, consumer and log must agree on one active SDR surface, generation
and extent. The transfer limit is 640x360 through 2048x1152 packed,
with even width. Actual support also depends on the simulator's layer
limits and the observed pass layout.

~~~powershell
$test = .\Start-UEVRVulkanFactory.ps1 -GameDirectory 'D:\Games\Satisfactory' -CorrelatePresent -SlateFrames
# Wait for the split menu OR a stable gameplay HUD. One exercise per process.
$control = @{
    Backend = $test.Backend
    ObserverSession = $test.ObserverSession
    Consumer = '..\..\vulkan\Release\uevr-vulkan-simulator.exe'
    Simulator = 'D:\Sim\openxr_simulator.json'
    RequirePresentMarkers = $true
    SlateFrames = $true
}
.\Test-UEVRVulkanCamera.ps1 @control
# On a NEW run, use this instead of the previous command:
# .\Test-UEVRVulkanCamera.ps1 @control -LiveSlate -ImGuiOverlay
~~~

Both sides must request `-SlateFrames`. The control saves three private
local .vkpair files (center, motion, return; VKF1 header then packed
10-bit scene and composite planes) and submits **no** projections.
They can include account and gameplay information. Inspect them before
trying the live exercise. Neither exercise samples the WSI images.

`-LiveSlate` sends up to 90 projections using the game-rendered views
and their exact tracked poses. It uses a separate premultiplied RGBA8
quad, with optional moving ImGui test controls. It does not save pairs.
This is a **preview**, not lossless Slate extraction. The simulator fits
black shading or white glyph coverage, checking all three color channels.
In the menu both A2 values must be opaque. Gameplay starts with clear A2;
the result must also agree with the final A2 bucket within quantization
error. The two-bit value is not usable as full-precision coverage on its
own. Changed pixels that do not fit
(including some artwork and blur) retain the original composite as
opaque pixels. Unchanged pixels are transparent. No cross-frame matte
or previous-eye fallback is used. By default this stages two host planes.

Run the menu and gameplay checks separately. Do not load a level or
resize the window during the exercise. After arming, a replacement
swapchain ends the test even if its dimensions match. The script checks
simulator composition counters, sampled GPU readbacks
of both eyes and UI, camera motion, recentering and hook retirement.
Restore Epic normally after testing as described above. This uses
Unreal's emulated stereo callbacks, not production Native Fix or synced
sequential rendering, and does not authorize physical headset output.

### Opt-in engine startup and device-local transfer

For the reviewed Epic build, remove **only** `-emulatestereo` from the
above Epic arguments. Keep `-vulkan -NoHMD`. Quit Epic fully. From the
staged probe directory:

~~~powershell
$test = .\Start-UEVRVulkanFactory.ps1 -GameDirectory 'D:\Games\Satisfactory' -CorrelatePresent -SlateFrames -EngineStereo -GpuMailbox
# Launch only Satisfactory. Wait for a stable stereo menu OR loaded HUD.
.\Test-UEVRVulkanCamera.ps1 -Backend $test.Backend -ObserverSession $test.ObserverSession -Consumer '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -RequirePresentMarkers -SlateFrames -LiveSlate -ImGuiOverlay -EngineStereo -GpuMailbox
~~~

* `-EngineStereo` is an option to the test scripts, **not a game flag**.
  It changes startup before the camera lease, not an already running game.
  The backend waits for the game module on its worker, then intercepts the
  reviewed game-thread initialization call once. It restores the slot,
  tries normal initialization first and refuses an existing XR owner.
  Only on an empty owner does it request Unreal's built-in two-view
  device via its factory, temporarily changing the game-thread stereo
  CVar data and checking restoration. The device belongs to Unreal
  until exit. No late activation or command-line/config rewrite.
  Exit Epic completely after the test and restore your launch arguments.
* `-GpuMailbox` is independent. Select it on **both** scripts, or omit
  it on both for the host control. It requires existing Win32 external
  memory, external semaphore and timeline support. Private pre/post
  planes stay on the GPU. Only a complete presentation with an exact
  pose can schedule a copy to the shared allocation. Submission occurs
  on the original application queue, not the worker. The consumer
  returns ownership via a separate timeline sequence; gaps in game
  presentation numbers do not skip timeline values. The simulator
  still performs diagnostic readbacks. No per-frame game CPU pixel copy
  or wait for an unsignalled consumer value.
* For the matching Robot Wars Development build, use `-EngineStereo`
  with the tracked `-BackendLayer -GpuMailbox` live test and remove
  `-emulatestereo` from its game arguments. Select exactly one shader
  model. Neither layout is authorized by engine version alone.

See [candidate titles and version boundaries](Compatibility.md).

## Build and launch

Configure UEVR normally, adding `-DUEVR_ENABLE_VULKAN=ON`. This is OFF by
default, including in the regular release pipeline. Only ON builds need Vulkan
SDK headers (`VULKAN_SDK` or `-DUEVR_VULKAN_INCLUDE_DIR=<SDK>/Include`).
Build target `uevr-vulkan-layer` or `uevr`. The probe is separate from
`bin/uevr`: use `<build>/vulkan-probe/Release` for a Release build.
For the integrated test, build `uevr-vulkan-backend` in the same configuration.
It stages a byte-identical copy of the backend under the reserved basename
`UEVRBackendVulkan.dll` plus one explicit manifest in `vulkan-backend/Release`.
The reserved name prevents the DirectX startup thread from starting during
Vulkan loader discovery. Do not rename, register, or inject this copy.
The launcher checks the copy against this build's backend before use.

Do **not** bundle the SDK, `vulkan-1.dll`, a GPU driver or validation layers
with the backend. The Windows graphics driver provides the loader. The
probe and opt-in backend use Vulkan headers, not loader imports. The probe
requires its own `UEVRVulkanProbe.dll` and matching `UEVRVulkanProbe.json`
side by side before the game creates the instance. The launcher adds these
only to the child environment. The ordinary DX package does not need them.
The manual smoke and simulator targets link the loader import library;
only the optional live GPU shader requires glslc at build time. Validated
tests also require a discoverable Khronos validation layer at test time.

In non-elevated x64 PowerShell 7, in that directory:

```powershell
.\Start-UEVRVulkanProbe.ps1 -Exe 'D:\Game\Project\Binaries\Win64\Project.exe' -Unreal -Vulkan -ImageNames
```

* Specify the actual game EXE, not a storefront or bootstrapper. Use only on
  your own packages or games that allow diagnostic layers. Do not use on
  protected/anti-cheat titles. If the game relaunches through Steam/Epic, the
  new process may not inherit this session. Check for the actual game
  process's log, not just the bootstrapper's exit. If testing with a launcher
  already started in a probe environment, fully exit the launcher (including
  its tray icon) before starting other games or the Unreal Editor. The target
  check limits observation; it does not prevent layer loading in children.
* Omit `-Vulkan` to use the game's selected RHI. The switch adds `-vulkan` for
  this run only; it cannot add a missing Vulkan renderer or shader library.
  Use `-ArgumentList @('ProjectName','-windowed')` if needed, e.g. for a
  generic UnrealGame.exe. Don't combine different RHI switches.
  If the Windows cook actually includes both Vulkan shader models, pass
  `-ArgumentList @('-sm5')` and `-ArgumentList @('-sm6')` in separate runs.
  Check the feature level accepted by the engine, not just the launch flag.
* `-Unreal` requests a new engine log using `-abslog`. Shipping may ignore
  it or omit logging. For a Development package, target Vulkan shaders in
  Windows platform settings, recook, and keep the matching EXE/PDB. Include a
  visible menu, gameplay with a HUD and a resize or resolution change.
* `-ImageNames` additionally observes 2D image creation, destruction and
  existing debug names. No debug extension or engine setting is forced. A
  Development game may need its own marker support. On a UE 5.8.4 Development
  **diagnostic** run, try adding `-forcevulkandrawmarkers` to `-ArgumentList`
  if names are missing. Do not use that run as a performance baseline.
  The probe logs only
  categories, not raw labels, handles, addresses, pixel data or call stacks.
  No labels is a valid result. A named pool allocation may be reused for
  unrelated passes; never treat its label as proof of its current contents.
  `image_label` identifies an application-created image. A `wsi_label`
  additionally needs a unique match in an enumerated live swapchain. Naming
  does not consume an acquire. A missing label is not a missing frame.
* Requires a modern Vulkan loader with layer interface v2 and explicit layer
  discovery via VK_ADD_LAYER_PATH (or an existing VK_LAYER_PATH). No registry
  installation, edits to profiles, persistent environment changes, or system
  layer changes. Environment variables are scoped to the child process tree;
  observation requires the exact target path. The Vulkan-enabled backend
  also skips Direct3D startup in a marked target. No other backend gets this
  guard. Don't launch another injector.

Logs are saved in `%LOCALAPPDATA%\UEVR\VulkanProbes\<session>`. Exit normally
to collect summaries. Review before sharing: logs include the adapter UUID
and Unreal's own log may contain personal details. Repeated loader lifetimes
get distinct files. Device IDs are file-local; generations are device-local.

## What the results prove

* A successful `event=present` follows a complete swapchain image enumeration,
  an observed acquire and a known queue on that device. The first match per
  generation is logged, not every frame. `chain_end` summarizes active chain
  observations. This is not a GPU completion fence or a displayed-frame count.
* Track old and new swapchains separately; even failed replacement retires
  the old chain for diagnostics. Legitimate late presents from retired chains
  are forwarded unmodified but not counted as fresh. Device loss, missing
  identity, incomplete enumeration, ambiguous handles and overflow cannot
  authorize image access. No API in this layer grants such access.
* Vulkan WSI is not proof of native Unreal Vulkan. Corroborate with the same
  run's LogRHI and LogVulkanRHI. DXVK, VKD3D, overlays and secondary windows
  can present through Vulkan. No single window, RHI or stereo source is
  selected by size, DLL presence, engine version or a command-line flag.
* `transfer_src` reports the swapchain creation flag only. `enabled` reports
  requested external-memory/semaphore device extensions and the timeline
  feature request, not their usability. No adapter UUID is guessed on
  Vulkan 1.0 if the application did not enable the required KHR extensions.
  `family` and `present` distinguish requested queues from presentation.
  Swapchain ownership is not render-target ownership.
* Per device: 64 queue handles, 32 chains, 32 images per chain. Image names,
  if requested, use 8192 fixed slots, at most eight probes per lookup and
  128 reported candidates. Lack of capacity loses diagnostics, not game work.
  Steady presentation uses no per-frame allocation, image scanning, waits
  on GPU work or logging of repeated success. Short metadata locks are not
  held across driver calls.

## Phase 2: direct copy and offline replay

Use only a local Development package you control. Start with metadata only:

```powershell
$game = 'D:\Test\Windows\Engine\Binaries\Win64\UnrealGame.exe'
$options = @{
    Exe = $game
    Unreal = $true
    Vulkan = $true
    TraceTransfers = $true
    ArgumentList = @('..\..\..\Project\Project.uproject','-sm6','-forcevulkandrawmarkers')
}
.\Start-UEVRVulkanProbe.ps1 @options
```

`-TraceTransfers` includes image-name tracking. In `transfer_summary` compare
`acquired`, `recorded`, `submitted`, `presented` and `linked`. A link needs
one live swapchain, an acquired image, a full base-level copy or blit from
a tracked single-sample color image, a directly submitted one-time command
buffer, an acquire wait covering transfer, and a signal waited by successful
presentation on that queue. The trace recognizes `vkCmdCopyImage`,
`vkCmdBlitImage` and `vkQueueSubmit`, not secondary buffers, *2 APIs,
shader draws, split submissions, or all possible writes. A match is evidence
of this transfer, not proof that nothing writes afterward. A miss does not
mean the game missed a frame. This option adds CPU instrumentation, not GPU
work. Do not use this mode as a performance baseline.

For optional **attachment metadata only** on Development builds that use
dynamic rendering, add `-TraceSlate` to the transfer test. UE 5.8.4 examples
need detailed render graph markers; use per-launch arguments, not saved
project or profile settings:

```powershell
$slate = $options.Clone()
$slate.ArgumentList = @($options.ArgumentList) + @('-ini:Engine:[SystemSettings]:r.RDG.Events=3')
.\Start-UEVRVulkanProbe.ps1 @slate -TraceSlate
```

An `event=slate_attachment` means a named tonemap scope stored color into
the same live image view that a later SlateUI ElementBatch loaded and
stored, then the underlying image was copied to a presented window image.
The check uses command-buffer and queue submission order rather than CPU
recording order. It does not inspect draw calls or UI contents, rule out
intervening writes, or imply separate scene, HUD or eye images. It does not
enable readback, add GPU commands or change image selection. No title text
or raw handles are logged. This bounded observer intentionally misses
legacy render passes, unlabeled or partial scopes, secondary command
buffers and ambiguous submissions. An absent match is inconclusive.
Do not use RDG event tracing for performance measurements.

For **one local desktop image** use the following instead. This can include
private HUD or account information. Do not upload the session directory.

```powershell
.\Start-UEVRVulkanProbe.ps1 @options -SnapshotAfter 300
```

The positive threshold counts linked presentations, not seconds. A future
full copy must match the last linked transfer, which must itself be a direct
copy of the same named `RenderingBackBuffer` allocation and generation.
Blits are observation-only. Requires Vulkan 1.1+, an Unreal
instance, an unprotected single-device path, a coherent host memory type,
and a supported 32-bit format at most 4096 x 4096. No automatic fallback.
The first eligible copy in the layer lifetime can append one read of the
same transfer source into a dedicated private buffer and a host-read
barrier. No window image is read. The buffer stays alive until device
destruction, even on discarded recordings. Publication additionally
requires successful matching submit/present and a **subsequent** successful
application `vkDeviceWaitIdle`. The layer adds no wait. Exit normally.
Without completion evidence no frame is exported.

Select the `presentation-*.log` containing `event=frame`, using its device
and generation (example values below). Keep its adjacent `.vkf` file.

```powershell
.\Test-UEVRVulkanSimulator.ps1 -Exe '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -ProbeLog 'D:\Run\presentation-1234-00000000000000000001.log' -DeviceId 2 -Generation 1 -MatchGameApi -Validate -ReplayFrame
```

The separate simulator uploads this single flat image to **both** acquired
eye images at the original dimensions and format. On the first projection
it copies both back to separate buffer ranges, waits for the test fence and
compares every byte before release. Replay requires 90 submitted projections
and no simulator anomalies or failed paints. Requires transfer-source and destination
usage on the simulator images. This tests transport, not live frame pacing,
independent eye views, pre-UI scene ownership, HUD separation, color-space
interpretation, or headset tracking. It is not a zero-copy implementation.

**Optional side-by-side routing control:** use only for a visually inspected
two-view emulation frame from your own Development build. Add
`'-emulatestereo'` to the Slate test's argument list, run it with
`-SnapshotAfter 300`, then add `-SplitEmulatedEyes` to the replay command.
Keep the matching `unreal.log`. The script checks the command line, even
width and an attachment observation for that source. These are not proof
of stereo. The simulator uploads each half with the original row stride and
checks both tightly packed eye readbacks independently. Identical halves
are inconclusive and rejected. A single desktop HUD will still be split;
this is a routing test, not an HMD rendering mode. No automatic detection.
If independent byte verification passes but the simulator flags asymmetric
brightness, inspect its local preview for one-sided desktop widgets. The
test still fails; don't turn off the anomaly check to make it pass.

## Live emulation test (not headset stereo)

This manual test is restricted to the reviewed Win64 UE 5.8.4 Development
UnrealGame binary by digest, in the Robot Wars fixture. It needs the Vulkan
SDK validation layer, the standalone simulator target below and an isolated
test save. Use the package's actual project argument and an unused userdir:

~~~powershell
$gameArgs = @('..\..\..\RobotsWarsTemplate\RobotsWarsTemplate.uproject',
    '-sm6','-NoHMD','-emulatestereo','-windowed','-ResX=1280','-ResY=720',
    '-NoSaveConfig','-forcevulkandrawmarkers','-ini:Engine:[SystemSettings]:r.RDG.Events=3',
    '-userdir=D:\Tests\NewRobotSession','-Seconds=45')
.\Test-UEVRVulkanLive.ps1 -Exe 'D:\Package\Windows\Engine\Binaries\Win64\UnrealGame.exe' -ArgumentList $gameArgs -Consumer '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -DelaySeconds 20
~~~

* Use either -sm5 or -sm6. The delay only places a finite measurement
  window after startup. It does not substitute for verifying the source.
  A resize or source change after locking stops the channel. Restart the test.
* VulkanHook requires a consistent named packed 10-bit intermediate, two
  half-width tonemap draws in submission order, then a full-width Slate
  ElementBatch and a matching acquired/submitted/presented image. Recording
  and publication are separate: every displayed ticket must pass the checks
  again. A rejected but submitted command retires without publication.
* Copies bracket Slate dynamic rendering, outside the rendering scopes. The
  layer restores the attachment layout. Two cached, coherent staging slots
  are reused only after their own same-queue fences signal. No per-frame
  device idle, game fence reuse or waiting for the simulator. Occupied slots
  skip captures. The shared memory mailbox is local to this launch.
* VulkanComponent uses a separate device on the same adapter. It verifies
  GPU readbacks for both pre-Slate eyes and one full-width UI quad. It uses
  the changed composited RGB with binary coverage, **not** an independent
  alpha-correct Slate source. Translucent elements can retain the desktop
  background. Default emulation uses Unreal's camera. With -Tracking the
  simulator sends exact view pairs to the reviewed UnrealGame camera path;
  add -ExerciseTracking for a controlled move and return. Acknowledged frame
  labels and submitted images must agree. During slow game frames the
  consumer can locate a fresh pose on a subsequent predicted interval
  inside a bounded wait. It never substitutes that newer pose for the one
  recorded with a received frame. Empty projections still fail the test.
  On the test machine SM5 showed repeated late images with the normal
  render-ahead setting. For an isolated comparison add
  ,[SystemSettings]:r.OneFrameThreadLag=0 to the existing Engine ini
  argument (same string, not a second override). This is not an automatic
  setting or a recommendation to change other games. Do not relax the
  150 ms pose limit to hide an over-budget result.
  The simulator can save local diagnostic previews on anomalies.
* The test requires 90 verified submissions, distinct-eye and UI evidence,
  validation and independent simulator status. It is not a performance mode.
  Always inspect game and consumer logs. If Unreal creates its debug
  messenger with both masks empty, the default test fails. Optionally pass
  -ControlDirectory for a matching no-probe launch with Khronos validation
  and game-stdout.log, game-stderr.log and unreal.log. Only identical
  messenger mask messages for the same engine and shader level are reported
  as pre-existing; they remain warnings, not clean validation. No simulator
  errors or differences from the control are allowed.
* -SampleTransfer is diagnostic only. It still validates each frame identity
  and submits all three copies every time. It reads back both eyes and the
  quad together on the first, every fifteenth and last frame (7 sets).
  All commands are issued on the bound queue before release. On frames
  without readback the consumer waits for retirement after ending the XR
  frame but before reusing buffers. This reduces verification traffic,
  not game-side readback costs in the default CPU path.
* -ImGuiOverlay on **Test-UEVRVulkanLive.ps1** converts the packed UI
  preview to RGBA8 and layers premultiplied ImGui over each fresh quad.
  Four control pixels check alpha, opaque output and the current/previous
  cursor positions on that specific swapchain image. This is simulated input
  and a clean overlay test, not UEVR's full Win32 in-game menu.
* -GpuMailbox on the **live** launcher requires -Tracking -SampleTransfer
  -ImGuiOverlay, a matching build of both processes and a compute-capable
  graphics family. It is distinct from the synthetic -GpuTransfer below.
  The game must already have enabled Win32 external memory, Win32 external
  semaphores and timeline semaphores. No extension is enabled for the game.
  No implicit fallback to the CPU path is allowed.

  For the verified Robot Wars Development package only, add `-BackendLayer`
  to the live GPU command. This requires the exact executable, one SM
  selection, stereo emulation, NoHMD, Vulkan, the per-session GPU channel
  and matching runtime identities. The test checks the loaded device layer,
  camera owner, restoration and absence of the standalone UEVR probe.
  `-NoRenderAhead` adds `r.OneFrameThreadLag=0` for just this process.
  `-PropagateAlpha` separately requests `r.PostProcessing.PropagateAlpha=1`.
  Both require a single existing Engine ini argument as in the example,
  and check Unreal's own response. Neither is a default or a profile edit.
  Alpha propagation changes scene alpha; it cannot isolate Slate or repair
  a shader that is missing in one eye.

  A tracked GPU packet over 150 ms old is retired locally before export;
  an expired packet on receipt stops the channel. The producer does not
  reuse an exported serial or assign a newer pose to old pixels. Inspect
  `tracking_age` for the sum of request-to-Slate and Slate-to-present
  intervals over n pairs. These include game queues and CPU timing; they
  are not GPU timestamps or headset latency.

  Example with the same fixture arguments and matching control logs:

  ~~~powershell
  .\Test-UEVRVulkanLive.ps1 -Exe 'D:\Package\Windows\Engine\Binaries\Win64\UnrealGame.exe' -ArgumentList $gameArgs -Consumer '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -DelaySeconds 15 -Tracking -ExerciseTracking -SampleTransfer -ImGuiOverlay -GpuMailbox -TranslucentPreview
  ~~~

  The game layer copies pre/post Slate into private device-local storage.
  Only a matching presentation and exact pose permit a subsequent GPU copy
  to the one dedicated export buffer. The consumer checks device and driver
  UUIDs, allocation size, alignment and memory type. A launch-specific name
  identifies the buffer and a separate timeline. Odd signals hand data to
  the simulator; even signals return ownership. Each queue first confirms
  its wait value has already been reached. There is no game queue wait
  for a future XR frame. While busy the layer skips capture. Unexpected
  serials, retirements, lost tracking and mismatches stop the GPU test.
  Neither engine objects nor game handles are exported.

  The consumer splits the packed image, computes the preview, and loads
  ImGui over that output. No pixel data crosses the CPU mailbox. There are
  still GPU copies and verification readbacks: both original planes and
  all three acquired images on seven frames, and small overlay probes on
  other frames. The diagnostic waits for fences; it is not a benchmark.
  `pair_ms` includes waiting for the matching game image. `record_submit_ms`
  includes acquiring XR images. `retire_ms` is a CPU interval, not GPU time.
* -TranslucentPreview is a separate opt-in on -GpuMailbox only. On a
  transparent A2 background and a changed RGB pixel with intermediate A2,
  infer a premultiplied RGBA8 pixel within that alpha bucket. Fall back to
  opaque coverage if the colors are incompatible. The CPU independently
  recomposes every reconstructed sample against the original background
  (within two 10-bit codes) and compares GPU output byte for byte before
  ImGui. A2 has only four values. This is **not** lossless Slate extraction;
  unchanged RGB, effects with additive blending and unknown background
  alpha still need a separate authored UI source for full fidelity.
* -ImGuiOverlay on Test-UEVRVulkanSimulator.ps1 is an independent synthetic
  exercise. It draws premultiplied translucent ImGui to a separate RGBA8
  quad. Four pixels check half coverage, opaque content, a cursor marker
  and transparent clearing at the prior position of that same swapchain
  image. It exercises button input, not the game's Win32 message loop.
* -GpuTransfer uses the probed adapter, instance API and packed 10-bit
  format, but **two fresh logical devices in the simulator process**. It
  requires -Validate -MatchGameApi and a log showing enabled Win32 external
  memory, semaphore and timeline support. It also requests synchronization
  validation. No Windows registry or system runtime changes are required.
  Example from the probe directory:

  ```powershell
  .\Test-UEVRVulkanSimulator.ps1 -Exe '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -ProbeLog 'D:\Run\presentation.log' -MatchGameApi -Validate -GpuTransfer -ImGuiOverlay
  ```

  `-EyeSource packed` (default) tests a side-by-side image. `separate`
  uses independent eye targets in a single draw transaction. `viewport`
  uses only the left half of a packed target and a separate right-eye
  capture. The unused half contains deliberately wrong data. `sequential`
  preserves the first eye before replacing the contents of the same
  image in a second command buffer. These test transport, not the engine's
  Native Fix or Synchronized Sequential renderer. No UEVR mode is changed.
  The default packed extent is 1280x720. `-MatchGameExtent` uses the
  selected probe generation's SDR dimensions (640x360 to 2048x1152,
  even width; odd height allowed). Both switches require `-GpuTransfer`.
  The producer transfers a changing synthetic packed scene and
  premultiplied RGBA8 layer into an unmapped dedicated device-local buffer.
  Each side owns its own Vulkan objects. The shared payload moves via
  OPAQUE_WIN32 memory, EXTERNAL ownership transfers and separate binary
  ready/return semaphores. The XR device splits it into two half-width
  projections and one full-width view-space quad. Two pixels per acquired image verify
  the current serial, eye and UI coverage. With -ImGuiOverlay the freshly
  copied quad is loaded, not cleared, and four more pixels verify blending
  and cursor erasure against the changing background. This control waits
  for verification fences; it is not a frame-time benchmark. This synthetic
  control does not authorize cross-process transfer or any Shipping image.

## Coverage and boundaries

The loader protocol has no UE version whitelist. A Windows-source survey
covered 50 snapshots across all 30 minors from 4.8 through 4.27 and 5.0
through 5.9, including 4.25 Plus and Plus M1. These are source landmarks,
not a runtime compatibility matrix or a table of callable engine offsets.

* 4.8-4.11: no stock VulkanRHI implementation in the checked source packages;
  command-line parsing alone in 4.9-4.11 is insufficient. Custom builds must
  show actual Vulkan presentation.
* 4.12-4.18: Win32 Vulkan WSI paths, including older function-pointer aliases.
  Do not assume a texture native-resource override or a core 1.1 properties query.
* 4.19-4.27 and 5.0: checked Vulkan texture overrides return the surface's
  raw image. 5.1-5.9: the texture holds the image directly; the checked
  sources also have Vulkan image and queue-index accessors. Never treat an
  image as COM, or rely on a vtable index from another title.
* 5.1-5.7: the Windows RHI extension list includes Win32 external memory;
  don't infer external semaphore support from it. Game plugins may change
  the list. 5.6-5.9 also have a graphics queue callback path. The queue
  that presents a window is not proof of the rendering queue.
* 5.8-5.9: the Windows list includes both Win32 extension requests. For
  parallel translation the command buffer is tied to the executing command
  list. Do not borrow a global active command buffer. In 5.8.4 the default
  delayed acquire path can copy or blit from `RenderingBackBuffer` to
  `VulkanBackBuffer` just before Present. Neither name proves scene/UI content.
* Later stereo work needs a live, verified Unreal scene/UI resource and device,
  exact usage, format, lifetime, synchronization, layout and XR graphics-device
  compatibility. No D3D renderer IDs, plugin ABI, headset behavior, controller
  routing, or Direct3D texture getters are changed.

## Regression checks

With `UEVR_BUILD_COMPATIBILITY_TESTS=ON`, build and run `uevr-vulkan-tests`
through CTest (no GPU required). With a Vulkan SDK loader library installed,
there is also a manual `uevr-vulkan-smoke` build target. It creates hidden
Win32 test windows and GPU work in a **separate test executable** only.
Use a Vulkan 1.1+ GPU, Win32 presentation, VK_EXT_debug_utils and the Vulkan
1.0 KHR properties2 and external memory capabilities instance extensions:

```powershell
.\Start-UEVRVulkanProbe.ps1 -Exe '..\..\vulkan\Release\uevr-vulkan-smoke.exe' -VerifySmoke
```

Expect 1.0 and 1.1 instance lifetimes, four logical devices, eight labeled
application images, eight labeled WSI images, eight matched presentations,
replacement generations and normal teardown.
Add `-RuntimeOnly` to that smoke command to exclude SDK paths in the child,
verify the system loader and reject an active Khronos validation DLL. This
switch cannot be used with a game. It does not uninstall anything.
Also run with Khronos validation above and below the probe, and without the
probe. A successful application exit alone does not pass the evidence checks.

## Standalone OpenXR Simulator test

With the same test build options and Vulkan SDK loader library, explicitly
build `uevr-vulkan-simulator`. This is a separate manual test, not linked into
the probe or UEVR. Use a trusted portable OpenXR Simulator 1.7.1 installation
and **one** presentation log with an adapter UUID and a successful present.
From the built probe directory:

```powershell
.\Test-UEVRVulkanSimulator.ps1 -Exe '..\..\vulkan\Release\uevr-vulkan-simulator.exe' -Simulator 'D:\Sim\openxr_simulator.json' -ProbeLog 'D:\Run\presentation-1234-00000000000000000001.log' -Validate
```

* Multiple successful chains? Specify `-DeviceId` and `-Generation` from the
  same log. The adapter selected by OpenXR must match the recorded Vulkan
  device UUID. Requires timeline semaphores and `XR_KHR_vulkan_enable2`.
  No change to the system OpenXR runtime.
* The default simulator control requests Vulkan 1.2. Add `-MatchGameApi`
  to follow the chosen presentation device back to its game instance and
  request the same Vulkan major/minor (1.1 through 1.4), not the driver's
  maximum. Reject ambiguous logs or unsupported versions without falling
  back. The 1.1 simulator device requires `VK_KHR_timeline_semaphore`.
  Matching the API does not reproduce the game's other enabled features,
  queue selection or device lifetime. The probe's older WSI coverage is
  independent of this standalone test.
* A UE 5.8.4 Development test package requested Vulkan 1.1 in SM5 and
  1.3 in SM6. Both used a 10-bit window swapchain without transfer-source
  usage, including after a resize. The separate `RenderingBackBuffer`
  had transfer-source usage. Do not assume either path from the shader
  model or try to copy from a swapchain lacking the required usage.
* Tests the exact recorded color format if allowlisted and advertised.
  `-SrgbControl` explicitly tests RGBA8 sRGB instead; no automatic substitution.
  `-Validate` requires the Khronos validation layer discoverable by the Vulkan
  loader. The launcher checks its activation in loader diagnostics.
* Without `-ReplayFrame`, submits 90 synthetic stereo projections to two eye swapchains. The simulator
  writes periodic status samples, not a synchronous final count. Require
  at least 60 confirmed projections from that process with zero missing
  submissions and clean application teardown. Colors come
  from clears on the simulator device. No game images, headset output,
  color encoding, cross-device transfer, UE stereo or performance are verified.
  Test-only fence waits are intentionally serialized. Logs and simulator
  settings are isolated in a new `%LOCALAPPDATA%\UEVR\VulkanProbes\sim-*` folder.
