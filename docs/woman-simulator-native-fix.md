# Woman Simulator Native Stereo Fix

On the verified UE5.6.1 DX12 build, legacy capture discovery selected
different UTexture offsets across retries. The renderer did allocate usable
capture textures, but the wrong object chain prevented publication.

Three live generations and the exact executable agree with the existing
Hellraiser owned-capture checks: matching game/render-thread texture resources,
the FTexture/FRenderTarget pair, and the same texture, shader, gamma and native
accessors. Woman Simulator uses those checks only for the verified executable
image in DX12 Native Stereo with Native Fix enabled. The source must match twice
in the same generation and the native texture must match the device, format and
eye extent. This path does not update global texture offsets or replace a gamma
vtable.

Publication retains the owned resource identity for the right-eye renderer. The
renderer rechecks that exact chain and generation instead of using generic
texture getters; the compositor consumes the retained D3D12 resource in the
frame packet. A changed owner, resource, vtable or native texture is rejected.

The UE5.6.1 hair prepass in this build assumes a secondary eye has a second
entry in the view array. Native Fix keeps the original pair unless Same Pass
is on, Preserve Secondary Pass is off, and the constructed right view has
actually been labeled primary. This also protects a change to those settings
between view construction and rendering. Hair settings are not changed.

## Runtime check

Start a fresh process with Native Fix off and check both headset eyes and the
desktop in gameplay. With Same Pass on and Preserve Secondary Pass off, enable
Native Fix and wait for Active. Verify both HMD eyes, then compare Left and Right
in Desktop Spectator Eye if available. Recheck after loading a level, and verify
that either incompatible pass option preserves the original views rather than
crashing. A visible Auto fallback on the desktop during initialization does not
prove the HMD right eye rendered.

If ordinary Native still has green flicker on a fresh process, record it
separately; the owned capture change does not modify ordinary Native submission.
