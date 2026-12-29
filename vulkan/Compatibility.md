# Windows Vulkan compatibility evidence

This is a test shortlist, not an assertion of VR compatibility. Shipped
shader formats, actual Vulkan device ownership, view ABI, image provenance
and safely synchronized XR submission require separate checks. A title
running through DXVK/VKD3D or a native Linux port is not evidence of a
Windows Unreal Vulkan RHI. Test only permitted offline builds.

| Title | Engine evidence | Scope and next check |
| --- | --- | --- |
| Satisfactory (Epic) | Local UE 5.6.1 CL 588266 | SM6: opt-in two-view startup, tracked pre-Slate scene and GPU HUD on the OpenXR host. Simulator results only; known game shutdown fault. |
| Satisfactory (Steam) | [Developer renderer flags](https://store.steampowered.com/news/posts/?appids=526870&enddate=1692795524&feed=steam_community_announcements); [historical UE 4.26](https://store.steampowered.com/news/posts/?enddate=1632242194&feed=steam_community_announcements) | Get the current Steam module inventory and matching binaries or symbols. Do not substitute Epic addresses. |
| Robot Wars (local Development fixture) | UE 5.8.4 CL 58902052 | SM5/SM6 tracked stereo with the Vulkan-enabled UEVR backend, GPU transport and separate OpenXR HUD. Simulator only; render-ahead can exceed the 150 ms pose limit. |
| TRYP FPV | [UE 5.0 migration from 4.27](https://store.steampowered.com/news/posts/?enddate=1667151846&feed=steam_community_announcements) | Windows Vulkan was an experimental launch option at migration. Good next offline candidate if still cooked. |
| Big Dig Energy | [Patch 1.1.3](https://store.steampowered.com/news/posts/?enddate=1754513129&feed=steam_community_announcements) | Developer announced Vulkan RHI. Verify active Windows build and engine version first. |
| Will To Live Online | [Update 0.56.2, UE 4.26](https://store.steampowered.com/news/posts/?appids=707010&enddate=1634213193&feed=steam_community_announcements) | Historical renderer option; research only. Prefer a self-packaged 4.26 or 4.27 offline control. |
| The Isle | [2016 developer notes](https://store.steampowered.com/news/posts/?appids=376210&enddate=1465833882&feed=steam_community_announcements) | Historical Windows Vulkan support only. Not evidence for a current build. |

## Additional candidates, not an allowlist

The renderer and OS must match the **same release**. Collect the Win64
executable, engine changelist, selected shader model and evidence of actual
Vulkan presentation before testing the camera. A Steam Deck report or
the presence of the Vulkan loader alone is insufficient.

* [Fear the Timeloop - Prologue, 1.0.8](https://store.steampowered.com/news/posts/?appgroupname=Her+Interactive&enddate=1751055387&feed=steam_community_announcements)
  added a DX12/Vulkan switch. Verify the prologue before assuming the
  full game has the same option. [Witch It 1.2.2](https://store.steampowered.com/news/posts/?appids=559650&enddate=1644516041&feed=steam_community_announcements)
  also added Vulkan. Check the current offline build separately.
* [Brickadia on 4.27.2](https://brickadia.com/blog/brickadia-alpha-5-patch-5/)
  explicitly supported Windows -vulkan, but [EA4](https://brickadia.com/blog/changelog-cl18263-ea4-release/)
  moved from 5.8.4 to 5.10.0. That is outside this source review; do not
  use a 5.8/5.9 adapter by version proximity.
* [Captain Gazman, April update](https://store.steampowered.com/news/posts/?enddate=1776006858&feed=steam_community_announcements)
  removed Vulkan on Windows. [Beyond a Steel Sky](https://store.steampowered.com/oldnews/?appgroupname=Beyond+a+Steel+Sky&appids=1146310&enddate=1704096000&feed=steam_community_announcements)
  and [Life Is Strange 2](https://www.feralinteractive.com/en/faqs/lifeisstrange2/latest/linux/)
  describe Vulkan for Linux. None of those claims establishes current Win64 support.
* [Dwarrows](https://store.steampowered.com/app/532750/Dwarrows/),
  [Steel Rats](https://store.steampowered.com/app/619700/Steel_Rats/) and
  [Urban Trial Playground](https://store.steampowered.com/app/988240/Urban_Trial_Playground/)
  list Vulkan under Ubuntu and DirectX under Windows. A Win64 Vulkan RHI
  has not been established for those games.
* Still need Windows build evidence: Cronos: The New Dawn, AstroKill,
  Beyond Enemy Lines, Diluvian Ultra, Faraday Protocol, Golf It!, KAKUDO,
  Shroomscape Zone, Splitgate, Supraland, Voices of the Void and What
  Never Was. Do not test protected online sessions. Firestorm (reported
  UE3) is outside the UE4/5 adapters.

## Live versus synthetic

These are separate simulator checks on a GeForce RTX 2080 Super. Counts
of fresh pairs exclude repeated presentations. The live tests below used
the isolated backend without `-emulatestereo`, including tracking motion,
return to center, ImGui and camera restoration.

| Gameplay (OpenXR Simulator 1.7.1) | Fresh pairs | Projections including repeats | Missing | Mean / max pose age at release |
| --- | ---: | ---: | ---: | ---: |
| Robot Wars SM5 match, 1280x720 | 520 | 1019 | 0 | 28.2 / 47 ms |
| Robot Wars SM6 match, 1280x720 | 520 | 1204 | 0 | 30.6 / 47 ms |
| Epic Satisfactory SM6, new world, 1920x1017 | 620 | 1346 | **2** | 82.5 / 125 ms |

* Both Robot Wars tests disabled render-ahead. No HUD composition
  failures in these three runs. The Epic field test **failed** the strict
  no-gap check: one initial refresh and one expired pair (156 ms).
  Before overlapping the copies, the same world had 60 gaps in 1582
  refreshes. The runs were not identical camera paths or workloads.
  A lighter sky view had no gaps. Do not extrapolate to a large factory.
* In the field run 614 of 620 exports could be queued early. The game
  clock measurements averaged 61.5 ms from pose to recording, 5.8 ms to
  staging and 11.1 ms to publication. These are host timestamps, not
  GPU durations or motion-to-photon latency. A separate test acquired
  the camera successfully after waiting over six minutes to attach.
* Separate **synthetic** GPU controls passed handoff, ImGui and validation
  checks: 90 pairs each for packed targets, two separate targets, a
  packed viewport plus a separate right capture, and sequential redraws.
  This was repeated for both Robot Wars configurations (1280x720) and
  the Epic configuration (1920x1017). These 1,080 pairs use the probes'
  GPU, API and dimensions, not game pixels. Neither Native Fix nor
  Synchronized Sequential can be inferred from successful copies.

### Main viewport verification (VXR6)

The optional simulator check observes the exact main viewport call on
both builds and verifies both sides of the renderer transaction. These
are additional runs, not additional samples from the table above.

| 1280x720, no emulation flag | Verified draws / refused | Fresh pairs | Projections | Missing |
| --- | ---: | ---: | ---: | ---: |
| Robot Wars SM5 menu | 426 / 0 | 200 | 388 | 0 |
| Robot Wars SM6 menu | 437 / 0 | 200 | 459 | 0 |
| Epic field before initial prediction refresh | 633 / 0 | 620 | 1310 | **3** |
| Epic field with initial prediction refresh | 637 / 0 | 620 | 1280 | 0 |

The first Epic test failed at refresh 1 (no offer), then 6 and 7 (same game
frame, sampled pose aged to 156 and 172 ms), despite valid viewport
receipts. A receipt is not an image fence, and draw count is not FPS.
The first request now has a one-shot fill budget, with fresh predictions
for queued draws at elapsed display intervals. No extended pose lifetime
or additional steady-state wait is allowed.

On the Epic retest the host issued five requests before the first offer
at 82 ms. All 620 fresh pairs included ImGui; 660 further projections
held an existing pair. Fresh pose to release averaged 77.46 ms (110 ms
maximum, 22 over 100 ms). The simulator reported no composition failures.
This is one successful startup, not proof of a frame rate improvement
or acceptable physical-headset latency.

### Split-view tests

The simulator can request two independent singleton families using the
same game-owned packed viewport. VXR7 (NativeFix) calls the renderer once
with both families. VXR8 (Synced) calls it twice in one viewport draw,
before the next world tick. This is not a second engine tick, repeated
HUD draw, AFR or a separate captured right-eye texture. It does not
exercise DirectX-specific game fixes. Both preserve the logical right
index, projection, state and destination rectangle while presenting a
primary pass to the renderer. The additional family requests load, not
clear. Confirm both scissored writes and the actual load on the GPU path.

The two reviewed layouts use different family sizes and upscaler sets.
The native copy borrows the screen percentage interface; it must not
delete it or destroy the views. Reject pre-existing upscalers, aliased
storage, changed owners/frames or a failed restoration. No second chance
to render a consumed family. The hook stores no engine objects for later
use. Closing the host prevents new splits and does not cancel restoration
of an in-flight draw. These modes are not enabled for physical headsets.

Robot Wars menu, no emulation flag, render-ahead disabled, ImGui and
tracking enabled, at 1280x720. The scripted click did not start a match.

| Shader / mode | Verified draws | Renderer calls | Fresh | Projected | Missing | Mean sample to release |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| SM5 NativeFix | 342 | 342 | 185 | 358 | 0 | 27.12 ms |
| SM5 Synced | 280 | 560 | 185 | 320 | 0 | 26.69 ms |
| SM6 NativeFix | 810 | 810 | 500 | 990 | 0 | 28.94 ms |
| SM6 Synced | 746 | 1492 | 500 | 973 | 0 | 29.10 ms |

After adding command recording IDs, the SM5 and SM6 menu retests each
completed 220 fresh pairs per mode (Native, NativeFix and Synced).
All six runs had zero refused draws, missed projections or reported UI
composition failures. This does not cover split-view gameplay.

Epic Satisfactory CL 588266 SM6, same 1280x720 outdoor save, simulator
tracking, validation, ImGui and color matte. Counts are bounded sessions,
not benchmark scores. Render-ahead was changed only in the game console.

| Mode | r.OneFrameThreadLag | Draws / calls | Fresh | Projected | Missing | Mean sample to release |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| NativeFix, distinct handles only | 1 | 1373 / 1373 | 620 | 1860 | **1604** | 90.84 ms |
| NativeFix, repeated eye handle | 1 | 631 / 631 | 620 | 1541 | **36** | 91.61 ms |
| NativeFix, repeated eye handle | 0 | 632 / 632 | 620 | 1679 | **15** | 43.11 ms |
| Synced, repeated eye handle | 0 | 621 / 1242 | 620 | 1639 | 0 | 43.04 ms |
| NativeFix, longer test | 0 | 1592 / 1592 | 1500 | 4235 | **19** | 42.23 ms |
| NativeFix, same recording required | 0 | 2273 / 2273 | 1500 | 4772 | **1206** | 42.05 ms |
| NativeFix, recording-aware | 0 | 1501 / 1501 | 1500 | 4011 | **2** | 42.28 ms |
| Synced, recording-aware | 0 | 1501 / 3002 | 1500 | 3933 | **1** | 41.92 ms |

One handle is not necessarily one recording. In the last NativeFix
run the game recycled the left command handle for the right pass 174
times and for Slate four times. **None** of those eye pairs shared one
recording. Track successful one-time begins under the existing observation
lock. For the Epic split HUD only, require either both events on the
same recording, or a later recording on the reused handle. The former
case has synthetic coverage. Both require scissored triangle passes,
clear then load on the same view, the expected Slate batch and a separate
final copy. The generic duplicate-eye rule is unchanged.

All 1,500 scene/HUD pairs in each final run reached the host. Two isolated
NativeFix refreshes still failed the strict no-gap check (94 ms since
release, then a 156 ms pose). Synced reused 86 left command handles for
the right eye and missed one refresh (94 ms since release). Neither
session had layout, viewport or UI composition failures, or a direct-map
scene slot collision. The 90 ms hold and 150 ms sample limits are unchanged.
The mean sample-to-scene interval was 30.7 ms with render-ahead disabled,
versus 78.9 ms in the earlier enabled test. Workloads and build revisions
vary. This is not a universal recommendation to disable render-ahead.

The opt-in tint shader fits three samples along a single axis within
one eye, checks all channels and the coarse A2 bucket, and rejects
conflicting directions. No previous frame or extra render pass. Offline
GPU comparison against the scalar fit on six captured Satisfactory pairs
(both RGBA and BGRA) recovered 11,292-11,652 additional translucent pixels
per gameplay sample and none in the three opaque-alpha menu samples.
Maximum absolute linear recomposition error was below 0.005. Recomposition
at the original position does not prove exact widget alpha over a new
background.

### Reading the timing report

Use the simulator-only `-Timing` switch. The external host saves one row
per rendering decision, up to 16,384, after the session. A gap still fails
the test. The old uptime clock is sampled for comparison only. The 90 ms
hold and 150 ms pose cutoffs use the same QPC domain in both processes.
Neither clock replaces the runtime's predicted display time.

* Match rows by sequence and game frame. A held row keeps the original
  projection and quad. A gap means neither was submitted. Mailbox values
  0/1/2/3 mean available, writing, ready and reading at decision time.
  Verified draws is a running count, not a fence or a frame identifier.
* For fresh pairs, CPU intervals in microseconds cover pose issuance to
  pre-Slate capture recording, staging, waiting for an export opportunity,
  submission to observed completion and publication, host pickup and
  release of the three images. Development stages directly at Present.
  These intervals include scheduling and queue delays, not GPU draw cost.
  XR wait, XR end and host retirement are reported separately.
* GPU intervals in nanoseconds cover the private export, host conversion
  and HUD matte, image copies and ImGui. Each endpoint uses its own
  graphics queue, query pool and timestamp period. No subtraction across
  devices or queues. These intervals can include overlap and dependencies.
  They do **not** time Unreal's passes or measure motion-to-photon latency.
  Zero means not measured, unavailable or below resolution.
* Each endpoint has one transfer in flight. Query commands are outside
  render passes in UEVR-owned command buffers. Read once after the normal
  completion fence, without a query wait. No support on a queue means no
  GPU data there. No extra rendering passes, submissions or pixel readbacks.

### Earlier checks

* Continuous OpenXR host, portable Simulator 1.7.1, NVIDIA RTX 2080 Super:
  at 1280x720 packed, the Robot Wars menu returned 680 fresh SM5 pairs
  (1,304 projections) and 1,050 SM6 pairs (2,309 projections) with
  render-ahead disabled. The Epic SM6 menu returned 730 (1,327
  projections). All three runs exercised injected **simulator pose**
  movement/return, the ImGui panel, the original HUD, SDK validation on
  the consumer, no verification readbacks in the host and camera hook
  retirement while the game stayed alive. No missing projections or
  failed quad compositions on these runs. Prior stress runs had gaps;
  a projection count includes repeated complete pairs and is not game FPS.
  The simulator may perform its own readbacks.
* A separate two-device GPU control replayed six captured Epic pairs
  over all sixteen private pre/post buffer reuse combinations plus first
  use, in both RGBA/BGRA and opaque/neutral modes. It checked unchanged
  pixels, channel order and premultiplied recomposition over the original
  input. This cannot prove true material opacity against other backgrounds.
* The reviewed Development Robot Wars package also starts stereo without
  the game's `-emulatestereo` argument when using the isolated
  `-EngineStereo` fixture. Unreal still owns the built-in stereo device.
  Both the menu and a match submitted 90 tracked frames each on SM5
  and SM6, with seven sampled eye/UI checks per run and no CPU mailbox
  pixel copies.
  This is not a test of a physical headset or the standard injector.
* The Epic device-local transfer control checked six saved 1280x720
  pre/post-Slate pairs on two Vulkan devices on the same GPU. First use
  and all 16 reuse slot combinations matched the input planes and the
  CPU preview byte for byte. This proves transport and shader agreement,
  not an exact alpha source or correct timing in a live game.
* In two independent Epic CL 588266 launches, the game created its module
  after the Vulkan device. The isolated backend verified stereo startup
  without the game flag, then a separate camera lease submitted 90
  tracked pairs at the menu and 90 in a loaded save. All 180 joined the
  exact presentation, game frame and simulator request. No CPU mailbox
  pixel transfer, seven sampled GPU checks per run. This is not zero
  copy. The stock Vulkan shutdown fault in RHIFinalizeContext also
  occurred after these runs. Do not infer a clean exit or Steam support.
* A third Epic launch maximized the window before arming: 1280x720 to
  1920x1017 (generation 2, 960x1017 per eye). All 90 submitted pairs
  matched the new generation and the exact pose. Five other candidates
  were skipped while the mailbox was occupied. The game returned to
  1280x720 (generation 3) after retirement. This does not establish
  resize support during active submission.
* The reviewed Robot Wars package produces a named 10-bit pre/post Slate
  pair. Both shader models passed 90 tracked projections with render-ahead
  disabled for the test, with and without scene alpha propagation. A2 has
  only four values. The opt-in reconstruction is not true isolated Slate.
  The controls use synthetic ImGui input, not the full UEVR settings panel.
* Epic Satisfactory produced 12,822 matched presentations in the color-mask
  probe and 4,767 in the combined camera/metadata test. Both right candidates
  write RGB and alpha according to their pipeline masks. All 16 sampled
  sequences in the latter test had no direct render-thread recording tag,
  despite 69 camera acknowledgments. A Vulkan worker is not the UE render
  thread. Never label its draws with the last camera request.
* The follow-up Epic SM6 menu test matched 5,708/5,708 WSI presentations.
  Slate's two queued latency markers bracketed 111 complete calls. After
  43 without a pose, the observer matched 68 consecutive UE camera frames.
  The simulator independently acknowledged 67 of those requests, including
  all 43 during motion. Both hooks restored, with zero game images sent.
  Do not encode the observed serial difference or infer that two games
  submit on the same thread. This is a retrospective check, not permission
  to start GPU work or attach a different pose.
* The packed, independent and sequential GPU controls run on two simulator
  devices using the recorded Vulkan API and adapter. To graduate from a
  control to Native Fix, verify and retain the engine's actual right
  render target, allocation generation and completed renderer transaction.
  A Vulkan image is not an IUnknown. For Synced, verify a real second
  viewport draw before the next world tick and preserve left before reuse.
  Present parity and reusing an old right eye prove neither. Neither mode
  is enabled for a game by the synthetic tests.

## Source review versus runtime proof

* No Vulkan RHI found in the sampled 4.8-4.11 trees. 4.12-4.17 have a
  different stereo callback shape (float FOV, const rotation); 4.18-4.27
  use enum passes and float transforms. Neither uses the UE5 camera adapter.
* The sampled UE 5.0-5.9 interfaces use indexed eyes and double transforms.
  This is not proof of vtable locations, Vulkan capabilities, markers,
  precise render pass order or cooked shader support. Do not enable a new
  binary based only on a minor engine version.
* Classic diagnostics report viewport assignments separately from draws
  using the last observed viewport/scissor in the same command recording.
  Bit masks: left 1, right 2, full 4, unknown/other 8. Even matching draws
  are only metadata: no shader role or authorization to copy is inferred.
  An acquire wait that lacks transfer coverage remains ineligible.
  The optional classic_sequence event summarizes the observed command
  submissions between present attempts, not execution or completion.
  In its bounded order string L/R denote half-view triangle candidates,
  F a full-width pass, X other draws, C the observed copy. The repeated
  bitmask records duplicate half candidates, not which draw to use. Long
  intros cannot use up the separate paired-view log budget.
  Pipeline and render-pass letters are local to one sequence. A dash
  denotes unavailable or mixed state. Draw counts saturate at + for ten
  or more. Loads (L load, C clear, D other) require one stored, single-
  sample color attachment in COLOR_ATTACHMENT_OPTIMAL throughout that
  pass, otherwise ?. This does not establish layout between passes.
  Pipeline color diagnostics accept a compatible color pass for pipeline
  creation independently of the actual attachment's load/store layout.
  Fixed RGB masks, standard alpha blending and premultiplied blending
  are metadata only. Unknown extension chains remain unclassified.
  In alpha, Y/N denote alpha write permission, not opacity. In shape, T
  matches the reviewed indexed fullscreen triangle (uint16 indices,
  first 6, count 3, base 0, one instance), I other indexed draws and D
  non-indexed draws. Mixed or unknown results are not proof of a pass.
  Indices compare buffer, offset and type, views compare view lifetimes,
  commands compare command buffers. All letters are local to the sequence.
  In the combined run, LRR had shapes TTT and views ABA. The two R draws
  are not distinguishable as scene or UI by draw shape alone.
  In vertices, S matches the full 44-byte Slate
  declaration, s a pruned variant with UV, position and color retained,
  F the 32-byte screen filter declaration, p only its position input
  (a weak match), Z no attributes or bindings,
  ? unknown or mixed, and - a copy. Strides and offsets were checked
  against the Epic 588266 SlateRHIRenderer and RenderCore binaries.
  These signatures are not proof of shader behavior or texture ownership.
  Only the isolated Epic frame exercise uses this as part of a
  multi-condition, whole-surface check. Not a generic eye selector.
  In slate, S means all observed draws have S/s layouts, M a mix and .
  no positive match (including unknown layouts). In compositing, A/P
  require straight/premultiplied source-over RGB **and** source-over alpha,
  B a combination of those, W unblended RGBA writes, X other or mixed,
  ? unknown. These fields cover observed direct draws only. They cannot
  reconstruct UI opacity from a composited two-bit alpha channel.
  Areas L/R/F are left/right/full render areas, X other. Unlike order
  these do not describe the viewport. Slices 0 denotes mip/layer zero on
  a tracked plain single-sample, single-layer image with matching format
  and identity components; L nonzero base layer, V format/swizzle change,
  ? unknown. Even a 0 does not establish memory ownership or visibility.
  Up to twelve extra samples record stable changes in order or Slate
  coverage after three consecutive presentations, separately from the
  periodic budget. A long menu idle should not hide a move into Options.
  Epic CL 588266 Vulkan SM6, 1280x720, emulated stereo, combined test:
  33 sampled stereo sequences, 7 also matched an independent simulator
  receipt (4 moving). All started with LRR, pFp, views ABA, commands ABB,
  the same single image subresource and unblended RGBA writes. The first
  observed Slate batch followed in command C. This is a point to inspect
  **before** that batch, not permission to copy a source or choose the
  second R. This evidence is retrospective and does not identify a shader.

  * Main menu: 9 passes, 3 with Slate layouts. Options: 12 and 4.
    Closing Options returned to 9 and 3. Exit dialog: 14 and 5 twice,
    via a short 11-pass transition. These are observations, not rules.
  * The observed widgets used straight-alpha source-over with alpha writes.
    Filter-compatible unblended draws also occurred **between** widget
    batches. A copy around a single batch misses UI; the composited image
    alone does not preserve a separate background-independent UI layer.
    Accurate backdrop effects still need a separate Unreal-side UI source.
  * All matched samples retained ambiguous=1 and rejected_stage=0x2000.
    Do not use the acquire wait at BOTTOM_OF_PIPE to justify transfer
    access to the presentation image. See [Vulkan stages](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineStageFlagBits.html)
    and [submit waits](https://docs.vulkan.org/refpages/latest/refpages/source/VkSubmitInfo.html).

  A nonzero rejected_stage is the wait mask that failed the transfer
  check. Zero is **not** permission to submit. Unknown state, indirect
  draws, secondary buffers and other unobserved commands preclude inferring
  a complete rendering history from a sequence, even if ambiguous=0.
* Separately opted-in Epic 588266 frame test: three agreeing complete
  presentations, one app image identity, one pinned swapchain generation,
  fixed SDR format and extent, plain 2D transfer source, single-sample stored color
  attachment with a known final layout. Read the **whole** packed image
  before Slate, restore the layout, then read the app's own transfer
  source at its final copy. Require distinct recording tickets, same
  queue, the exact acquired destination, successful presentation, a
  completed fence, a contiguous same-thread Slate bracket, and the exact
  fresh tracked pair. Unknown layouts or devices are not candidates.
  No access to the acquired destination, no selection of one R draw, no
  modification of engine waits. The 1280x720 menu control matched 65
  surface pairs. The scene had two distinct views without the menu.
  A2 was fully opaque in both planes at all RGB changes in the three
  saved controls. A two-bit alpha read cannot extract this menu.
* In a separate saved-world control, the main gameplay HUD used LRFC,
  not the menu's LRR prefix. The two full-screen passes shared the
  pipeline, followed by a single indexed Slate pass and the final copy.
  62 pairs matched; 3 were discarded. All 921600 pre-Slate pixels in
  the center sample had clear A2. The menu-only opacity condition
  correctly failed the gameplay check despite 90 tracked projections.
  Use a separate, strict HUD pattern and validate the neutral-color
  fit against the final A2 bucket when the input starts clear.
  On retest 90 game poses matched 90 projections, with 7/7 sampled
  readbacks showing distinct eyes and a matching overlay. The simulator
  independently sampled 75 fresh quads with no missing compositions.
  These are bounded tests, not measurements of headset frame rates.
* Maximizing the same menu replaced the 1280x720 chain with 1920x1017.
  The packed layout persisted, but the image identity and generation
  both changed. Restoring to 1280x720 produced a third identity. Select
  only a single stable chain at activation. Never revive an older chain
  by matching dimensions or reusing a raw handle.
  A second run armed on generation 2: two 960x1017 eyes and one
  1920x1017 quad, 90/90 tracked projections, 7/7 distinct eye/UI
  samples, and 90 ImGui alpha/clear/input checks. The host path retired
  57 extra captures without publishing them. This does not demonstrate
  throughput parity with a GPU-only path or live resize mid-test.
* Before widening any gate, repeat with and without tracing, both shader
  models when cooked, level changes, resolution and RHI changes, retirement,
  UI opacity and a moving-headset control. Never substitute the previous
  frame's target after an ownership change.

References: [OpenXR rendering and frame timing](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/rendering.adoc)
and [OpenXR Vulkan binding](https://github.com/KhronosGroup/OpenXR-Docs/blob/main/specification/sources/chapters/extensions/khr/khr_vulkan_enable.adoc).
