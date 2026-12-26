# Native Fix page checks (Experimental)

Under **VR > Unreal > Native Stereo Fix**, enable **Native Fix page checks**
and save the game profile. The key is `VR_NativeStereoFixPageChecks`.
It defaults to false, including on reset or loading a profile without the key.
The checkbox does not turn on Native Stereo Fix or change the rendering method.

The option only applies where Native Fix validates the two original scene
states. It is independent of UE member offsets, graphics API and compositor.
It cannot enable unsupported engine layouts, bypass a game-specific guard,
or change Ghost Fix, RHI command validation, camera framing or quality settings.

On native Windows with 4 KiB pages, UEVR can check individual resident
pages in the main EXE rather than query entire protection regions. The
fast checks require read-only aligned pointer slots and execute/read code.
Both states and both slots are still read; module ownership remains required.
A failed protected read rejects the candidate. Other mappings (including
DLLs), uncertain permissions and Wine/Proton keep the normal checks.
Only the main image extent and OS function are retained, never validation
results. Turning it off skips discovery and page queries.

Compare the same scene with Native Fix active, changing only this option.
Check both eyes, level transitions and re-enabling Native Fix. A gain is
most likely when CPU traces show expensive scene-state memory queries.
This is not a GPU optimization. Support diagnostics record the request,
not proof that a particular address qualified.

## RHI command image page checks (Experimental)

Under **VR > Unreal**, enable **RHI command image page checks** and save
the game profile. This is a separate, default-off option
(`VR_NativeRHICommandPageChecks`). It does not enable Native Fix. Test
it on its own in D3D12 Native Stereo, with or without Native Fix.

Only the existing vtable-based RHI command hook can use this path.
It changes neither discovery nor command selection. Legacy commands,
other rendering methods, 2D mode, stereo emulation and split screen
keep standard validation. No particular engine version guarantees a hit.

The command still needs valid alignment, stack exclusion and a writable
range covering the entire object. Its vtable must still be module-owned.
For the first slot and its execute address, the same Windows image and
page restrictions above apply independently. DLLs, uncertain pages and
Wine/Proton keep standard range checks. A protected read failure rejects
the command. No result is reused for the next command or frame.

Compare the same repeatable shot with just this option changed. Confirm
head tracking and both eyes through camera changes and level loads.
Support snapshots record the request, not a count of optimized checks.
Less CPU time validating a command need not improve GPU-limited frame
rates or remove stalls elsewhere in the frame.
