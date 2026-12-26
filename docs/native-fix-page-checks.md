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
