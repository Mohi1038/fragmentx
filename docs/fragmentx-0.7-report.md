# FragmentX 0.7 — Real-Workload Validation and Memory Efficiency

## Executive finding

FragmentX 0.7 replaces the 0.6 synthetic-loop evidence with repeated fresh-
process runs of allocation workloads that keep objects live, move frees across
threads, change size distributions, and create/destroy worker threads. The
complete results remain unfavorable to the policy-enabled allocator on
throughput: at eight workers, the adaptive policy ran at about 0.57–0.74 of
default FragmentX throughput on Linux and 0.26–0.35 on native macOS. Its
allocation p95 was several microseconds on Linux and about 22–27 microseconds
on macOS for the measured 8-thread workloads.

The policy did reduce class-derived internal slack relative to default
FragmentX for the tested size distributions. It also reduced measured process
peak RSS versus default FragmentX in selected Linux mixed-size, cross-thread,
and phase-shift cases. Those memory reductions did not make policy-enabled
FragmentX smaller than the system allocator in those cases, and they came with
clear throughput and latency costs. This evidence supports selective
experimentation where internal slack is a primary constraint; it does not
support a general recommendation to replace conventional `malloc`.

The most useful memory-lifecycle finding is that cache objects are retained
after their worker threads exit. At 16 workers and four thread generations,
the allocator reported 64 registered cache objects. Cache use is bounded per
cache, but total cache capacity grows with the number of threads that have
touched the allocator. Existing policy replacement remains safe and releases
retired regions; tests now check region-release counts as well as arena counts.

## Baseline and method

The 0.6 baseline is commit `43ea500`, with its complete evidence in
[`fragmentx-0.6-report.md`](./fragmentx-0.6-report.md). It reported selected
8-thread improvements on synthetic adaptive-size and site-specialized Google
Benchmark workloads. FragmentX 0.7 measures a different question: live
application-like allocation patterns, direct multithreaded ownership transfer,
resident memory, and thread lifecycle. It does not use serial trace replay to
claim multithreaded performance.

The C++ harness is
[`real_workload.cpp`](../benchmarks/real_workload.cpp), and the isolated
process runner is [`run_real_workloads.py`](../benchmarks/run_real_workloads.py).
The runner starts a new process for each backend, workload, thread count, and
repetition; uses the same seed and request generator; rotates backend order;
and saves per-process JSON, stdout/stderr, build metadata, and an aggregate
`results.json`. Each matrix has five repetitions at 1, 2, 4, 8, and 16 workers,
with 4,000 allocation attempts per worker. The cross-thread case uses 256
object barriers and therefore executes 3,840 allocations per worker. There is
no warm-up, so first-use behavior is included. The wall-clock throughput scope
also includes thread creation/join, synchronization, and sample collection.

The candidate policy is generated before timing with FragmentX's existing
`CandidateGenerator::make_adaptive_size_classes`, using the deterministic
request-size histogram for each scenario. It is the existing adaptive-class
strategy, not a new allocator algorithm. Default FragmentX has no policy.

The runtime change in this milestone is diagnostic: `Allocator::statistics()`
now fills the existing registered-cache count from the cache registry, and
the field documentation clarifies that exited workers remain included. The
measurement code samples RSS around allocator destruction and reports mapped
region bytes separately. Regression coverage is in
[`test_allocator.cpp`](../tests/unit/test_allocator.cpp#L85) and
[`test_policy_replay.cpp`](../tests/unit/test_policy_replay.cpp#L446).

Linux results are from Ubuntu 24.04 in the `fragmentx-linux-validation`
LinuxKit container (kernel 6.10.14, AArch64, Apple M4 host), GNU C++ 13.3,
Release `-O3 -DNDEBUG`. They are container results, not native Linux results.
Native macOS results are from macOS 26.5 / Darwin 25.5, arm64 Apple M4,
AppleClang 21.0, Release `-O3 -DNDEBUG`. The raw results index records each
executable SHA-256, exact command, compiler, OS, build flags, and allocator
library hash. jemalloc 5.3.0 and mimalloc 2.1.2 were available in the Linux
container.

## Throughput results

Entries show median operations per second at eight workers. `Default/system`
and `Policy/default` are paired geometric throughput ratios with approximate
95% t intervals from five independent process pairs; intervals including 1
are not separated in this sample. Scheduler interleavings vary between
processes. Intervals use matched-repetition log ratios and a two-sided t
critical value with four degrees of freedom. They describe this host and
harness rather than a portable guarantee.

| Workload | Linux system | Linux default FX | Linux policy FX | Default/system | Policy/default | macOS system | macOS default FX | macOS policy FX | Default/system | Policy/default |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Immediate churn | 8.02M | 7.47M | 5.12M | 0.92 [0.76, 1.11] | 0.67 [0.62, 0.74] | 7.81M | 7.82M | 2.23M | 1.00 [0.98, 1.01] | 0.29 [0.28, 0.29] |
| Mixed sizes/live set | 9.35M | 6.89M | 4.29M | 0.77 [0.66, 0.91] | 0.62 [0.59, 0.66] | 8.01M | 7.45M | 1.76M | 0.82 [0.58, 1.15] | 0.27 [0.18, 0.39] |
| Short/long lifetimes | 6.49M | 6.40M | 4.14M | 0.99 [0.92, 1.06] | 0.63 [0.59, 0.68] | 7.09M | 6.62M | 1.80M | 0.97 [0.81, 1.17] | 0.26 [0.22, 0.30] |
| Cross-thread free | 8.10M | 6.14M | 3.54M | 0.77 [0.68, 0.86] | 0.59 [0.52, 0.65] | 7.15M | 6.24M | 1.92M | 0.88 [0.87, 0.89] | 0.31 [0.30, 0.31] |
| Bursty retention | 6.72M | 6.58M | 3.79M | 0.95 [0.85, 1.07] | 0.57 [0.54, 0.62] | 7.76M | 5.91M | 1.97M | 0.78 [0.75, 0.81] | 0.33 [0.31, 0.35] |
| Changing phases | 7.90M | 5.71M | 4.09M | 0.70 [0.63, 0.79] | 0.74 [0.68, 0.80] | 7.93M | 5.25M | 1.76M | 0.65 [0.61, 0.69] | 0.35 [0.32, 0.39] |
| Thread lifecycle | 8.15M | 9.54M | 5.21M | 1.08 [0.89, 1.30] | 0.59 [0.51, 0.68] | 8.10M | 8.06M | 2.55M | 1.02 [0.96, 1.09] | 0.31 [0.28, 0.33] |

The default allocator is statistically similar to system `malloc` in some
8-thread rows, including Linux immediate churn, lifetime churn, bursts, and
thread lifecycle, and macOS immediate churn, lifetime churn, and thread
lifecycle. It is slower in the Linux mixed-size, cross-thread, and phase
workloads and in the macOS cross-thread, burst, and phase workloads. Policy
enabled FragmentX was slower than default FragmentX in all seven rows on both
platforms; the paired intervals exclude 1 in every row.

This study does not isolate the cost of each runtime component. The policy
path's latency increase is observed end to end, not attributed to routing,
metadata, arena lookup, or cache misses individually. The 0.5 forensic report
remains the source for those component hypotheses.

## Memory efficiency and footprint

The following 8-thread medians show process peak RSS and aggregate internal
slack. System slack uses allocator-reported usable sizes (`malloc_usable_size`
on Linux and `malloc_size` on macOS). FragmentX slack is derived from request
sizes and the active default/adaptive class table; it is not an RSS estimate.

| Workload | Linux peak RSS system/default/policy (MiB) | Linux slack system/default/policy | macOS peak RSS system/default/policy (MiB) | macOS slack system/default/policy |
|---|---:|---:|---:|---:|
| Immediate churn | 17.0 / 17.0 / 17.0 | 2.39% / 16.23% / 4.81% | 3.4 / 7.7 / 7.8 | 8.63% / 16.23% / 4.81% |
| Mixed sizes/live set | 17.0 / 31.9 / 17.0 | 0.54% / 0.01% / 0.00% | 4.8 / 31.1 / 14.0 | 0.51% / 0.01% / 0.00% |
| Short/long lifetimes | 25.6 / 44.5 / 44.8 | 0.55% / 5.58% / 2.83% | 33.9 / 44.0 / 43.5 | 7.71% / 5.58% / 2.83% |
| Cross-thread free | 17.1 / 25.8 / 18.5 | 0.61% / 0.02% / 0.00% | 5.5 / 24.7 / 18.5 | 0.44% / 0.02% / 0.00% |
| Bursty retention | 17.2 / 17.2 / 17.2 | 1.17% / 14.93% / 8.37% | 10.2 / 14.6 / 14.5 | 8.01% / 14.93% / 8.37% |
| Changing phases | 17.3 / 76.6 / 34.5 | 0.11% / 1.85% / 0.59% | 24.0 / 77.8 / 50.7 | 7.61% / 1.85% / 0.59% |

The class policy cuts FragmentX's derived slack in all cases, but its value is
workload specific. The benefit is largest against default FragmentX in
immediate churn (16.23% to 4.81%) and bursty retention (14.93% to 8.37%). On
Linux mixed sizes it also lowered peak RSS from 31.9 to 17.0 MiB, matching the
system allocator in this sample. In phase-shift workloads it lowered
FragmentX's peak RSS from 76.6 to 34.5 MiB, but the system allocator remained
smaller at 17.3 MiB. For long-lived objects, policy slack improved while peak
RSS did not.

FragmentX's metadata table reported 3,801,152 bytes (3.63 MiB) after these
workloads. The allocator region manager reported 96 MiB of mapped default
regions, plus any policy region. On Linux, the workload's RSS-before/after-
destruction samples showed a median 2.12 MiB RSS decrease for default
FragmentX at 16 threads and 0.18 MiB for policy FragmentX. The 96 MiB region
range was unmapped at allocator destruction. It was not 96 MiB of physical RAM:
`RegionManager` records the full `mmap` range as committed, and process RSS is
the physical-residency observation. Most regions were sparsely touched. No
region release occurred during ordinary workload execution, and page-level
retention or bytes returned during each free were not measured.

## Thread caches and replacement

The public `active_thread_caches` statistics field now reports the number of
registered cache objects, including caches owned by threads that have exited.
The 16-worker lifecycle case created four worker generations and reported 64
registered cache objects before allocator destruction. The registry keeps
these objects until the allocator itself is destroyed.

The code bounds each cache's block slots. A conservative runner estimate is 9
MiB per cache; class-aware block-capacity arithmetic gives about 5.37 MiB of
payload capacity plus roughly 28 KiB of bookkeeping. That is a per-thread
bound, not a global bound: 64 cache objects permit roughly 344 MiB at the
tighter estimate (or 576 MiB at the conservative estimate) if every slot were
filled. The lifecycle fixture's measured peak RSS stayed around 17–18 MiB on
Linux at 16 workers and 13 MiB on macOS, but RSS includes the whole process and
does not isolate cache bytes. These measurements show low observed retention
for this workload, while the allocator design still permits linear growth
under thread churn. Applications with unbounded short-lived worker creation
should keep a bounded thread pool or destroy/recreate the allocator with the
pool.

Policy replacement was checked with outstanding-pointer and repeated-swap
tests. The repeated replacement test applies 20 policies and now asserts that
each retired policy region is released (`regions_released` grows once per
replacement after the first) while active arenas remain at three. The
outstanding-pointer test confirms the old arena remains until its last pointer
is freed. These checks passed under Release, ASan, and TSan. Replacement RSS
was not separately profiled.

## Conventional allocator comparison

The Linux system-backend runs were repeated with the installed system glibc
allocator, jemalloc 5.3.0, and mimalloc 2.1.2. At eight workers, median
throughput (million operations/second) for mixed/lifetime/cross-thread/bursty/
phase workloads was:

| System allocator | Mixed | Lifetimes | Cross-thread free | Bursty | Phase changes |
|---|---:|---:|---:|---:|---:|
| glibc 2.39 | 9.35 | 6.49 | 8.10 | 6.72 | 7.90 |
| jemalloc 5.3.0 | 8.10 | 7.12 | 7.15 | 7.59 | 8.64 |
| mimalloc 2.1.2 | 8.93 | 7.01 | 7.49 | 7.61 | 7.75 |

The corresponding jemalloc peak RSS medians were 55.6, 87.2, 55.5, 71.8, and
97.2 MiB; mimalloc measured 23.3, 71.5, 23.4, 39.4, and 71.5 MiB. These
separate allocator matrices were run in sequence, not interleaved with the
glibc matrix, so the numbers are descriptive rather than a statistically
paired ranking. All are container measurements. Allocator version, library
hash, and raw per-process samples are in the result metadata.

## Captured application traces

Linux dynamic-loader capture of the included four-worker C++ workload
completed and analyzed successfully: 8,758 allocation events, 8,364 free
events, 10 objects live at process exit, and 5 observed threads. It exercises
realloc and aligned allocation as well as standard C++ containers. The trace
is an in-repository fixture, not an external production application.

The equivalent macOS multithreaded trace was captured but rejected by the
trace parser with `Realloc result address is already live`. It is retained as a
failed-validation raw artifact. A separate native capture of `fragmentx
doctor` parsed successfully, but represented only six allocations, all live
at process exit. No external production application binary was available to
capture in this environment. Thus the run establishes capture feasibility on
Linux and limited feasibility on macOS, not validated trace coverage for
arbitrary applications on both systems.

Raw traces and analysis output are in
[`benchmarks/results/fragmentx-0.7/`](../benchmarks/results/fragmentx-0.7/README.md).
Captured traces are not the basis for the timing tables. In particular, the
multithreaded result comes from actual simultaneous allocator calls and a
barrier-based cross-thread ownership transfer, not serial replay.

## Metric definitions and unavailable quantities

- Allocation/free p50, p95, and p99 are measured steady-clock samples around
  each API call; clock overhead is included.
- Throughput counts allocation plus deallocation calls over full scenario wall
  time. Thread creation/join, barriers, and sampling-vector overhead are in
  that duration.
- Peak RSS is measured process-wide with `getrusage`, so it includes runtime,
  thread stacks, harness samples, metadata, and allocator regions.
- Current RSS is sampled from `/proc/self/statm` on Linux and Mach task info on
  macOS immediately before and after allocator destruction.
- FragmentX live class capacity and internal slack are derived from exact
  requests and the active class table; system usable size is allocator
  reported. These values are not interchangeable with RSS.
- FragmentX metadata bytes, region mapping bytes, registered cache-object
  count, and region release count are directly reported by the allocator.
- Cached block bytes and free-list bytes are not exposed by the runtime API;
  the report therefore gives a structural upper bound and process RSS, not an
  invented exact cache-byte metric. External fragmentation and physical page
  return during workload execution are unavailable.
- `peak_live_requested_bytes` is directly tracked, but thread scheduling
  changes when workers overlap. The same seeded per-thread requests do not
  guarantee identical global interleavings or peak live bytes in each process.

## Validation and recommendation

Linux Release, ASan, and TSan suites each passed all 60 tests; native macOS
Release passed all 60 tests. The new cache-registry and policy-region-release
assertions ran in each suite. The workload executable also ran the short/long
lifetime case under ASan and cross-thread handoff under TSan without reports.

Use default FragmentX only when its own allocation policy is needed and
application measurements justify its cost. Consider the existing adaptive
class policy only for workloads with demonstrated class slack and after
measuring complete application RSS and tail latency. For these workloads,
system allocators were faster in policy-enabled comparisons and usually had
lower RSS than FragmentX. Keep the 0.6 synthetic improvements as evidence for
those synthetic cases; this 0.7 study does not reproduce them on these
application-like patterns and does not establish universal allocator
superiority.
