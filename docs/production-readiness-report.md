# FragmentX production-readiness report

**Assessment date:** 2026-12-05  
**Branch:** `fragmentx-0.11`  
**Decision:** Not production-ready. Runtime integration and installation work on the tested targets, but current application measurements show substantial FragmentX memory overhead and a large SQLite latency regression. More native-platform validation and profiling are required before recommending it for production workloads.

## Gates completed in this pass

- Added FragmentX default and policy backends to `run_external_workload.py`. The allocator is now preloaded into the application child only; the Python measurement worker is not under test. A FragmentX run is rejected unless its runtime summary proves allocations reached FragmentX, and policy runs must report policy-routed allocations.
- Strengthened the external runner to require a user-declared minimum FragmentX allocation count for every FragmentX comparison. The native macOS SQLite run was rejected at 151 allocations against a 1,000-allocation floor. This is a lower-bound sanity check; full entry-point coverage still requires an application/platform audit.
- Added metadata for source revision/dirty state, runner and library hashes, application/input hashes, kernel/architecture/libc, CPU count, allocator path, compiler banner/version, build type, and flags where CMake exposes them.
- Added `make_site_policy.py`, a reproducibility helper that assigns the most frequent stable trace sites to an arena. It is explicitly a diagnostic routing policy, not an optimizer or performance claim.
- Added an installed-package consumer test. It installs to a temporary prefix, moves the prefix, builds an external CMake consumer, hides the build-tree allocator library, and verifies that the relocated CLI finds the installed library.
- Expanded CI to build Debug and Release on Linux and macOS, with ASan/UBSan runs and a separate Linux TSan job. These workflow changes are committed but have not yet run on GitHub-hosted runners.

The installed package relocation test passed locally on macOS arm64 and Ubuntu 24.04 arm64. Current Debug and Release CTest passed **73/73 on macOS** and **74/74 on Ubuntu arm64 in Docker**. macOS and Linux arm64 ASan+UBSan and TSan each passed **71/71 core tests**; replacement interposition and install-relocation tests are excluded there because sanitizer runtimes also interpose allocation symbols. The Linux result is a container on an Apple Silicon host, not native Linux hardware.

## Application comparison results

The latest coverage-gated repeat performed five independent fresh-process repetitions per backend, rotating backend order. It used one SQLite SQL input and one fixed Git object-ID list across all allocators. Each process wrote raw JSON; paired analysis reports Student-t 95% intervals over log ratios. The initial pre-gate runs remain preserved in the sibling result directories. These are two workload results, not a general allocator ranking.

| Workload/backend | Median wall time | Paired wall-time ratio vs system malloc (95% CI) | Median peak RSS | Paired RSS ratio vs system malloc (95% CI) |
|---|---:|---:|---:|---:|
| SQLite / system malloc | 36.5 ms | 1.00 | 17.09 MiB | 1.00 |
| SQLite / jemalloc 5.3.0 | 50.2 ms | 1.18 (0.86–1.62) | 19.88 MiB | 1.16 (1.16–1.17) |
| SQLite / mimalloc 2.1.2 | 45.2 ms | 1.12 (0.94–1.32) | 17.09 MiB | 1.00 (1.00–1.00) |
| SQLite / FragmentX default | 159.5 ms | 3.88 (3.17–4.76) | 23.08 MiB | 1.35 (1.35–1.35) |
| SQLite / FragmentX top-site policy | 143.7 ms | 3.68 (2.79–4.84) | 25.13 MiB | 1.47 (1.47–1.47) |
| Git `pack-objects --threads=1` / system malloc | 1761.9 ms | 1.00 | 40.60 MiB | 1.00 |
| Git / jemalloc 5.3.0 | 1816.4 ms | 1.06 (0.96–1.18) | 64.34 MiB | 1.58 (1.53–1.63) |
| Git / mimalloc 2.1.2 | 1850.1 ms | 1.14 (0.77–1.68) | 50.42 MiB | 1.24 (1.24–1.24) |
| Git / FragmentX default | 2022.7 ms | 1.34 (0.95–1.88) | 112.79 MiB | 2.78 (2.77–2.78) |
| Git / FragmentX top-site policy | 1941.5 ms | 1.27 (0.97–1.67) | 108.09 MiB | 2.66 (2.66–2.67) |

Ratios and intervals are calculated from paired per-repetition values; tiny interval widths for some RSS rows reflect the coarse but repeatable `getrusage` peak-RSS measurement in this container. They do not imply native-machine precision.

### Correctness and routing evidence

- SQLite was 3.45.1 on Ubuntu 24.04 arm64, glibc 2.39. All backends produced identical stdout and final database size/hash within every repetition.
- The SQLite top-site policy was generated from the committed stable-hash capture. FragmentX reported 24,780 policy-routed allocations out of 24,820 runtime allocations and zero arena-exhaustion fallbacks. This proves the policy reached the runtime; its higher latency and RSS show that routing success is not optimization success.
- The coverage-gated repeats declared lower bounds of 20,000 SQLite allocations and 50,000 Git allocations. Every Linux FragmentX process reported 24,820 SQLite allocations or 80,488–80,489 Git allocations and cleared its floor. These thresholds detect grossly incomplete interposition but do not prove all allocation APIs were intercepted.
- Git was 2.43.0, packing 18,737 fixed object IDs from source revision `18600085238b9dbb53642f5f9cf097975d14c7ed`, with one pack thread. All backends produced identical 8,044,018-byte packs across repetitions, and each pack passed `git index-pack` validation.
- Git's manually generated top-site policy routed 24,290 of 80,488 reported FragmentX allocations; 29,420 allocations used the system fallback. The policy was partial and is not suitable as evidence of a workload-optimized policy.
- A separate four-thread Git run produced valid packs whose sizes/hashes varied across allocator runs. It is retained as a methodology finding, not used for the main paired timing comparison. Single-thread pack generation was chosen to eliminate compression-output variation.

### Optimizer finding

Running the existing optimizer on the captured SQLite trace evaluated four candidates. Every candidate failed configured constraints. Replay measured approximately 172–184 ns per operation versus a 50 ns system baseline; metadata overhead exceeded the configured limit. No optimizer-generated policy was available to benchmark. The application policy above is a diagnostic assignment generated from the trace's hottest site, not a candidate selected by FragmentX's empirical optimizer.

Trace capture and runtime execution also reported different allocation counts: SQLite capture parsed 25,210 allocations while the replacement runtime counted 24,820; Git capture parsed 84,919 while direct runtime counted 80,489. The same programs and workload inputs were used. Differences may reflect allocator-dependent application paths or interposition coverage; this requires investigation before captured workload policy fidelity can be considered exact.

## Environment and raw evidence

Measurements ran in Ubuntu 24.04 arm64 Docker Desktop (`Linux 6.10.14-linuxkit-aarch64`, glibc 2.39) hosted on an Apple M4. The container did not expose a CPU model. SQLite was package `3.45.1-1ubuntu2.12`; Git was `2.43.0-1ubuntu7.5`; jemalloc was `5.3.0-2build1`; mimalloc was `2.1.2+ds-2`. FragmentX used Release, GCC 13.3.0, C++20, `-O3 -DNDEBUG`. Do not present these measurements as native Linux hardware results.

The clean source revisions and runner hashes are recorded separately in each raw `metadata.json`. The current coverage-gated runs are under [`sqlite-ubuntu24-arm64-coverage-gated/`](../benchmarks/results/production-readiness/sqlite-ubuntu24-arm64-coverage-gated/) and [`git-pack-ubuntu24-arm64-coverage-gated/`](../benchmarks/results/production-readiness/git-pack-ubuntu24-arm64-coverage-gated/); initial pre-gate results remain preserved. Raw per-process records, paired analysis, policies, traces and fixed inputs are saved under [`benchmarks/results/production-readiness/`](../benchmarks/results/production-readiness/). Inputs include:

- [`sqlite-ubuntu24-arm64.fxtrace`](../benchmarks/results/production-readiness/inputs/sqlite-ubuntu24-arm64.fxtrace) and its reproducible top-site policy.
- [`git-pack-ubuntu24-arm64.fxtrace.gz`](../benchmarks/results/production-readiness/inputs/git-pack-ubuntu24-arm64.fxtrace.gz), the exact Git object list, and its site-routing policy.
- The output-consistency checks, raw five-run JSON, metadata, and paired ratio CSV for each workload.

Reproduce the SQLite comparison after building the Release allocator and installing the same Ubuntu packages:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite --executable /usr/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir /tmp/fragmentx-sqlite-results \
  --backends system,jemalloc,mimalloc,fragmentx-default,fragmentx-policy \
  --repetitions 5 --minimum-fragmentx-allocations 20000 \
  --allocator-library jemalloc=/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/lib/aarch64-linux-gnu/libmimalloc.so.2 \
  --allocator-library fragmentx=/path/to/libfragmentx_malloc.so \
  --fragmentx-policy benchmarks/results/production-readiness/inputs/sqlite-ubuntu24-arm64-policy.json
python3 benchmarks/analyze_external_workload.py /tmp/fragmentx-sqlite-results
```

Reproduce Git from the committed object list with `--git-threads 1` and the corresponding committed policy. Set the workload-specific floor to `--minimum-fragmentx-allocations 50000` based on the preserved 80,488-allocation FragmentX baseline. The raw metadata has exact executable, input, allocator and policy hashes and commands.

## Production decision and remaining gates

The current measurements are a **no-go for recommending FragmentX as a general production allocator**. SQLite shows a large statistically convincing runtime regression and higher RSS. Git's timing interval includes parity, but RSS is about 2.7× system malloc. The manually routed policies did not solve these costs. More representative native workloads and profiled root-cause analysis are required before any mitigation is chosen.

### Native macOS interposition audit

A five-run comparison with Homebrew SQLite 3.51.2 on native macOS arm64 produced identical database and stdout hashes. The measured medians were 42.27 ms / 8.69 MiB RSS for system malloc and 49.45 ms / 10.14 MiB for the FragmentX preload (latency ratio 1.08, 95% CI 0.72–1.62). These values are **not valid evidence of FragmentX versus system allocator performance**: the larger 400,000-row profile showed `sqlite3MemMalloc` calling `malloc_zone_malloc` / `_malloc_zone_malloc_instrumented_or_legacy` directly, bypassing FragmentX's ordinary `malloc` interposition. FragmentX reported just 151 allocations for that workload, which is not representative of SQLite's allocation activity. The old “at least one allocation observed” acceptance check was insufficient. The current runner requires an explicit floor and correctly rejects this sample at a floor of 1,000, but passing a floor still does not prove complete API coverage. The raw comparison and profile are retained under [`sqlite-macos-arm64/`](../benchmarks/results/production-readiness/sqlite-macos-arm64/), explicitly as a harness/platform compatibility finding, not as a benchmark result.

The system profile and FragmentX profile include full `sample` call trees. The container did not have `perf`, and `perf_event_paranoid=2`; this host only has Command Line Tools, not full Xcode/Instruments. The macOS `sample` output is useful for identifying the allocator-zone bypass, but it is not hardware-counter evidence or a complete latency attribution. Avoid extending the preload benchmark to applications that use allocator-specific APIs until the backend supports those entry points or the application's allocator is configurable.

1. Profile the complete replacement path on native Linux x86_64 and arm64. Separate metadata allocation, arena growth/fallback, site hashing, `malloc_usable_size` queries, cache behavior and allocator startup. Use `perf`/hardware counters where permissions allow and retain call stacks.
2. Investigate why per-process FragmentX metadata reports roughly 1 MiB at these small workloads and why Git RSS is over 2.5× system. Measure committed/mapped pages, not only reported allocator capacity. Do not optimize until profiles identify causes.
3. Verify trace/runtime event-count differences on SQLite and Git and check site-key parity between capture and replacement paths.
4. Complete the macOS coverage audit. The runner now requires a workload-specific allocation-count floor, but SQLite on macOS uses allocator-zone APIs that the current replacement does not intercept. Either support those APIs with ownership-safe semantics and tests, or exclude such applications from the supported workload contract. Do not treat a passing floor as proof of full coverage.
5. Add native Linux x86_64 Release and sanitizer runs; container arm64 validation is not a substitute. Run the changed CI workflow on hosted Linux/macOS runners. Linux arm64 ASan+UBSan and TSan core runs now pass in the Ubuntu container; native Linux CI coverage remains pending.
6. Expand actual workloads (including multi-threaded Git and at least one long-running application), memory-pressure/failure behavior, third-party allocator coexistence, and shutdown/child-process behavior.
7. Establish acceptable latency/RSS budgets for named workloads. If FragmentX remains materially slower or more memory-hungry without a measurable compensating benefit, do not call it production-ready; release it as experimental with a narrow support statement.
8. Review allocator ABI coverage and version support, policy invalidation/compatibility, security implications of `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES`, package manager integration, license notices and SBOM before tagging.
