# Subnautica 2 beta viewport texture handoff

The original adapter applies to `Subnautica2-Win64-Test.exe`, UE5.7, D3D12.
The Win64 Shipping update below shares the viewport Finalize adapter.
WinGDK and other Shipping images retain their existing paths.

The matching developer PDB identifies `FSceneViewport::InitRHI`,
`FRHICommandListBase::CreateTextureInitializer`, and
`FRHITextureInitializer::Finalize`. The initializer and Finalize have separate
hidden output references. The viewport's original allocation output is still
empty immediately after Finalize; its caller subsequently moves the returned
texture into the viewport's owning reference. Reading the earlier reference
leaves UEVR's scene target empty even though the engine created the texture.

The existing bounded initializer/finalize discovery now records Finalize's
own output location for this beta. It accepts two unambiguous stack-relative
LEA argument definitions and no intervening calls, branches, writes, register
clobbers or stack changes. The post-call resolver uses the current RSP/RBP,
checks alignment, arithmetic, user-address bounds and initializer overlap.
No EXE addresses or output displacements are hardcoded at runtime, and RAX is
not used as an ownership guess. Changed setup shapes remain unmodified.

The proven current creator output takes precedence over the earlier allocation
reference: that reference can be empty on first allocation or still hold the
previous buffer during reallocation. Before a
virtual call, the candidate must have a module-owned vtable and match the
PDB/source-verified UE5.7 RHI descriptor shape. The native resource must then
belong to the active device, have a valid render-target-only color shape and
the current eye/packed extent, and differ from the dedicated UI texture.
The engine continues to own and assign its RHI reference; the adapter does not
alter that reference or use the desktop backbuffer as a scene substitute.

The beta's PDB also matches the existing UE5.7 Slate input/output layouts.
No general UI ABI change is made here. The first run failed D3D12 setup before
any scene copy or submit, so correct UI composition must be checked again once
that earlier failure is removed. No settings, rendering method or CVars are
changed. A future engine/layout change needs a new validation, not an address
bump or a blanket extension of the Shipping fixes.

## Slate texture member

The first scene-source correction was confirmed working in Native and Native
Fix, but the UI remained clipped. The beta's developer PDB gives the
`FSlateShaderResource` base a `DestroyState` member at +8. Its derived
`TSlateTexture` stores the actual texture at +0x10, which is also the member
read by the original `DrawWindow_RenderThread`. The legacy mutable-resource
accessor defaults to +8 when the old provider scan is bypassed on UE5.7.
Changing that field does not redirect the UI.

The beta now selects a scoped +0x10 cell only when the resource points to the
current scene texture, its dimensions are sane, and its module-owned first
two virtuals are proven read-only Width/Height accessors at +0x28/+0x2c.
The accessor proof is cached per vtable; those getters are never executed.
Changed layouts or scene identities preserve the original draw. The texture
is restored after the original call and on unwinding. DestroyState, resource
dimensions, the shared SDK offset and Native Fix remain unchanged.

## Native Fix enabled before injection

Starting in ordinary Native, then enabling Native Fix, was confirmed working.
A separate startup attempt with Native Fix already enabled stopped on the first
game tick: its hang dump records an execute access violation in the temporary
post-projection hook stub, whose page is non-executable during the trap.
This occurs before the scene/Slate allocation correction can run.

The Test executable now uses the existing projection-entry LocalPlayer bootstrap,
as Subnautica Shipping already does, rather than patching the immediate projection
return address. Its PDB confirms `ULocalPlayer::GetProjectionData` takes LocalPlayer
in RCX, as that guarded bootstrap expects. Existing entry discovery, callable
PostInit validation, one-time completion and fail-closed handling are preserved.
There is no timer, settings change, exception-retry bypass or shared SafetyHook
protection change. The corrected scene and Slate paths are unchanged.

## Verified Win64 Shipping builds (UE5.7.4)

The shipped `BufferedRT` allocation also uses a separate stack output for
`Finalize`, then transfers that reference into the viewport's owning slot.
UEVR enables the existing two-LEA decoder and device, format, extent and
ownership checks for this verified D3D12 image. An unproven sequence leaves
the ordinary Shipping discovery path unchanged.

The Shipping `FSlateRenderTargetRHI` constructor retains the texture at `+8`,
and its width/height getters read `+0x20/+0x24`. It does not use the beta's
`+0x10` texture cell. Shipping already selects the safe projection-entry
bootstrap, so neither its Slate path nor its startup path is changed.

With Native Fix selected, the older Shipping constructor override labeled
the right eye PRIMARY and placed both eyes at x=0 up front. The newer linked
renderer rejected that already-modified view, then fell back to the pair
with overlapping rectangles. The successful Finalize scene-source adoption
is not involved in this rejection.

Both CL-137997 and CL-141370 preserve the original PRIMARY/SECONDARY pair and packed eye
rectangles during construction and fallback. The validated linked renderer
copies the family, then rebases only the right rectangle and treats that
singleton as PRIMARY for one renderer call. The original rectangles,
metadata and family are restored before publishing. A changed constructor,
unproven layout, or invalid eye pair stays on the original packed render
path. This does not apply the ordinary-Native water CVar preset to Native Fix.

CL-141370 has a different PE image size and stamp. Its viewport Finalize
call uses the same output ABI, and its live-discovered view constructor
has the same rectangle/pass/index code at the same function-relative
offsets. Each build has its own constructor and secondary predicate RVAs;
matching only the executable name or reported UE version does not authorize
the exact-build route.

## Fallback for relocated Shipping code

An unlisted Win64 Shipping UE5.7.4 D3D12 image can use the same Native Fix
transaction when the discovered functions prove the same contracts. The
fallback checks the constructor's actual secondary predicate call target,
the plural renderer's `TArrayView` access, and the viewport Finalize result
write and ownership transfer. Checks are bounded to the main executable and
do not introduce an additional signature scan. The existing family copy,
eye-pair, capture-generation and resource validations still apply.

For a relocated Finalize result, the proven initialized texture getter is
read without calling an engine virtual. Resource type, device and packed eye
extent must match before publishing the scene identity. A new allocation
invalidates that identity. Until the checks succeed, the constructor keeps
both original eye identities and packed rectangles, and the renderer leaves
the pair intact. Different engine patches, GDK and Test do not take this
fallback. The two exact builds still use their original verified routes.
