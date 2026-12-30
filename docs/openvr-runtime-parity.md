# OpenVR compatibility parity

The OpenVR adapters use the existing Unreal discovery contracts, but validate
their own compositor destinations and submission lifetimes. The OpenXR
swapchain, projection, asynchronous wait and frame-submission paths remain
independent.

## Compatibility paths

- UE5.8/5.9 dedicated Slate: retain the validated color texture and its SRV,
  convert incompatible formats (including R10G10B10A2) to owned BGRA8, and
  copy only matching images into the OpenVR overlay. Healthy BGRA copies keep
  the legacy path. A mismatched or unproven UI image is withheld. On resize,
  the guarded overlay is unbound and its queue consumers retire before its
  resource is released. This is UI format conversion, not HDR scene mapping.
- Dune (UE5.2): the validated render/RHI frame handoff and missing secondary
  SmartGI input repair support OpenVR. Native Fix still requires the existing
  validated singleton and Same Pass contract. OpenVR handoff carries a runtime
  and pose epoch identity. Packed color remains packed; scale a flat scene only
  when the current AMD presentation/eye layout establishes that it is flat.
  True Stereo and the Native dual-view probe remain opt-in.
- Phantom Blade Zero and ParadoxDrive: apply the existing Native Fix packed
  scene extent checks to OpenVR, and verify both eye copy boxes before recording
  a Native pair. Reallocate only after consumers retire.
- Dead Island 2 (UE4.25): Synchronized Sequential waits for the verified
  packed scene before recording eye copies, and rebuilds the eye allocation
  after the desktop bootstrap. It does not use the OpenXR AFR depth workaround.
- UE5.9: the validated DX12 Present-state witness also protects OpenVR scene
  copies. DX11 Native Fix validates the packed scene, independent right
  capture, device and both actual OpenVR eye textures before permitting the
  linked-family transaction. An incomplete split is not handed to Submit.
- S.T.A.L.K.E.R. 2 (reviewed UE5.5 DX12): the existing default-off exact-pair
  experiment can use OpenVR. A verified RHI transaction supplies a tagged
  OpenVR pose and the corresponding texture bounds. The last accepted pair
  can be reused from the existing owned eye buffers for at most three frames
  and 100 ms, with the original pose and bounds. No stale packed half is used
  as a substitute for that transaction. Unproven startup remains on the
  existing path. Sharpening priority is separately opt-in as before.

On the eBaseball-focused branch, the authored automatic framing window and TV
camera trims can also use OpenVR. The window intersects the raw lens
tangents with the actual cropped projection, then applies the existing
conservative eye-rotation margin. Missing or invalid optics do not authorize
an automatic correction. No camera parameters or player-preservation rules
are ported into unrelated branches.

## Validation

The openvr-parity-tests target covers format, extent, alias, pose-ring,
generation and pair-reuse rejection cases. D3D12 WARP executes the production
R10-to-BGRA conversion at multiple extents and checks the readback's color and
alpha. D3D11 WARP verifies separate left/right outputs from a packed scene and
right capture. The ordinary compatibility tests and camera regression tests
remain applicable.

Live regression matrix:

- R10 Slate: GRIDLANDS Demo, Staged Open House, HomeTogether, BimboParadise
  or another matching dedicated-Slate title; menus, HUD, overlay on/off,
  spectator, and resolution change.
- Dune: Native and Native Fix in a world and world-off menu; optional Synced
  True Stereo separately; verify lighting, pose handoff and transitions.
- PBZ and ParadoxDrive: inject normally, toggle Native Fix, resize and
  transition from a menu or cinematic to gameplay.
- Dead Island 2: Synced startup, both eyes, resize and return to Native.
- UE5.9: Development and Shipping; DX12 with the debug layer, and DX11
  Native Fix activation, disable, resize and level travel.
- Stalker 2: baseline and opt-in exact pair, valid receipts and bounded
  reuse, then toggle off or change levels. eBaseball: standard TV and
  automatic framing with OpenVR, preserving unrelated gameplay shots.

Passing these offline tests establishes the copy and policy contracts, not
that a physical SteamVR runtime or every supported game has been exercised.

References: Valve's [DirectX 12 submission contract](https://github.com/ValveSoftware/openvr/wiki/DirectX12),
[projection tangents](https://github.com/ValveSoftware/openvr/wiki/IVRSystem::GetProjectionRaw),
and Microsoft's [CopyResource restrictions](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-copyresource).
