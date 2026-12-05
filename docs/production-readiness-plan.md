# FragmentX production-readiness gates

Production readiness is a release decision backed by repeatable evidence. It
does not mean that FragmentX must beat every allocator on every workload. The
supported use cases, performance costs, and failure modes must be measurable
and explicit.

## Current gates

| Gate | State | Evidence / remaining work |
|---|---|---|
| Preserve the 0.10 baseline and isolate 0.11 history | Passed | The 0.10 report and benchmark artifacts remain in history. 0.11 implementation, tests, and report are separate commits on `fragmentx-0.11`. |
| Core correctness on supported host platforms | Partial | macOS arm64 Debug/Release and Linux arm64 Ubuntu-container Debug/Release passed the 0.11 suites. Linux x86_64 and native Linux remain untested. macOS protected targets cannot accept dyld injection. |
| Native replacement API semantics | Partial | C/C++ fixtures cover malloc/free/calloc/realloc/alignment/overflow/cross-thread free; real Git and SQLite workloads use FragmentX. Need stress around allocation failure, huge allocations, foreign allocator pointers, early loader activity, shutdown and long-running processes on each supported libc. |
| Sanitizer and concurrency safety | Partial | macOS ASan+UBSan and TSan core suites passed; replacement is intentionally not tested under sanitizer preload because both runtimes interpose malloc. Linux ASan/TSan runs and long-duration race stress remain. |
| Installable, relocatable package | Not validated | Test `cmake --install` under a non-default prefix; move the install tree; run the installed CLI and preload library; build an external CMake consumer against exported targets. Validate upgrades/uninstall behavior. |
| Reproducible actual-application allocator comparison | In progress | External workload runner now supports FragmentX default and policy modes and requires runtime/policy counters. Run five or more paired fresh processes against system malloc, jemalloc, and mimalloc on identical SQLite and Git inputs; retain raw JSON and report paired intervals. |
| Performance and memory acceptance criteria | Not set | First gather distributions. Set per-workload budgets for latency, throughput, RSS, metadata and failure rates before considering default use. Do not claim a general speedup. |
| Platform and application support contract | Partial | Narrow 0.11 scope to tested ELF Linux and non-protected macOS targets. Decide whether Windows remains unsupported in 1.0 or receives a dedicated backend and native tests. |
| Release automation and artifacts | Not ready | CI currently emphasizes Debug and sanitizers. Add Release, install-consumer, supported-platform ABI checks, tagged artifact hashes, SBOM/license data, and release-note generation. |
| User-facing operations and failure recovery | Not ready | Document policy generation/compatibility, disabling FragmentX, diagnosis, crash collection, process-lifetime memory retention, rollback and supported executable constraints. |

## Ordered work plan

1. Finish validating the new external runner and run paired SQLite and Git
   workloads under system malloc, jemalloc, mimalloc, FragmentX default, and
   FragmentX policy mode. Use the same binary/input, at least five fresh
   processes per backend, alternating order, and preserve every raw process
   result plus environment metadata. Repeat native on Linux x86_64 and macOS
   where the target permits interposition; do not treat container data as
   native-machine evidence.
2. Add installation and relocation tests. Install to a temporary prefix,
   move it, verify CLI library discovery, and compile/run an external consumer.
   The install test must work without referring to the source or build tree.
3. Expand ABI and ownership testing. Cover malloc-family aliases, foreign
   system pointers, realloc failure preservation, calloc/reallocarray
   overflow, aligned APIs, page allocations, allocation failure, early
   constructors, multithreaded process exit, and dynamic-library unload
   constraints. Clearly reject allocator combinations that cannot maintain
   pointer provenance.
4. Run Linux ASan, UBSan, and TSan core suites; run unsanitized replacement
   integration separately. Add repeated stress for policy swaps, thread
   churn, cross-thread frees, large allocations, and memory pressure.
5. Define the initial supported production matrix. At minimum, obtain native
   Linux x86_64 and arm64 results and a native macOS result. Either implement
   Windows replacement with an OS-appropriate backend or state explicitly
   that 1.0 supports Linux/macOS only.
6. Publish performance evidence with absolute values, paired ratios, 95%
   intervals, raw JSON, application/library hashes, compiler flags, kernel,
   CPU model, allocator versions, and exact commands. Report regressions and
   workloads where FragmentX is a poor fit. Performance results are a go/no-go
   criterion for specific recommended configurations, not a universal claim.
7. Finish CI/release packaging: Debug/Release, sanitizers, CTest, install
   consumer, ABI/export inspection, reproducible artifact naming and hashes,
   license notices and SBOM. Tag only after the supported matrix is green.

## Immediate next experiment

Use `benchmarks/run_external_workload.py` with `fragmentx-default` and
`fragmentx-policy` alongside the system, jemalloc, and mimalloc backends. The
runner now records target process wall time, CPU time, peak RSS, output hashes,
FragmentX allocation counters and the policy-routed allocation count. A test
policy can verify routing but cannot establish an optimization benefit; use a
policy produced from the same application workload for the measured policy
comparison and retain its source trace and policy file.

## Release decision rule

Do not label a build production-ready while any required platform lacks native
validation, installed artifacts depend on the build tree, allocator ownership
is ambiguous, or the benchmark harness cannot prove which allocator served
each process. Set explicit supported workloads and acceptable overhead after
the baseline experiments. If FragmentX only demonstrates safety and not a
performance or memory advantage, release it as an experimental allocator and
describe that scope accurately.
