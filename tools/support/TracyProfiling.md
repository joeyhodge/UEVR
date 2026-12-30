# Optional Tracy profiler (0.15.1)

Normal UEVR builds have `UEVR_ENABLE_TRACY=OFF`. No Tracy instrumentation,
profiler initialization, listener, sampling or GPU query work runs in them.
Do not set `TRACY_ENABLE` directly: the parent build owns the client and its
flags, including for the static UESDK linked into UEVR.

## Build a diagnostic backend

Configure a separate build directory from the same branch:

```powershell
cmake -S . -B build-tracy -G "Visual Studio 17 2022" -A x64 -DUEVR_ENABLE_TRACY=ON -DUEVR_BUILD_COMPATIBILITY_TESTS=ON
cmake --build build-tracy --config Release --target tracy-profiling-tests uevr
ctest --test-dir build-tracy -C Release -R "^tracy-profiling-tests$" --output-on-failure
```

Alternatively, run the manually dispatched **Tracy Diagnostic Build** workflow
on the desired branch. It uploads only a clearly labeled diagnostic backend
and its matching symbols, not a normal release.

Keep the diagnostic DLL/PDB together in a separate injector folder. Use the
same branch, profile and runtime settings for controlled comparisons. Normal
releases remain the usual choice for gameplay.

The diagnostic DLL starts one static client on the backend startup thread,
outside the Windows loader lock. It is pinned until the game exits: there is
no safe live unload/restart of injected UEVR hooks. Save/disconnect captures
before closing the game; the process releases the profiler at exit without
joining workers from DllMain. The old standalone SDK-test DLL is not built in
this diagnostic configuration. Embedded UESDK uses the same parent client;
no Unreal layout/discovery changes or separate SDK profiler are required.

## Capture

Download the matching Windows tools from
[Tracy v0.15.1](https://github.com/wolfpld/tracy/releases/tag/v0.15.1).
The client uses on-demand collection, IPv4 loopback only and no broadcast,
code transfer, crash-handler replacement, call-stack sampling, system tracing
or frame images. Disconnected **diagnostic** builds still have a client and
some instrumentation cost. Do not compare their raw FPS with normal releases
as if there were no measurement overhead.

After injection the UEVR log identifies a Tracy diagnostic backend. In the
Tracy GUI connect to `127.0.0.1` (usually port 8086; Tracy may choose the next
free port). Alternatively, from PowerShell use:

```powershell
Get-NetTCPConnection -State Listen -LocalAddress 127.0.0.1 |
    Where-Object OwningProcess -eq $gamePid
& "$tracyTools\tracy-capture.exe" -a 127.0.0.1 -p 8086 -s 35 -m 10 -o "$captureDir\hitches.tracy"
```

Set `$gamePid` to the actual game PID, `$tracyTools` to the extracted tools and
`$captureDir` to a new or existing local capture directory. Use the verified
Tracy port for that process. The example captures 35 seconds with the
collector memory limit set to 10% of system physical memory. Do not run the
GUI and CLI collector against the same client simultaneously. End and save
the trace before quitting. Do not enable any other heavyweight capture
during the same performance comparison.

For a capture tied to the actual loaded UEVR DLL/PDB, the support helper
verifies the process and its loopback listener and records a build receipt:

```powershell
pwsh -NoProfile -File .\support\capture-tracy.ps1 -GameProcessId $gamePid -CaptureTool "$tracyTools\tracy-capture.exe" -Port 8086 -Seconds 35
```

No hardcoded backend hash is required. The helper rejects ordinary
non-profiling builds, invalid ports and stale DLL/PDB pairs before connecting.
It does not inject, change settings, reset graphics or stop the game.
Review capture metadata and local paths before sharing.
The default frame set and named Present/UGameEngine::Tick tracks help find
long frames. CPU zones distinguish runtime waits, command recording and
submission, Native Fix ownership and packet checks, Ghost Fix owner checks,
Slate, UObject refresh, and (on baseball branches) camera/visibility work.
These zones measure elapsed CPU-side time; a long wait does not by itself
prove GPU saturation or a driver fault.

## Offline analysis

Use the matching CSV exporter after the capture, preferably with the game closed:

```powershell
pwsh -NoProfile -File .\support\analyze-tracy.ps1 -Trace "$captureDir\hitches.tracy" -CsvExport "$tracyTools\tracy-csvexport.exe"
```

Add `-Baseline <other.tracy>` for side-by-side exports or
`-EventsFor "Native Fix/"` for individual samples of matching zones. Reports
include frame statistics, inclusive and self times, slowest zones and capture
hashes. Times are nanoseconds; nested inclusive times cannot be summed as
exclusive CPU work. Ignore startup/partial frames when selecting comparable
steady-state intervals. Keep the capture and matching backend/PDB for analysis.

Tracy also supports an optional offline Python MCP sidecar from its pinned
source (see the [upstream manual](https://github.com/wolfpld/tracy/blob/v0.15.1/manual/tracy.tex)).
It can load and compare saved captures. Its evaluation tool executes Python,
so run it manually on a trusted local machine, do not expose it to the network
and stop it when finished. Neither the sidecar nor the offline tools are
installed, started or required by UEVR.

## GPU limitations

The D3D11/D3D12 Tracy GPU helpers in 0.15.1 are not used by this integration.
Their initialization/retirement paths can block or reuse query slots before
retirement is proven. A safe future integration needs bounded query resources,
validated queue/device ownership, fence-based retirement and nonblocking
collection (including on device loss, resize, disconnect and shutdown).
Use the existing UEVR support/ETW GPU captures for actual GPU execution time;
Tracy CPU copy/submit zones are not GPU timings.
