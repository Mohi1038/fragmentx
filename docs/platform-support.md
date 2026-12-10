# Platform support

FragmentX keeps its allocator, workload model, optimizer, and `.fxtrace` event
model in shared C++ code. Capturing an arbitrary process uses the operating
system's dynamic loader, so that part has a separate backend for each OS.

| Platform | Process capture backend | Current limits |
| --- | --- | --- |
| Linux | `LD_PRELOAD` shared library | Static binaries and secure-execution programs can reject loader injection. |
| macOS | `DYLD_INSERT_LIBRARIES` interposition library | SIP and hardened runtime can block injection for protected programs. |
| Windows | No process capture or allocator replacement backend | Applications can use the instrumented `CaptureSession` API and allocator library. |

Build on Linux or macOS with process capture enabled (it is enabled by default):

```sh
cmake -S . -B build -DFRAGMENTX_INTERPOSITION=ON
cmake --build build
./build/fragmentx capture --output workload.fxtrace -- ./your_program
```

On Linux the backend uses `LD_PRELOAD`; on macOS it uses
`DYLD_INSERT_LIBRARIES`. Both backends write the same versioned trace records,
so analysis and optimization do not depend on the capture mechanism. The
instrumented API remains available on platforms without a process injection
backend.

Process capture and allocator replacement are separate modes. `fragmentx
capture` records eligible process allocation calls. `fragmentx run --summary --
<program>` launches an eligible target using the native FragmentX malloc shim,
and `fragmentx run --policy <policy.json> --summary -- <program>` requests
policy routing. The CLI waits for a runtime initialization handshake and, for
policy runs, verifies that allocations reached a policy arena. It returns an
error if the dynamic loader ignored the shim or if no policy allocation was
routed. This prevents an unsupported target from appearing to have run under
FragmentX.

On macOS, protected or hardened system executables can ignore
`DYLD_INSERT_LIBRARIES`; they cannot be forced to load the replacement with
this mechanism. Linux secure-execution binaries can likewise ignore
`LD_PRELOAD`. Static executables and programs using their own allocator may
bypass interposition. On macOS, direct calls to allocator-zone entry points
such as `malloc_zone_malloc` are not interposed by the current replacement;
the runtime handshake proves the library loaded, not that every allocation
uses FragmentX. Applications using those APIs require a separate coverage
audit and are not currently validated as fully replaced. The runtime
replacement API coverage and current validation matrix are documented in
`fragmentx-0.11-report.md`.

Trace replay evaluates an ordered allocation trace. It does not execute an
application and is not evidence that an application used FragmentX.

The process capture backends record calls through common C heap functions,
including aligned allocation entry points. Allocator-specific information
such as true usable size may be unavailable, so traces can leave
`allocated_size` unset. Static binaries, custom allocators that bypass these
entry points, or protected processes can produce incomplete traces.
