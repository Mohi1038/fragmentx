# FragmentX production-readiness gates

Production readiness is a release decision backed by repeatable evidence. It
does not mean that FragmentX must beat every allocator on every workload. The
supported use cases, performance costs, and failure modes must be measurable
and explicit.

## Current gates

| Gate | State | Evidence / remaining work |
|---|---|---|
| Preserve the 0.10 baseline and isolate 0.11 history | Passed | The 0.10 report and benchmark artifacts remain in history. 0.11 implementation, tests, and report are separate commits on `fragmentx-0.11`. |
| Core correctness on supported host platforms | Partial | After the region-statistics change, macOS arm64 Debug/Release passed 74/74 each and Linux arm64 Ubuntu-container Debug/Release passed 75/75 each, including install relocation. Fresh macOS 26.5 arm64 Release also passed 74/74. GitHub-hosted CI for commit `7d31f57e` passed all Ubuntu 26.04 Debug/Release and macOS 26 arm64 Debug/Release jobs. Hosted Linux ASan+UBSan and TSan jobs passed; native Linux hardware profiling and application benchmarks remain open. macOS protected targets cannot accept dyld injection. |
| Native replacement API semantics | Partial | C/C++ fixtures cover malloc/free/calloc/realloc/alignment/overflow/cross-thread free. Linux-only tests verify `reallocarray` overflow preservation and libc-owned pointer usable-size, failed/successful realloc, and free forwarding. The initial launch pipe is close-on-exec and its environment marker is cleared after initialization; a self-exec regression test covers descendant startup. Policy completion uses PID-tagged records in a private temporary file so applications that close the inherited handshake descriptor can still report routing. Linux SQLite/Git clear declared ownership floors but Git falls back 36.6–67.9%; floors do not prove full API coverage. macOS allocator-zone calls still bypass the shim. Early-loader, shutdown, and long-running-process stress on each supported libc remain. |
| Sanitizer and concurrency safety | Partial | macOS and Linux arm64 Ubuntu-container ASan+UBSan and TSan core suites passed 72/72. The GitHub-hosted Ubuntu 26.04 ASan+UBSan Debug/Release and TSan suites also passed 72/72 each; macOS 26 arm64 ASan+UBSan Debug/Release passed 72/72. Replacement is intentionally not tested under sanitizer preload because both runtimes interpose malloc. Long-duration race stress remains. |
| Installable, relocatable package | Passed on tested targets | `cmake --install`, moved prefix, external CMake consumer, and runtime discovery passed on macOS arm64 and Ubuntu-container arm64. Hosted CI and native Linux install tests remain. |
| Reproducible actual-application allocator comparison | Partial; container evidence recorded | Five process runs each for SQLite and Git on Ubuntu arm64 container against system malloc, jemalloc, mimalloc, FragmentX default, and a trace-derived routing policy. Ownership-gated raw JSON, traces, inputs and paired intervals are committed. Git has a 36.6–67.9% fallback share. Native macOS functional checks now include CMake and a 50,000-record Homebrew Python command. A Python policy check reports only 8 routed allocations and 3,301 fallbacks, so its routing coverage is low; none of these macOS checks is a performance comparison. SQLite still bypasses the macOS shim for allocator-zone calls. No native Linux hardware comparison. |
| Performance and memory acceptance criteria | No-go | Repeated container comparison after the fast-path change finds SQLite default statistically compatible with system timing (1.03×, 0.88–1.19) but 35% higher RSS; policy mode is 1.23× (1.02–1.49) and 47% higher RSS. Git timing intervals are wide and include parity, while both modes use 2.66–2.78× system RSS. Earlier session showed materially different absolute times; native platform repeats remain necessary. |
| Profile-guided runtime efficiency | Bottlenecks measured; remediation incomplete | Native macOS `sample` found repeated `dladdr()` lookup dominating the allocator API microbenchmark. An exact-address thread-local cache reduced five-process median from 1077.6 to 28.9 ns/op; system malloc measured 16.6 ns/op in the same build. Linux-container Git `smaps` identified a 64 MiB resident arena high-water accounting for most of its RSS gap. A 16 MiB region experiment lowered Git RSS about 43–44%, but reduced FragmentX-owned allocations and failed the prior default-mode coverage floor; SQLite RSS did not improve. No production remediation is validated. |
| Platform and application support contract | Partial | Narrow 0.11 scope to tested ELF Linux and non-protected macOS targets. A native macOS SQLite audit found direct allocator-zone calls bypass the current malloc interposer; validate allocator API coverage per target application. Decide whether Windows remains unsupported in 1.0 or receives a dedicated backend and native tests. |
| Release automation and artifacts | Partial | Debug/Release/ASan/UBSan and Linux TSan workflows passed on GitHub-hosted Ubuntu 26.04 and macOS 26 arm64 runners; unsanitized jobs include install-relocation tests. Add tagged artifact hashes, supported-platform ABI checks, SBOM/license data, and release-note generation. |
| User-facing operations and failure recovery | Documented; operational validation remains | Added [`operations.md`](operations.md) with isolated evaluation, runtime-summary interpretation, disabling injection, failure recovery, privacy handling for traces, and process-lifetime memory retention. Relative documentation links pass validation. Validate these procedures against release artifacts and supported executable classes before recommending deployment. |

## Ordered work plan

1. The 16 MiB configuration experiment is complete: it lowers Git RSS but
   increases system fallback and fails the prior default ownership floor;
   SQLite sees no RSS benefit. Keep 64 MiB as the default. Next evaluate safe
   region reuse/decommit or a separately named bounded-memory profile against
   the same workloads, recording fallback, latency, resident pages, and
   correctness. Do not trade RSS for hidden system fallback.
2. Repeat paired SQLite and Git tests on native Linux x86_64 and native Linux
   arm64. Keep at least five process repetitions, raw records and exact
   environment data; do not present container results as native evidence.
3. Add more application workloads and separately evaluate multithreaded Git,
   with correctness validation for nondeterministic pack output.
4. Keep the install-relocation test in hosted CI and add native Linux coverage;
   it has passed on macOS arm64 and Ubuntu-container arm64.
5. Expand ABI and ownership testing. Cover malloc-family aliases, foreign
   system pointers, realloc failure preservation, calloc/reallocarray
   overflow, aligned APIs, page allocations, allocation failure, early
   constructors, multithreaded process exit, and dynamic-library unload
   constraints. Clearly reject allocator combinations that cannot maintain
   pointer provenance.
6. Run native Linux ASan, UBSan, and TSan core suites; arm64 container
   ASan+UBSan and TSan core suites now pass. Run unsanitized replacement
   integration separately. Add repeated stress for policy swaps, thread
   churn, cross-thread frees, large allocations, and memory pressure.
7. Define the initial supported production matrix. At minimum, obtain native
   Linux x86_64 and arm64 results and a native macOS result. Either implement
   Windows replacement with an OS-appropriate backend or state explicitly
   that 1.0 supports Linux/macOS only.
8. Publish performance evidence with absolute values, paired ratios, 95%
   intervals, raw JSON, application/library hashes, compiler flags, kernel,
   CPU model, allocator versions, and exact commands. Report regressions and
   workloads where FragmentX is a poor fit. Performance results are a go/no-go
   criterion for specific recommended configurations, not a universal claim.
9. Finish CI/release packaging: Debug/Release, sanitizers, CTest, install
   consumer, ABI/export inspection, reproducible artifact naming and hashes,
   license notices and SBOM. Tag only after the supported matrix is green.

## Immediate next work

1. Design and measure safe arena reuse/decommit or a separately named bounded
   memory profile. The 16 MiB experiment reduced Git RSS by about 48 MiB but
   increased fallback, failed the former default ownership floor, and did not
   help SQLite, so the 64 MiB default remains unchanged. Compare any further
   change across system malloc, jemalloc, mimalloc, FragmentX default and
   policy modes, with allocation fallback and output correctness recorded.
2. Resolve allocator coverage on macOS. The native SQLite profile shows that
   `malloc_zone_malloc` traffic bypasses the current malloc interposer. The
   runner now enforces an explicit floor on allocations served by FragmentX,
   but that is only a sanity check. Add and validate complete zone API ownership support, or
   formally exclude zone-API applications from the supported use cases.
3. Run the saved SQLite and Git workloads on native Linux x86_64 with
   `perf`/hardware counters. The available Linux environment is an arm64
   Docker container on Apple Silicon and cannot provide that evidence.
4. After full-path profiles and ownership/coverage validation, decide whether
   to implement a measured runtime optimization or narrow the supported use
   cases. Preserve the current Linux SQLite/Git results and macOS coverage
   audit unchanged as baselines.

## Release decision rule

Do not label a build production-ready while any required platform lacks native
validation, installed artifacts depend on the build tree, allocator ownership
is ambiguous, or the benchmark harness cannot prove which allocator served
each process. Set explicit supported workloads and acceptable overhead after
the baseline experiments. If FragmentX only demonstrates safety and not a
performance or memory advantage, release it as an experimental allocator and
describe that scope accurately.
