# FragmentX 0.11 — Native Allocator Integration & Runtime Replacement

## Scope and result

0.11 adds an application-level allocator replacement library and `fragmentx run` execution path. This report records the implementation and validation currently available on the `fragmentx-0.11` branch. It is an engineering status report, not a performance or release certification.

The runtime exposes standard C allocation entry points through ELF `LD_PRELOAD` on Linux and dyld `__DATA,__interpose` on macOS. It directs ordinary allocations through FragmentX after runtime initialization, routes policy-enabled allocations using the existing policy router, and sends pointers it does not own back to the platform allocator. Allocator state is intentionally process-lifetime state: the runtime is placement-constructed and not destroyed during static shutdown, avoiding destructors accessing a dead allocator.

## Runtime and ownership model

- The runtime initializes lazily on the first intercepted allocation. Linux resolves the next libc symbols with `dlsym(RTLD_NEXT, ...)`, with bootstrap storage and a recursion guard for resolution-time allocations. macOS uses malloc-zone APIs for allocations that must be forwarded before initialization; these APIs avoid `RTLD_NEXT` lookup but are **not** claimed to be async-signal-safe.
- FragmentX allocations are tracked by the core allocator's ownership metadata. `free` and `realloc` query ownership before touching a pointer. A FragmentX-owned pointer is released/reallocated by FragmentX; a foreign pointer is passed to the system allocator. Bootstrap-region pointers are recognized separately and retained for process lifetime.
- The allocator object and its metadata live until process exit. Thread-cache teardown and outstanding allocations use the existing allocator lifecycle behavior. This intentionally avoids unloading allocator state while pointers may still exist.
- When a policy is requested, the CLI validates the policy file before launch. The runtime reports successful initialization to the parent over a private pipe; the CLI fails and stops the child if the loader did not initialize FragmentX. A successful policy run must also report at least one allocation routed through a policy arena, otherwise the CLI returns an error instead of implying that the policy took effect.
- Call-site keys now hash module basename and module-relative return address when `dladdr` can identify the module, keeping keys stable across ASLR launches. Trace headers mark this hash format. Hashes can still vary with executable/library changes, compiler/linker layout, or ambiguous module basenames; this is not a permanent source-level site identity.

## Interposed interfaces

| Platform | Interfaces currently interposed |
|---|---|
| Linux ELF | `malloc`, `free`, `calloc`, `realloc`, `reallocarray`, `memalign`, `aligned_alloc`, `posix_memalign`, `valloc`, `pvalloc`, `malloc_usable_size`, plus glibc `__libc_*` aliases for the common malloc/free/calloc/realloc/alignment functions |
| macOS dyld | `malloc`, `free`, `calloc`, `realloc`, `posix_memalign`, `aligned_alloc`, `valloc`, `malloc_size` |
| Windows | No native replacement backend in 0.11 |

Alignment, multiplication/rounding overflow, `realloc` preservation, and foreign-pointer forwarding have targeted coverage. The interposition layer does not claim to cover every allocator-specific extension or every statically linked/custom allocator configuration.

## Platform compatibility

| Target | Status | Evidence and limits |
|---|---|---|
| macOS arm64, AppleClang 21.0.1 | Built and tested | Debug and Release suites, including native C, C++, and SQLite library runs. dyld injection is blocked for protected/hardened binaries. `fragmentx run` detects missing initialization, stops the target, and returns an error. |
| Linux arm64, Ubuntu 24.04 container | Built and tested | Debug and Release suites, including `LD_PRELOAD`, policy routing, and a Git workload. This is a container on an Apple Silicon host, not native Linux hardware. |
| Linux x86_64 | Not tested in this environment | Must be exercised on x86_64 before broad Linux compatibility is claimed. |
| Windows | Unsupported for native replacement | Runtime/analysis builds may be available, but `fragmentx run` cannot replace the process allocator. |

On macOS, dynamic-loader replacement must only be used with targets that permit `DYLD_INSERT_LIBRARIES`. System-protected or hardened executables can ignore the variable. The status handshake prevents a false success report. This is a platform restriction, not a supported workaround for protected binaries.

## Application validation

The native integration fixture checks C allocation calls (`malloc`, `calloc`, `realloc`, `aligned_alloc`, `posix_memalign`), overflow and failure behavior, 4 KiB alignment, a 4 MiB allocation, cross-thread free, and C++ `new`/`delete`, 4096-aligned objects, `std::vector`, and `std::string`. Tests require nonzero FragmentX allocations and frees, zero system-fallback allocation count for these workloads, and nonzero policy-routed allocations in policy mode.

An in-repository SQLite workload links against the SQLite library, creates/indexes/inserts/updates/deletes rows, and checks `rows=4000 sum=10000000`. It runs through FragmentX in default and policy mode; the integration test verifies the result and policy-routing count. This proves allocator integration for this built SQLite workload. It is not a benchmark of a production SQLite application.

A later native macOS audit found that Homebrew SQLite 3.51.2 can call
`malloc_zone_malloc` directly. The current macOS interposition list above does
not include allocator-zone APIs, so the library can initialize and handle some
allocations while other application allocations bypass FragmentX. The small
linked SQLite fixture proves functional behavior for its observed calls; it
does not establish complete allocator coverage. See the
[production-readiness report](production-readiness-report.md) for the profile
and rejected coverage-gated run.

On this macOS machine, `/usr/bin/git` is a protected binary. dyld ignored injection, which the status handshake detects; `fragmentx run --summary -- /usr/bin/git --version` returned 3 and stopped the target. It was not counted as a successful FragmentX application run. On Linux, a real Git binary ran `status --porcelain` against a 100-file repository under FragmentX and reported the expected modified file. SQLite validation links an application workload against the SQLite library; it is not the protected SQLite CLI executable.

No system-malloc/jemalloc/mimalloc performance comparison, allocator latency distribution, RSS comparison, or production workload performance claim is made here. The current integration tests establish correctness and actual routing, not superiority or acceptable overhead.

## Reproduction commands

macOS Debug:

```sh
cmake -S . -B build_011_debug_macos -DCMAKE_BUILD_TYPE=Debug \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=OFF \
  -DFRAGMENTX_BUILD_EXAMPLES=ON
cmake --build build_011_debug_macos --parallel 6
ctest --test-dir build_011_debug_macos --output-on-failure
```

macOS Release:

```sh
cmake -S . -B build_011_release_macos -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=OFF \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build_011_release_macos --parallel 6
ctest --test-dir build_011_release_macos --output-on-failure
```

Linux Ubuntu 24.04 arm64 in Docker (run from the repository root):

```sh
docker run -d --name fragmentx-011-linux -v "$PWD:/src" -w /src ubuntu:24.04 sleep infinity
docker exec fragmentx-011-linux bash -lc 'apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y cmake ninja-build g++ git python3'
docker exec fragmentx-011-linux bash -lc 'cmake -S . -B build_011_debug_linux -G Ninja -DCMAKE_BUILD_TYPE=Debug -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=OFF -DFRAGMENTX_BUILD_EXAMPLES=OFF && cmake --build build_011_debug_linux --parallel 4 && ctest --test-dir build_011_debug_linux --output-on-failure'
docker exec fragmentx-011-linux bash -lc 'cmake -S . -B build_011_release_linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=OFF -DFRAGMENTX_BUILD_EXAMPLES=OFF && cmake --build build_011_release_linux --parallel 4 && ctest --test-dir build_011_release_linux --output-on-failure'
```

Sanitizers:

```sh
cmake -S . -B build_011_asan_macos -DCMAKE_BUILD_TYPE=Debug \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_ENABLE_ASAN=ON
cmake --build build_011_asan_macos --parallel 6
ctest --test-dir build_011_asan_macos --output-on-failure

cmake -S . -B build_011_tsan_macos -DCMAKE_BUILD_TYPE=Debug \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_ENABLE_TSAN=ON
cmake --build build_011_tsan_macos --parallel 6
ctest --test-dir build_011_tsan_macos --output-on-failure
```

Native replacement examples:

```sh
build_011_release_macos/src/cli/fragmentx run --summary -- \
  build_011_release_macos/tests/fragmentx_malloc_smoke
build_011_release_macos/src/cli/fragmentx run --policy policy.json --summary -- \
  build_011_release_macos/tests/fragmentx_malloc_smoke
```

## Validation results

Host: macOS 15.5 arm64, Apple M4, AppleClang 21.0.1, CMake Release/Debug configurations as above.

| Configuration | Result |
|---|---|
| Debug | 72/72 CTest tests passed, including C/C++/SQLite interposition and policy routing |
| Release | 72/72 CTest tests passed, including C/C++/SQLite interposition and policy routing |
| ASan + UBSan (project option) | 71/71 tests passed; native interposition integration is excluded because ASan itself interposes allocation and treats intentionally huge failure-path requests as fatal |
| TSan | 71/71 tests passed; native interposition integration is excluded because sanitizer allocator replacement is incompatible with this loader test |
| Ubuntu 24.04 arm64 Debug container | 73/73 CTest tests passed; includes native C integration, stable-site check, and Git integration |
| Ubuntu 24.04 arm64 Release container | 73/73 CTest tests passed; includes native C integration, stable-site check, and Git integration |

The stable call-site helper was invoked in separate fresh processes and produced the same hash in the test. Policy-enabled process runs verify actual arena routing through the runtime counter. These results are functional checks, not a benchmark dataset; they are not a substitute for independent-process performance measurements.

Application summaries from the local Release builds:

| Workload | Platform | Result | FragmentX-reported allocations / frees | Fallback allocations |
|---|---|---|---:|---:|
| SQLite linked-library workload | macOS arm64 | `sqlite_version=3.51.0 rows=4000 sum=10000000` | 114 / 82 | 0 |
| Git `status --porcelain`, 100-file repository | Ubuntu 24.04 arm64 container | Correctly reported ` M file-42.txt` | 736 / 565 | 0 |

These are single functional runs and counters include process startup/runtime allocations. They are not timing or comparative performance results.

Release artifact hashes from the macOS build before the final documentation changes:

```text
libfragmentx_malloc.dylib  3734c98ed1f0848bd4282579bd19bd9f1050dbfe8625efd17a75220586525a17
fragmentx                  1878c6e7cc52c44ed95d8f33090b3892cf8d7b23c12e2318e50c1d940583d434
```

These hashes identify local 0.11 build artifacts, not published release binaries.

Ubuntu 24.04 arm64 Release artifacts:

```text
libfragmentx_malloc.so  df3737c8ac7673967de13fcb8bc398ba8d41aad7af09da535a5a32ba910eabda
fragmentx              ae31099438b3331b49893eec621bc85d6ab817d8085b00afa310d45e6b23462a
```

## Known limitations and release assessment

- `DYLD_INSERT_LIBRARIES` cannot replace allocators in protected/hardened binaries. The CLI now detects and reports this rather than silently proceeding.
- Linux arm64 container build/integration is validated; Linux x86_64 and native Linux hardware remain untested.
- The system allocator fallback and allocator initialization path have different platform mechanisms. More libc/libSystem variants and real applications need testing.
- macOS applications that call allocator-zone APIs directly are not fully covered by the current replacement. A successful runtime handshake is not proof that every allocation is routed through FragmentX.
- The bootstrap buffer is finite (8 MiB) and its early allocations are retained until process exit. Runtime state likewise intentionally lasts to process exit.
- At 0.11 milestone completion, no allocator performance comparison had been produced. The subsequent [production-readiness report](production-readiness-report.md) records the first SQLite and Git comparisons; those results do not support a general production recommendation.
- Legacy policy/capture files created with absolute-address site hashes may not route under the stable module-relative hash scheme. Regenerate site-dependent policies from captures using the current hash format.
- This branch is **not ready for a broad 0.11 release** until native Linux validation, supported allocator ABI review, and profiled application performance/overhead are acceptable for named use cases. macOS support should be limited to non-protected targets that use the interposed interfaces; allocator-zone callers require separate support and coverage validation.

## 0.11 changelog

- Added native malloc-compatible shared library for Linux ELF and macOS dyld interposition.
- Added ownership-aware foreign-pointer forwarding and process-lifetime runtime state.
- Added policy loading and runtime confirmation to `fragmentx run`; policy runs fail if no allocation reaches a policy arena.
- Added stable module-relative allocation-site hashes and trace flag.
- Added C, C++, SQLite, alignment, overflow, cross-thread free, policy-routing, and fresh-process site-hash integration checks.
- Added explicit failure when protected targets do not load the replacement runtime.
