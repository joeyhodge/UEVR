# ProSpi player preservation

The existing default-off Balanced and Heavy settings are retained. This change
does not alter the crowd/world-cull hook, camera matching, zoom, dolly, FOV,
gameplay, ball follow, replay, celebration or interview framing.

## Verified native paths

The player visibility handoff is in the game's native player updater, not a
general Unreal object/primitive visibility scan. Its model handle is an integer:
zero is valid and UINT64_MAX is the invalid dummy observed in the live roster.

| Edition | Image size | PE timestamp | Handoff RVA | Enabled | Bounds | Transform object | Visibility byte |
| --- | --- | --- | --- | --- | --- | --- | --- |
| eBaseball 2.3.0 | 0x2e02a000 | 1790730967 | 0x5851c98 | +0x6e0 | +0x7e0 | +0x388 | R12B |
| eBaseball 2.4.0 | 0x3365b000 | 1794475923 | 0x5905d08 | +0x6e0 | +0x7e0 | +0x388 | R12B |
| ProSpi 2025 | 0x2beeb000 | 1773341438 | 0x5600809 | +0x6d8 | +0x990 | +0x380 | R15B |

Each build is checked independently against its enabled-flag branch,
bounds setup, native bounds-pointer setter, matrix-copy producer and renderer
handoff. Unwind ownership must also cover the handoff. Identity alone is not
permission to assume the other edition's layout. Unknown builds retain the
previous signature-based path where it validates; otherwise no hook is installed.

The native culling object contains a row-vector affine transform at +0x110.
The same local AABB supplied by the game's updater is transformed to a conservative
world sphere. The independently checked camera/component bridge converts native
coordinates to UE coordinates as X/Z/Y * 10. Invalid/non-finite/oversized bounds
and changing transforms do not authorize restoration.

## Runtime behavior

- Balanced uses a fixed 256-entry, four-way associative identity/history cache.
  Current HMD relevance does not require a promotion slot or prior broadcast
  visibility, so cache collisions cannot impose a player-count limit.
- The observer reads the final corrected per-eye pose. With game FOV matching
  off, or Dolly on, the existing projection output is the unscaled headset
  matrix; the observer can copy those current optics across a shot change.
  Non-Dolly matched FOV still requires both observed projection results from
  the current shot. Neither path reevaluates matching/smoothing or changes a
  camera/projection output. A conservative projection union, body bounds and
  head-motion margin cover both eyes and asymmetric/canted headsets.
- Only current camera-generation packets at most 250 ms old authorize HMD
  relevance. A body independently proven relevant by valid HMD geometry can
  bridge a missing packet for at most two engine ticks AND 100 ms, within the
  same generation or one cut. Fresh outside-HMD geometry, identity reuse,
  PLAYEROFF and world/mode retirement revoke this proof. The handoff cannot
  renew itself, and a Heavy override alone cannot establish it. Genuine
  game-visible history retains its separate 3-second/500-ms bounds. Forced
  readback never teaches either history.
- Heavy remains an explicit all-enabled fallback. It does not require a frustum
  packet and does not run the HMD observer. Native state identity is read at the
  actual callback instead of relying on the old eight-state pointer-probe cache.
- Both ordinary paths preserve PLAYEROFF. State/vtable/model/transform identity is checked
  again before changing only the proved visibility register's low byte. No game
  function, property write, object-list walk or allocation is performed by this
  native callback.
- The engine tick publishes active-world identity using class-identity-scoped
  reflected field offsets, with no per-tick negative property discovery. Native
  callbacks remain on the game's original call thread, with thread-local caches
  and no engine/UObject calls; they need not be assumed to run on the engine tick
  thread. Off, 2D, inactive HMD, mode changes and world transitions revoke the
  guard/history authority. View readers use nonblocking lock attempts.

### Optional pinned plate pair (eBaseball 2.4.0 only)

The recorded pre-pitch roster had both the catcher and plate umpire disabled,
not simply outside a camera frustum. The engine's reason for hiding them is
not known. Match Day's separate default-off seat option requires Balanced,
the validated player handoff and role sites, a live match at the pinned park,
both eyes of the stationary stock plate view, and a distant seat. The game
thread must observe both hidden roles at their distinct plate locations on
the preceding tick. Each current actor must still match its identity,
bounds, transform and headset view. No retained player pointer is dereferenced.
The visibility override uses the existing renderer register, never writes
the enabled flag, and never seeds the Balanced cache. Unpinning, losing the
seat or changing world/mode revokes eligibility. Heavy is not a substitute.

The cut-entry optimization avoids false projection invalidation and short
hide/show cycles, not normal engine player updates. The verified backend
visibility setter also changes actor and child ticking, so it is deliberately
not skipped just because the requested visible bit is unchanged. Existing
frustum bounds, head-motion margins and current-view player selection remain
unchanged; no additional actors are hidden to improve a benchmark.

The read-only live roster fixture contains 48 native states: 40 enabled real
models, seven disabled states and one enabled invalid-handle dummy. It is not
proof that intentionally disabled players should be enabled.

## Stadium scope

The stadium guard reuses successful eligibility validation only between learning
and forcing within the same operation. Original calls, reentrancy, maintenance
and restoration still retain their existing ownership/liveness checks. Its scan
budgets, geometry selection and visibility-proof requirements are unchanged.

Unknown hidden-on-entry background variants are deliberately not authorized from
names, mere ownership or LastRenderTime. A timestamp alone cannot establish the
mesh binding/active variant that produced it, and an earlier override could train
it. Existing structural handling and genuine game-visible learning stay in place.

## Verification and testing

`compatibility-policy-tests` checks the captured native code for both editions,
every witness-byte mutation/truncation, model zero/-1, PLAYEROFF, reuse, cache
collisions/pressure, the live roster, signed coordinate conversion, frustum edges,
asymmetry, stale packets and cut generations. The cut fixture retains 19
read-only snapshots around nine paused automatic cuts. Its replay checks current
player classification and explicitly simulated first-view gaps; it is not a
frame-level measurement of visibility toggles or an FPS result. Tests also check
handoff expiry, tick wrap, fresh outside results, identity reuse and retirement.
The existing stadium and camera fixture suites remain required.

Build success is not HMD confirmation. Test Balanced with unchanged camera
settings in normal pitching/batting, field/bench head turns, a crowded celebration,
an interview and a stadium/level transition. Verify intentional off states stay
off. Heavy remains available for a controlled comparison, not a promised FPS fix:
drawing extra models still costs CPU/GPU work. The isolated CPU workload does not
measure engine draw cost or end-to-end frame rate.
