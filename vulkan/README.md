# UEVR Vulkan: Win64 presentation and frame transfer diagnostics

This is a diagnostic build, **not a Vulkan VR backend**. The explicit loader layer
observes startup, queues and window-system presentation. By default it
does not record commands or read pixels. Only the explicit Phase 2 snapshot
test below adds a one-shot readback. No mode enables device extensions,
changes game image usage or layouts, submits its own work, or calls
OpenXR/OpenVR in the game. Do not inject UEVR for these tests.

## Build and launch

Configure UEVR normally, adding `-DUEVR_ENABLE_VULKAN=ON`. This is OFF by
default, including in the regular release pipeline. Only ON builds need Vulkan
SDK headers (`VULKAN_SDK` or `-DUEVR_VULKAN_INCLUDE_DIR=<SDK>/Include`).
Build target `uevr-vulkan-layer` or `uevr`. The probe is separate from
`bin/uevr`: use `<build>/vulkan-probe/Release` for a Release build.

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
