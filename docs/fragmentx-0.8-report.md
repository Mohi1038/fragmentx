# FragmentX 0.8 — Allocator Overhead and Runtime Efficiency

## Executive result

FragmentX 0.8 reproduces the 0.7 workload matrices before source changes, then
removes one measured policy-path synchronization cost and fixes the unbounded
lifetime of worker cache objects. The policy allocator now copies an immutable
`shared_ptr` snapshot while the allocator's existing lifecycle read lock
protects replacement. That avoids the platform atomic-`shared_ptr` load lock
seen in the macOS sample profile while preserving snapshot ownership and the
independently thread-safe `AllocationRouter` entry points.

The allocation-policy microbenchmark was faster on this Mac host, with
noticeable baseline variability. Across five independent Release processes,
the median time for one short/long lifetime workload iteration fell from
10.21 us to 9.02 us. The matched-process geometric after/before ratio is
0.842 (approximate 95% interval [0.741, 0.957]); the baseline range was
9.68–12.15 us, so this isolated result is suggestive rather than a stable
estimate of the size of the gain. The workload iteration allocates and frees
120 objects; it is not a single API call.

End-to-end evidence is less uniform. At eight threads, Linux-container policy
throughput rose in six of seven scenarios, with paired intervals separated
from 1 in five scenarios. The thread-lifecycle policy case regressed. Native
macOS policy throughput did not show a statistically separated change in any
scenario. Default FragmentX is mostly unchanged on macOS, while Linux results
are noisier and show scenario-specific gains and losses. FragmentX remains
slower than the system allocator in several important workloads, and policy
FragmentX remains markedly slower on native macOS. These changes do not
establish a general advantage over conventional allocators.

Thread-cache objects and their cached blocks are now drained and reclaimed
when their owning threads exit. In the four-generation, 16-worker workload,
the registered cache count after joins changed from 32 to 0. Cache payload
and object bytes are now exposed as measured statistics. A targeted live-cache
test measured one 29,024-byte cache object retaining one 64-byte block before
thread exit, then measured zero cache objects, blocks, and payload bytes after
exit. Draining moves free blocks to their owning arena free lists; it does not
promise that those pages are returned to the operating system.

## Baseline provenance and method

The clean 0.7 checkpoint is commit
`9eb5585914a22231ff5f8a6182917e09d3ad9ec3`. It was reproduced before edits
using its exact Release executables:

- Linux container executable SHA-256:
  `044b589caa85380b6b05a7f6f10507a90b025e93cc13c188d34f1bee2e27ca12`.
- Native macOS executable SHA-256:
  `4f15b0cb809563db5d883ab478a02e1850c711e47d8dfbaf8620836e0a6de6ef`.
- After-change Linux executable SHA-256:
  `031ad043d8cea3ed25545655523d21d4307c8f71e47dadd8043b3e592121fdc5`.
- After-change macOS executable SHA-256:
  `83893b04e4aebc88ec62b1f304c7e098dab3f1e9594b5b0c22e376d0b7568227`.

Each full matrix uses the 0.7 runner, seed 732451, 4,000 operations per
worker, five fresh processes, 1/2/4/8/16 threads, and all seven scenarios:
churn, mixed sizes, lifetimes, cross-thread free, bursty retention, phase
changes, and four-generation thread lifecycle. System, default FragmentX, and
policy FragmentX run in rotated order in the main matrix. Linux also has
separate system-only glibc, jemalloc, and mimalloc matrices. The exact raw
process JSON, stdout/stderr, aggregate summaries, build metadata, executable
hashes, and commands are in
[`benchmarks/results/fragmentx-0.8/`](../benchmarks/results/fragmentx-0.8/README.md).

Linux results are from Ubuntu 24.04 / LinuxKit 6.10.14, AArch64, in Docker on
an Apple M4 host, GNU C++ 13.3.0, Release `-O3 -DNDEBUG`. They are not native
Linux-host results. Native macOS results are from macOS 26.5 / Darwin 25.5,
arm64 Apple M4, AppleClang 21.0, Release `-O3 -DNDEBUG`. The runner has no
warm-up and does not pin CPUs. Its per-call latency samples include clock
overhead; whole-workload time includes thread startup/join, synchronization,
barriers, and sample collection. Google Benchmark component loops provide a
separate allocator-operation view, but do not remove all framework overhead.

The 0.7 reproduction and the final 0.8 matrices are separate process sets.
For the tables below, run indices are matched by scenario, backend, thread
count, operation count, and seed. Approximate intervals use log throughput
ratios and five repetitions; because the two milestones were run at different
times and were not CPU-pinned or interleaved, the intervals are evidence for
this host and workload configuration, not a portable performance guarantee.

## Profile evidence and changes

The 0.5 forensic report identified two policy-path priorities: the
atomic-shared-pointer snapshot load and policy arenas missing a fast local
cache. FragmentX 0.7 already had bounded per-thread caches for policy arenas,
so 0.8 did not add an allocation strategy or change the policy's routing
semantics.

On macOS, `/usr/bin/sample` captured 8 seconds of the Release policy lifetime
benchmark before and after the routing change. In the before call graph,
`AllocationRouter::route_policy` reached libc++ `std::__sp_mut::lock` and
`unlock` during atomic shared-pointer loading. In the after graph, the
allocator call stack uses `route_policy_lifecycle_locked`; those
`std::__sp_mut` frames are absent. This is the expected effect of taking a
normal `shared_ptr` copy while the allocator lifecycle lock prevents policy
replacement. The router's direct `route()` / `route_policy()` APIs still use
the atomic shared-pointer snapshot and keep their original independent
thread-safety.

The profile still contains metadata table insert/take and shard mutex frames.
Those operations remain required to establish pointer ownership and recover
allocation size, alignment, and arena metadata. Their locks were not removed
or weakened in this milestone. Arena lookup and the size-class algorithm were
also left unchanged. This is a limitation, not evidence that those costs are
free.

`perf` was not installed in the Linux container, and `xctrace` was not
available on the Mac host. Hardware counters, lock-wait duration, cache
misses, and branch-misprediction counts could not be collected. The retained
`.sample.txt` call graphs are sampling evidence, not a flame graph or a
hardware-counter profile. They are under the 0.8 result directory.

Implementation references:

- Registry, weak TLS lease, exit drain, and allocator-destruction handling:
  [`allocator.cpp`](../src/runtime/allocator.cpp#L79),
  [`allocator.cpp`](../src/runtime/allocator.cpp#L144),
  [`allocator.cpp`](../src/runtime/allocator.cpp#L182), and
  [`allocator.cpp`](../src/runtime/allocator.cpp#L433).
- The common policy allocation dispatch uses the lifecycle-protected snapshot
  route in [`allocator.cpp`](../src/runtime/allocator.cpp#L487). The
  standalone atomic snapshot route remains in
  [`allocation_router.cpp`](../src/runtime/allocation_router.cpp#L57); the
  guarded route and retained snapshot are at
  [`allocation_router.cpp`](../src/runtime/allocation_router.cpp#L66) and
  [`allocation_router.hpp`](../src/runtime/allocation_router.hpp#L64).
- Per-cache block/payload counters are in
  [`thread_cache.hpp`](../src/runtime/thread_cache.hpp#L42), and public
  statistics are in [`statistics.hpp`](../include/fragmentx/statistics.hpp#L79).
- Default cache retirement and thread-churn coverage are in
  [`test_allocator.cpp`](../tests/unit/test_allocator.cpp#L85); policy cache
  retirement and replacement coverage are in
  [`test_policy_replay.cpp`](../tests/unit/test_policy_replay.cpp#L250).

### Component and policy-path timings

The 0.7 and 0.8 Release Google Benchmark executable used the same
`benchmark_strategy_lifetime_policy/0/real_time/threads:1` case. Each case
iteration allocates 24 long-lived 2 KiB objects and 96 short-lived objects,
then frees all 120. Five independent processes per version were measured with
a 0.5-second minimum run. The ratio is matched by process ordinal; its
approximate 95% interval uses the five log ratios.

| Measure | 0.7 median | 0.8 median | After/before ratio (95% interval) |
|---|---:|---:|---:|
| Policy lifetime workload iteration | 10.21 us | 9.02 us | 0.842 [0.741, 0.957] |

The component binaries were
`fb3792b5ceac346e62a91a2cf2a8c6327c6165a00a512021fe1aaada9b5a770a` (0.7
source) and
`a70f4d7d881be27e7a4f316563e617ae7c26eade3a73555310d2e67e2d17005e` (0.8
source). The five per-process JSON files for each version are under
`policy-api-process-final-baseline/` and `policy-api-process-final-after/`.

The full-path/component suite also ran seven Google Benchmark repetitions
before and after on the same native Mac build configuration. Representative
median CPU timings were:

| Component | 0.7 | 0.8 | Interpretation |
|---|---:|---:|---|
| FragmentX default allocate/free pair, 1 benchmark thread | 27.20 ns | 28.13 ns | No improvement; about 3% higher in these runs |
| FragmentX default allocate/free pair, 8 benchmark threads | 42.20 ns | 43.88 ns | No improvement; contention and run variance remain |
| Metadata insert/take pair, 1 benchmark thread | 13.79 ns | 13.92 ns | Essentially unchanged |
| Arena manager lookup, 256 arenas | 6.46 ns | 6.45 ns | Unchanged |
| Default routing, 16-byte request | 1.52 ns | 1.38 ns | Small measured decrease |
| Thread-cache local push/pop component | 0.256 ns | 0.254 ns | Unchanged at this measurement scale |

These component timings are diagnostic microbenchmarks, not independent
process-paired proof of end-to-end improvement. The policy-path process runs
above are the more relevant isolated evidence; the multithreaded workload
results below remain the deciding evidence for application behavior.

## End-to-end throughput: 0.7 baseline to 0.8

The table gives eight-thread median throughput in million allocation/free
operations per second. `D` is default FragmentX; `P` is policy FragmentX.
Each entry is `0.7 → 0.8`.

| Scenario | Linux D | Linux P | macOS D | macOS P |
|---|---:|---:|---:|---:|
| Churn | 8.27 → 7.73 | 5.07 → 6.77 | 7.84 → 7.82 | 2.25 → 2.18 |
| Mixed sizes/live set | 6.90 → 7.10 | 4.23 → 4.67 | 7.26 → 7.32 | 1.76 → 1.78 |
| Short/long lifetimes | 6.04 → 6.53 | 3.88 → 4.32 | 6.53 → 6.41 | 1.81 → 1.85 |
| Cross-thread free | 5.51 → 6.01 | 3.19 → 4.07 | 6.47 → 6.27 | 2.00 → 2.00 |
| Bursty retention | 5.22 → 7.09 | 3.00 → 4.09 | 5.89 → 5.84 | 1.99 → 1.98 |
| Phase changes | 5.38 → 5.64 | 3.79 → 4.37 | 5.12 → 5.31 | 1.79 → 1.80 |
| Four thread generations | 8.51 → 8.43 | 5.23 → 4.76 | 7.97 → 8.00 | 2.57 → 2.46 |

Paired after/before throughput ratios at eight threads, with approximate 95%
intervals, are recorded per scenario below. Intervals containing 1 do not
separate the observed result from no change in this sample.

| Linux workload | Default FragmentX | Policy FragmentX |
|---|---:|---:|
| Churn | 0.991 [0.889, 1.106] | 1.361 [1.230, 1.505] |
| Mixed | 1.040 [0.938, 1.154] | 1.112 [1.090, 1.135] |
| Lifetimes | 1.044 [0.918, 1.187] | 1.226 [0.995, 1.510] |
| Cross-thread free | 1.255 [0.889, 1.772] | 1.333 [1.109, 1.601] |
| Bursty | 1.226 [1.012, 1.485] | 1.316 [1.145, 1.513] |
| Phase changes | 1.078 [0.954, 1.218] | 1.175 [1.044, 1.321] |
| Thread lifecycle | 1.023 [0.923, 1.134] | 0.927 [0.879, 0.977] |

| macOS workload | Default FragmentX | Policy FragmentX |
|---|---:|---:|
| Churn | 1.000 [0.967, 1.035] | 1.014 [0.859, 1.198] |
| Mixed | 1.013 [0.961, 1.067] | 0.937 [0.745, 1.179] |
| Lifetimes | 1.016 [0.858, 1.203] | 0.878 [0.649, 1.189] |
| Cross-thread free | 0.988 [0.936, 1.042] | 1.007 [0.962, 1.056] |
| Bursty | 1.014 [0.952, 1.080] | 1.002 [0.955, 1.051] |
| Phase changes | 1.025 [0.951, 1.105] | 0.987 [0.864, 1.128] |
| Thread lifecycle | 0.999 [0.983, 1.014] | 0.992 [0.881, 1.118] |

The Linux policy improvements are compatible with removal of the atomic
snapshot lock, but the timing data alone does not isolate causation from
run-to-run variation. The policy thread-lifecycle regression is real in the
measured median and its interval excludes 1. The native Mac full workloads
show no separated policy-throughput improvement even though the small
single-thread policy lifetime benchmark improves. This leaves metadata
operations and other runtime costs as likely remaining bottlenecks; the
profile shows metadata locks still on the hot path.

## Latency and memory observations

Every per-process raw JSON records allocation and free p50/p95/p99 latencies,
throughput, peak RSS, current RSS before/after allocator destruction, live
requested bytes, live reserved bytes, mapped region bytes, metadata bytes,
usable/requested-byte totals, and failure/checksum fields. The values are
available for every repetition in the raw folders.

At eight threads, the 0.8 median allocation p95 remains substantially higher
for policy FragmentX than for system malloc on both platforms. Examples:

| Scenario | Linux system | Linux default | Linux policy | macOS system | macOS default | macOS policy |
|---|---:|---:|---:|---:|---:|---:|
| Mixed sizes | 208 ns | 625 ns | 2,500 ns | 417 ns | 625 ns | 25,750 ns |
| Cross-thread free | 208 ns | 584 ns | 1,958 ns | 375 ns | 542 ns | 22,166 ns |
| Phase changes | 1,291 ns | 1,625 ns | 2,917 ns | 500 ns | 1,083 ns | 26,375 ns |
| Thread lifecycle | 125 ns | 292 ns | 2,750 ns | 334 ns | 416 ns | 20,083 ns |

These values include the harness's steady-clock call-timing overhead. Per-call
latency is not equivalent to end-to-end workload time, particularly for
cross-thread and thread-lifecycle scenarios.

Adaptive classes remain the same experimental policy as 0.7. Their class
capacity-derived internal slack is unchanged by the runtime patch. On the
Linux eight-thread workload, selected median slack values are: lifetimes
5.58% default versus 2.83% policy; bursty 14.93% versus 8.37%; and phase
changes 1.85% versus 0.59%. These are derived from requested bytes and
size-class capacities, not a direct physical-memory measurement. Lower slack
does not imply lower RSS: in the 0.8 lifetime case policy RSS was about 44.5
MiB, versus about 42.5 MiB for default; in phase changes policy was about
34.2 MiB versus 76.7 MiB. For mixed sizes it was about 17.1 MiB versus 32.0
MiB. RSS is process-wide high-water memory and these outcomes are specific to
these distributions.

The lifecycle fix reduced registered cache objects after worker exit from 8
to 0 for ordinary eight-worker scenarios, and from 32 to 0 for four
generations of eight workers (the historical 16-worker 0.7 case had 64 cache
objects). One cache object is 29,024 bytes on this build, measured with
`sizeof(ThreadCache)`. The 0.7 implementation did not report actual cached
payload bytes, so its cache payload cannot be retrospectively compared. The
0.8 benchmark reports cache object count, cached block count, and cached
payload bytes after workers exit; these are zero because each cache is
drained at thread exit. A targeted test observed the live cache's 64-byte
cached block and 29,024-byte cache object before exit. Thus object and
payload accounting is measured, while peak simultaneous cache payload across
all real workloads was not sampled and remains unavailable.

## Conventional allocator comparisons

At eight threads, Linux system-backend medians in the final matrix were:

| Scenario | glibc throughput / peak RSS | jemalloc 5.3 throughput / peak RSS | mimalloc 2.1 throughput / peak RSS |
|---|---:|---:|---:|
| Churn | 8.41 M/s / 17.1 MiB | 8.90 M/s / 55.5 MiB | 8.24 M/s / 23.5 MiB |
| Mixed | 7.80 M/s / 17.1 MiB | 10.21 M/s / 55.5 MiB | 8.33 M/s / 23.5 MiB |
| Lifetimes | 6.47 M/s / 23.4 MiB | 7.77 M/s / 89.3 MiB | 7.31 M/s / 71.5 MiB |
| Cross-thread free | 8.12 M/s / 17.2 MiB | 8.72 M/s / 55.5 MiB | 7.97 M/s / 23.5 MiB |
| Bursty | 7.31 M/s / 17.3 MiB | 8.39 M/s / 71.7 MiB | 7.60 M/s / 39.5 MiB |
| Phase changes | 7.65 M/s / 17.4 MiB | 8.20 M/s / 96.7 MiB | 7.74 M/s / 71.5 MiB |
| Thread lifecycle | 7.99 M/s / 17.4 MiB | 7.99 M/s / 56.2 MiB | 7.79 M/s / 37.4 MiB |

These are separate system-only process matrices with five repetitions each;
they are not paired allocator runs in the same process. Peak RSS differs
substantially by allocator and workload. FragmentX's advantage is not
universal: the system allocators are faster than policy FragmentX on many
cases, while FragmentX policy can use less peak RSS than jemalloc or mimalloc
for the tested mixed and phase distributions. The environment is a
LinuxKit-on-Apple-Silicon container, so these results should not be generalized
to native x86-64 Linux machines.

## External workload: Git repack

The external open-source workload is Git 2.43.0 running `git repack -f -ad
--window=20 --depth=20` on a fresh clone of this repository. The source object
database was approximately 29 MiB with 4,317 loose and 6,022 packed objects
after repack. Linux preload capture of the top-level Git process produced
`external-git-repack.fxtrace`; FragmentX analyzed 51,385 allocations and
40,763 frees. The raw trace and JSON analysis are retained under
`benchmarks/results/fragmentx-0.8/`.

The capture deliberately used a process-owner PID so child processes did not
truncate or interleave writes into one trace. Therefore, it records the Git
driver process, not the `pack-objects` child process tree. This is real
external-application capture evidence, but it is incomplete process-tree
coverage and is not used to claim application-level FragmentX performance.
FragmentX does not yet replace process-wide `malloc`, so an identical
Git-under-FragmentX benchmark was not possible without changing Git's code.

For additional allocator context, five independent Git repacks per system
allocator were run on fresh clones. Median wall time was 199 ms for glibc,
212 ms for jemalloc, and 185 ms for mimalloc. A 1 ms `/proc` sampler measured
process-tree peak RSS medians of 41, 165, and 102 MiB respectively. The RSS
sampler sums resident memory across the parent/child tree and can double-count
shared pages; it can also miss short peaks. This is only a small external
workload comparison, not proof of allocator quality or a comparison with
FragmentX. Its raw per-process records are retained in
`external-git-repack-comparison/`.

## Cache lifetime and ownership guarantees

The thread-local entry retains a weak reference to a per-allocator cache
registry and the cache pointer for a simple instance-ID fast path. The
registry owns each cache object. At thread exit, the TLS cleanup locks the
registry, drains default and policy cache blocks to their owning arenas,
removes the cache, and deletes it. The registry holds an `Impl` owner pointer
only while the allocator is alive; allocator destruction clears it and drains
all registered caches before its arenas are destroyed. A weak lease cannot
call back into a destroyed allocator. Expired entries are pruned when a
long-lived thread later switches allocator instances.

Policy cache mutation and policy replacement remain guarded by the existing
lifecycle shared/exclusive lock. The registry mutex serializes thread-exit
cleanup with cache enumeration and policy-cache draining. Outstanding
allocations are not cached and remain tracked in the metadata ownership
table; the thread-exit cleanup only drains already-freed blocks. Existing
alignment, realloc, cross-thread free, and policy replacement tests remain in
the suite. As with the normal allocator contract, the `Allocator` object must
not be destroyed while another thread is actively calling its methods.

## Correctness and sanitizers

The complete 62-test suite passed in all tested configurations:

| Platform/configuration | Result |
|---|---:|
| macOS Release | 62/62 passed |
| macOS Debug | 62/62 passed |
| macOS ASan | 62/62 passed |
| Linux-container Release | 62/62 passed |
| Linux-container ASan | 62/62 passed |
| Linux-container TSan | 62/62 passed |

New tests cover default-cache draining/reclamation, measured block and object
bytes while the thread is alive, repeated 20-generation thread churn, and
policy-cache draining before policy replacement. Existing tests continue to
cover cross-thread ownership transfer, policy arena replacement, outstanding
pointers, aligned allocation, realloc, and concurrent policy swaps. No
Windows validation was run in this milestone.

## Reproduction commands

Build and run the native macOS Release suite and matrix:

```sh
cmake -S . -B build-macos08 -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=ON \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build-macos08 --parallel 4
ctest --test-dir build-macos08 --output-on-failure
python3 benchmarks/run_real_workloads.py \
  --executable build-macos08/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.8/reproduced-macos \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
```

The Linux container commands, including jemalloc/mimalloc runs, are listed in
the raw-results README. For Release/Debug/ASan/TSan validation, use the
corresponding CMake build directories and run `ctest --output-on-failure`.

## Remaining bottlenecks and next work

1. Metadata `insert` and `take` still acquire shard mutexes on normal
   allocations and frees. Profile evidence shows these in both before and
   after call stacks. Measure the complete ownership lookup cost before
   designing a different metadata representation.
2. Policy allocations still pay for metadata operations, routing data
   structures, arena/free-list operations, and lifecycle read protection.
   The atomic snapshot lock is gone from the allocator-owned path, but total
   policy latency on macOS remains high.
3. Thread-exit draining increases work at worker teardown, and policy
   `thread_lifecycle` throughput regressed on Linux. Applications with
   per-operation thread creation may prefer pools; the cache memory bound is
   now tied to concurrently live worker caches rather than cumulative thread
   count.
4. Cache bytes after worker exit are measured, but peak cache payload during
   execution is not sampled by the full workload runner. RSS and region
   accounting do not identify which pages came from cache versus arena free
   lists.
5. Linux evidence is container-only; native Linux and Windows remain
   unvalidated. Hardware counters were unavailable. The external Git trace
   excludes child processes, and Git was not run with FragmentX as its
   process allocator.

The next measured target should be metadata-shard work and policy-path
multithread synchronization, with component changes kept independent and
checked against the complete Release workload matrix. Do not infer a win from
class-derived slack or the isolated API benchmark alone.
