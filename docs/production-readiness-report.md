# FragmentX production-readiness report

**Assessment date:** 2026-12-08
**Branch:** `fragmentx-0.11`  
**Decision:** Not production-ready. Runtime integration and installation work on the tested targets, but FragmentX still has substantial measured RSS overhead, incomplete API interception for some applications, and no native Linux hardware validation. The post-cache same-session SQLite default timing is compatible with system malloc, while Git latency is inconclusive; these results do not show a general performance advantage.

## Gates completed in this pass

- Pushed this branch to GitHub without a co-author trailer. The hosted CI run for commit [`7d31f57e`](https://github.com/Mohi1038/fragmentx/actions/runs/48583312792) completed successfully on 2026-12-10: all nine jobs passed. Ubuntu 26.04 Debug and Release each passed 75/75; Ubuntu ASan+UBSan Debug and Release and Ubuntu TSan each passed 72/72. macOS 26 arm64 Debug and Release each passed 74/74; macOS ASan+UBSan Debug and Release each passed 72/72. The unsanitized jobs include allocator integration and install relocation; sanitizer jobs exercise the core suite. Ubuntu used GNU 15.2.0; macOS used AppleClang 21.0.0.21000101. This verifies hosted Linux/macOS build and test coverage for this commit, but is not Linux hardware profiling or native Linux application-performance evidence.

- Rebuilt the committed `d5d3032c86c94a8bc04cd55ab952526b75b3309a` source tree in a fresh native macOS Release directory with AppleClang 21.0.0 (`clang-2100.1.1.101`) and CMake 4.4.5. The build completed and CTest passed **74/74**, including native allocator integration and moved-prefix install relocation. Environment: macOS 26.5 (build 25F71), Darwin 25.5.0, arm64 Apple M4 (`Mac16,12`, 10 CPUs). Exact configure command: `cmake -S . -B build_prod_final_macos -DCMAKE_BUILD_TYPE=Release -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=OFF -DFRAGMENTX_BUILD_EXAMPLES=OFF -DFRAGMENTX_ENABLE_ASAN=OFF -DFRAGMENTX_ENABLE_TSAN=OFF`; then `cmake --build build_prod_final_macos --parallel 6` and `ctest --test-dir build_prod_final_macos --output-on-failure`. This is a fresh local validation of the current commit; it does not change the Linux evidence gap or the release decision. The build emitted conversion warnings in workload analysis and a GoogleTest `char8_t` warning.

- Added FragmentX default and policy backends to `run_external_workload.py`. The allocator is now preloaded into the application child only; the Python measurement worker is not under test. A FragmentX run is rejected unless its runtime summary proves allocations reached FragmentX, and policy runs must report policy-routed allocations.
- Strengthened the external runner to require a user-declared minimum of allocations actually served by FragmentX; system-fallback allocations are excluded. The native macOS SQLite run was rejected at 151 FragmentX-owned allocations against a 1,000-allocation floor. This is a lower-bound sanity check; full entry-point coverage still requires an application/platform audit.
- Added metadata for source revision/dirty state, runner and library hashes, application/input hashes, kernel/architecture/libc, CPU count, allocator path, compiler banner/version, build type, and flags where CMake exposes them.
- Added `make_site_policy.py`, a reproducibility helper that assigns the most frequent stable trace sites to an arena. It is explicitly a diagnostic routing policy, not an optimizer or performance claim.
- Added an installed-package consumer test. It installs to a temporary prefix, moves the prefix, builds an external CMake consumer, hides the build-tree allocator library, and verifies that the relocated CLI finds the installed library.
- Expanded CI to build Debug and Release on Linux and macOS, with ASan/UBSan runs and a separate Linux TSan job. These workflow changes are committed but have not yet run on GitHub-hosted runners.
- Profiled the native macOS Release allocator microbenchmark and removed repeated dynamic-loader symbol lookup from the common site-hash path by adding a bounded thread-local address-to-hash cache. The exact ASLR-stable hash value and collision behavior are unchanged; this only caches exact return-address matches.
- Added allocator summary counters for active mapped arena capacity and bump-cursor high-water, plus a Linux `/proc` process-memory sampler. The summary labels capacity and cursor as distinct from RSS and live bytes.
- Sampled the fixed Git pack workload's `smaps` under system malloc and FragmentX. The largest FragmentX anonymous mapping is 96 MiB, of which 64 MiB was resident at the sampled peak; runtime cursor accounting also reports 64 MiB. This explains most of this run's RSS difference and directs the next experiment toward arena high-water retention.

## Profile-guided site-hash fast path (experimental)

The pre-change `/usr/bin/sample` profile of the single-threaded 256-byte allocator microbenchmark placed most allocator samples under `site_hash_from_address()` and `dladdr()` / dyld symbol lookup. After the cache, `dladdr()` no longer appears in the sampled hot path; samples shift to `do_allocate`, metadata insertion/removal and allocator bookkeeping. `sample` is statistical call-stack evidence, not hardware-counter attribution.

Five paired fresh-process Release measurements of that one microbenchmark on macOS 26.5 arm64 produced a FragmentX median of **1,077.6 ns/op before** and **28.9 ns/op after**. The five after values were 28.2, 28.2, 32.3, 29.6 and 28.9 ns/op. The geometric mean paired reduction was **36.7× (95% Student-t interval 34.2–39.2× over log ratios)**. In a same-build five-repetition run, system malloc measured 16.6 ns/op median and FragmentX 28.2 ns/op median. The before source was commit `9b5d69d9`; the after source is commit `e1bf7026`. These are allocator microbenchmark results, not external-workload results, and do not establish production readiness or a general speedup. The profile invocation itself perturbs timing, so the unprofiled benchmark numbers are reported separately. Exact JSON files, both call-stack samples, and commands are in [`sitehash-cache-macos-arm64/`](../benchmarks/results/production-readiness/sitehash-cache-macos-arm64/).

The large microbenchmark delta is consistent with removing repeated `dladdr()` work, but independent verification is still needed on Linux, multi-callsite workloads, policy routing, interposition, and real applications. A small direct-mapped cache collision only causes recomputation; null addresses are never cached. Thread-local storage bounds cache memory per participating thread.

The installed package relocation test passed locally on macOS arm64 and Ubuntu 24.04 arm64. After the recent runtime-statistics changes, Debug and Release CTest passed **74/74 on macOS** and **75/75 on Ubuntu arm64 in Docker**. macOS and Linux arm64 ASan+UBSan and TSan each passed **72/72 core tests**; replacement interposition and install-relocation tests are excluded there because sanitizer runtimes also interpose allocation symbols. The Linux result is a container on an Apple Silicon host, not native Linux hardware.

## Application comparison results

The latest ownership-gated repeat performed five independent fresh-process repetitions per backend, rotating backend order. It used one SQLite SQL input and one fixed Git object-ID list across all allocators. Each process wrote raw JSON; paired analysis reports Student-t 95% intervals over log ratios. Initial runs and intermediate attempt-count-gated runs remain preserved separately; only the ownership-gated run is used in the table below. These are two workload results, not a general allocator ranking.

| Workload/backend | Median wall time | Paired wall-time ratio vs system malloc (95% CI) | Median peak RSS | Paired RSS ratio vs system malloc (95% CI) |
|---|---:|---:|---:|---:|
| SQLite / system malloc | 26.0 ms | 1.00 | 17.09 MiB | 1.00 |
| SQLite / jemalloc 5.3.0 | 28.4 ms | 1.09 (1.05–1.13) | 19.89 MiB | 1.16 (1.16–1.17) |
| SQLite / mimalloc 2.1.2 | 27.5 ms | 1.08 (1.03–1.14) | 17.09 MiB | 1.00 (1.00–1.00) |
| SQLite / FragmentX default | 97.0 ms | 3.67 (3.44–3.92) | 23.08 MiB | 1.35 (1.35–1.35) |
| SQLite / FragmentX top-site policy | 97.5 ms | 3.90 (3.24–4.69) | 25.08 MiB | 1.47 (1.47–1.47) |
| Git `pack-objects --threads=1` / system malloc | 1013.3 ms | 1.00 | 40.60 MiB | 1.00 |
| Git / jemalloc 5.3.0 | 1008.0 ms | 0.97 (0.89–1.05) | 64.45 MiB | 1.59 (1.54–1.63) |
| Git / mimalloc 2.1.2 | 1000.0 ms | 0.96 (0.88–1.06) | 51.26 MiB | 1.26 (1.26–1.27) |
| Git / FragmentX default | 1173.5 ms | 1.13 (1.04–1.22) | 112.79 MiB | 2.78 (2.77–2.78) |
| Git / FragmentX top-site policy | 1117.7 ms | 1.07 (0.97–1.18) | 108.09 MiB | 2.66 (2.66–2.67) |

Ratios and intervals are calculated from paired per-repetition values; tiny interval widths for some RSS rows reflect the coarse but repeatable `getrusage` peak-RSS measurement in this container. They do not imply native-machine precision.

### Repeated container comparison after the site-hash cache

To check whether the allocator microbenchmark reduction transfers to application runs, both workloads were repeated with the cached source against all four comparison allocators in the same session. These are Ubuntu 24.04 arm64 Docker Desktop measurements on Apple Silicon, not native Linux hardware. The new session was much slower across all allocator/workload combinations than the earlier one (for example, system SQLite 58.6 ms vs 26.0 ms; system Git 2735.6 ms vs 1013.3 ms). Treat the paired within-session ratios below as the valid comparisons; cross-session times are not evidence of the cache's causal application impact.

| Workload/backend | Median wall time | Paired ratio vs system (95% CI) | Median peak RSS | RSS ratio |
|---|---:|---:|---:|---:|
| SQLite / system | 58.6 ms | 1.00 | 17.1 MiB | 1.00 |
| SQLite / FragmentX default | 63.3 ms | 1.03 (0.88–1.19) | 23.0 MiB | 1.35 |
| SQLite / FragmentX policy | 69.9 ms | 1.23 (1.02–1.49) | 25.1 MiB | 1.47 |
| Git / system | 2735.6 ms | 1.00 | 40.6 MiB | 1.00 |
| Git / FragmentX default | 2576.0 ms | 0.96 (0.52–1.79) | 112.8 MiB | 2.78 |
| Git / FragmentX policy | 2777.8 ms | 0.97 (0.52–1.84) | 108.1 MiB | 2.66 |

The SQLite default interval includes parity; policy mode is slower in this run. Git intervals are too wide to identify a runtime winner. FragmentX RSS remains substantially higher on both workloads. SQLite outputs/database hashes and Git pack outputs matched across repetitions. Git default still falls back on 67.9% of allocation attempts; policy falls back on 36.6%. Raw records and reproduction details are in [`sqlite-sitehash-cache-ubuntu24-arm64/`](../benchmarks/results/production-readiness/sqlite-sitehash-cache-ubuntu24-arm64/) and [`git-pack-sitehash-cache-ubuntu24-arm64/`](../benchmarks/results/production-readiness/git-pack-sitehash-cache-ubuntu24-arm64/).

### Git RSS mapping breakdown

A separate `/proc` sampler then measured one clean-source Git run under each backend and saved `smaps` at the highest observed RSS. The sampled system peak was 41,700 KiB; FragmentX was 114,728 KiB, a 73,028 KiB (71.32 MiB) difference. FragmentX had one 96 MiB anonymous region mapping, with 64 MiB resident at the sampled peak. The runtime summary independently reports 96 MiB active region capacity and a 64 MiB aggregate bump cursor. The default configuration creates 64 MiB and 32 MiB regions; the 64 MiB resident portion accounts for about 90% of the sampled RSS gap. This is direct evidence that the general arena reached its 64 MiB bump high-water and retained those pages. The sampler can miss transient peaks, and the kernel merged the adjacent regions in `smaps`, so the precise resident page-to-arena attribution is not individually observable.

FragmentX reported 2,385,311 live requested bytes, 2,386,651 live reserved bytes, and 1,048,640 metadata bytes at process exit. The 64 MiB bump cursor does not decrease when objects are freed. This explains why exit-time live bytes and metadata do not account for RSS, but it does not prove that all bump-cursor bytes contain reusable or live data. Reducing the region size without measuring fallback and latency could trade retained memory for more system allocations; no size change is made from this single profile. Raw JSON and full `smaps` snapshots plus the sampler are in [`git-rss-breakdown-ubuntu24-arm64/`](../benchmarks/results/production-readiness/git-rss-breakdown-ubuntu24-arm64/) and [`sample_process_memory.py`](../benchmarks/sample_process_memory.py).

### Controlled 16 MiB region-size experiment

To test whether arena capacity caused the Git RSS gap, a Release build changed only the default `Config::region_size` from 64 MiB to 16 MiB. It was compared in the same Ubuntu 24.04 arm64 Docker Desktop environment, against a clean 64 MiB build from the same source revision, with five fresh processes per backend and identical fixed inputs. The experiment also retained output validation and measured FragmentX-owned allocation counts. The candidate patch and full raw data are in [`git-pack-region16-experiment/`](../benchmarks/results/production-readiness/git-pack-region16-experiment/) and [`sqlite-region16-experiment/`](../benchmarks/results/production-readiness/sqlite-region16-experiment/); contemporaneous clean controls are in the corresponding `*-region64-current/` directories.

On Git, the 16 MiB candidate reduced median peak RSS from 112.8 to 64.7 MiB in default mode and from 108.1 to 60.0 MiB in policy mode. Paired latency ratios were 1.009 (95% CI 0.987–1.031) and 0.996 (0.963–1.030), respectively: no clear latency change in five pairs. The memory reduction came with lower allocator coverage: default-owned allocations fell from 25,858/80,488 (32.1%) to 23,426/80,489 (29.1%), and policy-owned allocations from 51,069/80,490 (63.5%) to 48,600/80,490 (60.4%). The default candidate failed the original 25,000-owned-allocation floor; that rejection is preserved separately. A complete five-run dataset used an explicitly reduced 20,000 floor, so its coverage is not equivalent to the 64 MiB run. Both modes still had higher RSS than system malloc (40.6 MiB).

SQLite showed no RSS benefit: default remained at 22.9 MiB and policy was 24.9–25.0 MiB. Its roughly 13.7 MiB bump cursor did not exhaust the 64 MiB region. The candidate's paired latency ratios were 1.142 (0.987–1.321) default and 1.193 (1.134–1.254) policy, but system timing shifted about 12% between sequential run groups, confounding causal interpretation. The 16 MiB policy Git run still had 152 MiB active region capacity because explicit policy arena sizes dominate that total.

This experiment supports the conclusion that reducing the default region size can reduce Git RSS for this specific workload, but does not establish a production fix: it reduces FragmentX ownership coverage, does not close the RSS gap to system malloc, and does not help SQLite. No runtime default was changed. Safe region reuse/decommit or a separately exposed bounded-memory mode needs further cross-workload correctness and performance validation.

### Correctness and routing evidence

- SQLite was 3.45.1 on Ubuntu 24.04 arm64, glibc 2.39. All backends produced identical stdout and final database size/hash within every repetition.
- The SQLite top-site policy was generated from the committed stable-hash capture. FragmentX reported 24,780 policy-routed allocations out of 24,820 runtime allocations and zero arena-exhaustion fallbacks. This proves the policy reached the runtime; its higher latency and RSS show that routing success is not optimization success.
- The ownership-gated repeats declared minimums of 20,000 SQLite allocations and 25,000 Git allocations served by FragmentX. SQLite served 24,820 allocations per process with zero system fallbacks. Git default served 25,858 of 80,488 attempted allocations and fell back 54,630 times (67.9%); Git policy served 51,069 of 80,489 and fell back 29,420 times (36.6%). Both met the declared floors. The floor does not prove every allocator API was intercepted.
- Shutdown summaries reported 8.64% internal slack and about 3.0 MiB metadata for SQLite; Git reported 0.06% slack and about 1.0 MiB metadata. These allocator counters are reported at process exit, not peak memory. Git's FragmentX RSS exceeded system malloc by about 71 MiB in the memory sample; the separately measured 64 MiB resident arena high-water explains most of the gap.
- Git was 2.43.0, packing 18,737 fixed object IDs from source revision `18600085238b9dbb53642f5f9cf097975d14c7ed`, with one pack thread. All backends produced identical 8,044,018-byte packs across repetitions, and each pack passed `git index-pack` validation.
- Git's manually generated top-site policy routed 24,290 of 80,488 reported FragmentX allocations; 29,420 allocations used the system fallback. The policy was partial and is not suitable as evidence of a workload-optimized policy.
- A separate four-thread Git run produced valid packs whose sizes/hashes varied across allocator runs. It is retained as a methodology finding, not used for the main paired timing comparison. Single-thread pack generation was chosen to eliminate compression-output variation.

### Launcher handshake and native macOS application check

A native macOS test with Homebrew Python 3.14.2 exposed a launcher bug: during Python startup, a secondary runtime initialization inherited `FRAGMENTX_RUNTIME_STATUS_FD` and emitted another ready byte. The CLI had already closed the one-use pipe reader, so that status write raised `SIGPIPE` and `fragmentx run` returned 141. The runtime now marks the initial handshake descriptor close-on-exec and removes its descriptor number from the environment after the ready message. Policy completion uses a private temporary status file with process-ID-tagged records, so applications may close inherited file descriptors without hiding their final routing result; the CLI only accepts a result from the launched target PID. A native allocator integration fixture now forks and execs itself to verify that descendants neither inherit the handshake marker nor fail during startup.

After the fix, this native macOS arm64 workload completed successfully under `fragmentx run --summary`: Homebrew Python 3.14.2 serialized and parsed 50,000 generated records, verified the last record, and printed `records=50000 bytes=7630726`. The runtime summary counted 3,316 FragmentX allocation calls and zero fallback allocations. It also reported a 60,420,352-byte bump cursor and 552,213 live requested bytes; these are allocator counters, not RSS, and no system-allocator timing or RSS comparison was performed. A second Python run under a test policy also exited successfully and delivered policy confirmation through the new status file; its summary showed only 8 policy-routed allocations and 3,301 fallback allocations, so policy coverage was low. These are functional checks for the tested command/build, not a general Python support claim or performance result.

### Operational and ABI hardening follow-up

Added [`operations.md`](operations.md) with isolated-run guidance, how to interpret the runtime handshake and summary, rollback instructions, failure recovery, and privacy handling for traces and policies. The guide explicitly warns that `doctor` does not validate target coverage, and that ordinary direct invocation is the rollback path. Relative documentation links in the guide and its entry points were checked.

Extended the allocator smoke fixture to fork and exec itself, then close all descriptors above stderr in the target before exit. This verifies descendant initialization and policy completion even when the target discards the handshake pipe descriptor. Linux ownership cases also verify `reallocarray` multiplication-overflow preservation and foreign libc pointer usable-size, failed/successful realloc, and free forwarding. These are targeted behaviors, not proof of compatibility with every libc or extension. After the final handshake and fixture changes, macOS arm64 Debug and Release each passed 74/74; macOS ASan+UBSan and TSan each passed 72/72 core tests. Ubuntu 24.04 arm64 Docker Debug and Release each passed 75/75, and ASan+UBSan and TSan each passed 72/72 core tests. The unsanitized suites include native allocator interposition, Git integration (Linux), and install relocation; sanitizer suites omit replacement tests because sanitizer runtimes also interpose allocation symbols. These results remain host/container validation, not native Linux hardware evidence.

### Optimizer finding

Running the existing optimizer on the captured SQLite trace evaluated four candidates. Every candidate failed configured constraints. Replay measured approximately 172–184 ns per operation versus a 50 ns system baseline; metadata overhead exceeded the configured limit. No optimizer-generated policy was available to benchmark. The application policy above is a diagnostic assignment generated from the trace's hottest site, not a candidate selected by FragmentX's empirical optimizer.

Trace capture and runtime execution also reported different counts: SQLite capture parsed 25,210 allocations while the runtime counted 24,820 attempts; Git capture parsed 84,919 while runtime counted 80,488–80,489 attempts. The same programs and workload inputs were used. Differences may reflect allocator-dependent application paths or interposition coverage; this requires investigation before captured workload policy fidelity can be considered exact.

## Environment and raw evidence

Measurements ran in Ubuntu 24.04 arm64 Docker Desktop (`Linux 6.10.14-linuxkit-aarch64`, glibc 2.39) hosted on an Apple M4. The container did not expose a CPU model. SQLite was package `3.45.1-1ubuntu2.12`; Git was `2.43.0-1ubuntu7.5`; jemalloc was `5.3.0-2build1`; mimalloc was `2.1.2+ds-2`. FragmentX used Release, GCC 13.3.0, C++20, `-O3 -DNDEBUG`. Do not present these measurements as native Linux hardware results.

The clean source revisions and runner hashes are recorded separately in each raw `metadata.json`. The current ownership-gated runs are under [`sqlite-ubuntu24-arm64-owned-gated/`](../benchmarks/results/production-readiness/sqlite-ubuntu24-arm64-owned-gated/) and [`git-pack-ubuntu24-arm64-owned-gated/`](../benchmarks/results/production-readiness/git-pack-ubuntu24-arm64-owned-gated/). Initial runs and the superseded attempt-count-gated records are also preserved. Raw per-process records, paired analysis, policies, traces and fixed inputs are saved under [`benchmarks/results/production-readiness/`](../benchmarks/results/production-readiness/). Inputs include:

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
  --repetitions 5 --minimum-fragmentx-owned-allocations 20000 \
  --allocator-library jemalloc=/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/lib/aarch64-linux-gnu/libmimalloc.so.2 \
  --allocator-library fragmentx=/path/to/libfragmentx_malloc.so \
  --fragmentx-policy benchmarks/results/production-readiness/inputs/sqlite-ubuntu24-arm64-policy.json
python3 benchmarks/analyze_external_workload.py /tmp/fragmentx-sqlite-results
```

Reproduce Git from the committed object list with `--git-threads 1` and the corresponding committed policy. Set the workload-specific floor to `--minimum-fragmentx-owned-allocations 25000`; the default runtime owns 25,858 of 80,488 attempts while the rest use system fallback. The raw metadata has exact executable, input, allocator and policy hashes and commands.

## Production decision and remaining gates

The current measurements are a **no-go for recommending FragmentX as a general production allocator**. SQLite shows a large statistically convincing runtime regression and higher RSS. Git default is 13% slower with a paired interval above parity; the policy run's interval includes parity, but both modes have 2.7–2.8× system RSS and high system-fallback shares. The manually routed policy did not remove those costs. More representative native workloads and profiled root-cause analysis are required before any mitigation is chosen.

### Native macOS interposition audit

A five-run comparison with Homebrew SQLite 3.51.2 on native macOS arm64 produced identical database and stdout hashes. The measured medians were 42.27 ms / 8.69 MiB RSS for system malloc and 49.45 ms / 10.14 MiB for the FragmentX preload (latency ratio 1.08, 95% CI 0.72–1.62). These values are **not valid evidence of FragmentX versus system allocator performance**: the larger 400,000-row profile showed `sqlite3MemMalloc` calling `malloc_zone_malloc` / `_malloc_zone_malloc_instrumented_or_legacy` directly, bypassing FragmentX's ordinary `malloc` interposition. FragmentX reported just 151 allocations for that workload, which is not representative of SQLite's allocation activity. The ownership-aware runner subtracts system-fallback allocations and rejects this sample at a floor of 1,000. Passing a floor still does not prove complete API coverage. The raw comparison and profile are retained under [`sqlite-macos-arm64/`](../benchmarks/results/production-readiness/sqlite-macos-arm64/), explicitly as a harness/platform compatibility finding, not as a benchmark result.

The system profile and FragmentX profile include full `sample` call trees. The container did not have `perf`, and `perf_event_paranoid=2`; this host only has Command Line Tools, not full Xcode/Instruments. The macOS `sample` output is useful for identifying the allocator-zone bypass, but it is not hardware-counter evidence or a complete latency attribution. Avoid extending the preload benchmark to applications that use allocator-specific APIs until the backend supports those entry points or the application's allocator is configurable.

1. Reproduce the site-hash cache result on native Linux x86_64 and arm64 and benchmark multi-callsite, policy-routed and external workloads on both OS families. Separate metadata allocation, arena growth/fallback, `malloc_usable_size` queries, cache behavior and allocator startup; use `perf`/hardware counters where permissions allow and retain call stacks.
2. Investigate the SQLite 3 MiB and Git 1 MiB reported metadata counters, plus the Git RSS gap of about 72 MiB over system malloc. Measure committed/mapped pages, not only live allocation counters or reported allocator capacity. Do not optimize until profiles identify causes.
3. Verify trace/runtime event-count differences on SQLite and Git and check site-key parity between capture and replacement paths.
4. Complete the macOS coverage audit. The runner now requires a workload-specific floor of allocations served by FragmentX, but SQLite on macOS uses allocator-zone APIs that the current replacement does not intercept. Either support those APIs with ownership-safe semantics and tests, or exclude such applications from the supported workload contract. Do not treat a passing floor as proof of full coverage.
5. Add native Linux x86_64 Release and sanitizer runs; container arm64 validation is not a substitute. Run the changed CI workflow on hosted Linux/macOS runners. Linux arm64 ASan+UBSan and TSan core runs now pass in the Ubuntu container; native Linux CI coverage remains pending.
6. Expand actual workloads (including multi-threaded Git and at least one long-running application), memory-pressure/failure behavior, third-party allocator coexistence, and shutdown/child-process behavior.
7. Establish acceptable latency/RSS budgets for named workloads. If FragmentX remains materially slower or more memory-hungry without a measurable compensating benefit, do not call it production-ready; release it as experimental with a narrow support statement.
8. Review allocator ABI coverage and version support, policy invalidation/compatibility, security implications of `LD_PRELOAD`/`DYLD_INSERT_LIBRARIES`, package manager integration, license notices and SBOM before tagging.
