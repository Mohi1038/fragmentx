# FragmentX 0.4 — Allocation Strategy Innovation

## Stage plan

1. **Checkpoint and baseline.** Preserve the accumulated 0.3 source tree and
   the 0.2/0.3 trace artifacts without mislabeling the current tree as a clean
   0.2 commit. Build Release on Linux, record the compiler, flags, platform,
   configuration and source state, then measure system malloc and FragmentX on
   fixed, mixed, realloc, live-set, and application-shaped workloads.
2. **Locate costs.** Use component benchmarks for routing and metadata and
   allocator microbenchmarks for single- and multi-thread behavior. Keep
   unexplained contention as a hypothesis until an isolated measurement
   confirms it.
3. **Implement three policy experiments.** Keep each selectable and
   independently measurable through `AllocationPolicy` and `Allocator`, with a
   no-specialization control. Add correctness tests for ownership, alignment,
   realloc, reuse and concurrency before evaluating speed.
4. **Run distribution matrix.** Compare system malloc, unmodified FragmentX,
   and each strategy in Release across low-variance fixed sizes, broad mixed
   sizes, long-lived mixed sets, short-lived bursts, and a skewed application
   workload. Use repeated process runs, retain raw samples, and report
   uncertainty. Include expected-loss cases and keep negative results.
5. **Document and validate.** Run the complete tests and sanitizer/concurrency
   checks, save exact commands and environment, and claim a win only when the
   paired repeated measurements support it.

## Initial code findings

- `AllocationPolicy` already routes sites to arenas and accepts size-class
  overrides. `ArenaConfig` already selects arena types. The optimizer already
  extracts per-site size, lifetime, burst, reuse and thread features.
- The runtime has one fixed 18-class table in `src/runtime/size_classes.hpp`.
  `Arena::allocate` and `deallocate` recompute classes from that table, so a
  policy's nominal custom class cannot safely create a new bucket today.
- Policy routing takes a mutex and linearly searches site assignments and
  overrides on the allocation path. Default routing does not take that lock.
- The default path takes a shared lifecycle lock and inserts/removes an
  allocation record for each allocation/free. Small allocations can use a
  per-thread cache; cache misses and flushes reach per-arena free-list locks.
- `FixedPool` currently shares the general arena implementation. Its
  `object_size` affects routing decisions but does not create a separate pool
  implementation. The optimizer's `LifetimeGrouped` and `SizeClassOptimized`
  candidates are not evidence of the strategies claimed by their names; their
  runtime effect must be measured and the implementation made explicit.

## Initial Release measurements

Collected in the Ubuntu 24.04 LinuxKit AArch64 validation container using
GNU 13.3, CMake Release (`-O3 -DNDEBUG`), and Google Benchmark 1.9.1. The table
uses five separately launched benchmark processes, one run per process and a
100 ms minimum time. Ratios are paired geometric means; intervals are
approximate 95% paired t intervals on log ratios (4 degrees of freedom). The
original 7-repetition, 250 ms-per-repetition run and component microbenchmarks
are also preserved. Raw data is in `benchmarks/results/fragmentx-0.4/`.

| Workload | System malloc | FragmentX | FragmentX / system, approximate 95% interval |
|---|---:|---:|---:|
| fixed 16 B, one thread | 5.54 ns/op | 45.71 ns/op | 8.20x [6.94, 9.69] |
| fixed 64 B, one thread | 5.62 ns/op | 45.63 ns/op | 8.12x [7.46, 8.83] |
| mixed sizes, one thread | 11.62 ns/op | 58.57 ns/op | 5.04x [4.67, 5.44] |
| mixed sizes, eight threads | 16.97 ns/op | 2413.92 ns/op | 142.65x [132.02, 154.13] |
| realloc, one thread | 48.20 ns/sequence | 151.12 ns/sequence | 3.13x [2.91, 3.36] |
| live set, one thread | 14.11 ns/op | 64.46 ns/op | 4.59x [4.19, 5.02] |
| live set, eight threads | 19.21 ns/op | 2444.16 ns/op | 127.31x [107.44, 150.86] |
| app-shaped objects, one thread | 1672.60 ns/iteration | 8218.85 ns/iteration | 4.91x [4.35, 5.54] |
| app-shaped objects, eight threads | 2200.90 ns/iteration | 323453.30 ns/iteration | 145.06x [118.70, 177.28] |

The component medians were 1.86–6.30 ns for default routing over 16–4096 B,
14.21 ns for metadata insert+take at one thread and 27.87 ns at eight threads,
and 7.82/13.84 ns for metadata lookup at one/eight threads. These isolate real
costs but do not explain the full multi-thread gap. `perf` is unavailable in
the container. Treat lock and cache-flush contention as a hypothesis pending
controlled isolation and independent-process repetitions. This baseline is a
single container environment, not a production or cross-platform claim.

## Strategy hypotheses and acceptance criteria

### Lifetime-aware placement

**Hypothesis:** Separating sites with clearly disjoint live phases into
independent general-purpose arenas may reduce cross-cohort free-list reuse and
improve memory locality on phase-structured workloads. It should lose on
uniform lifetimes or short workloads because additional arenas reserve memory
and add routing work.

**Implementation boundary:** Generate site-to-arena assignments using measured
lifetime distributions and phase overlap, reuse policy arenas and ownership
tracking, size each arena from observed peak live bytes, and never use a
monotonic region unless whole-region reclamation is proven safe. Compare with a
single general-purpose arena using the exact same trace.

**Acceptance:** correct per-object frees and aligned pointers; no fallback or
allocation failure hidden by the result; lower measured peak reserved bytes or
latency on the phase-separated set, without a statistically supported
regression above 5% on mixed/uniform controls.

### Workload-specific adaptive size classes

**Hypothesis:** A small class table chosen from an observed size histogram can
reduce internal slack for skewed/noncanonical size distributions. It may add
lookup cost and worsen common power-of-two distributions.

**Implementation boundary:** Extend policy arena configuration with a validated
ordered class table; use that same table for routing, allocation size, metadata,
free-list selection and deallocation. Keep the default table untouched. Build
candidate tables from captured size counts, then select only by replayed
measurements. Until the trace model contains exact size frequencies, generated
classes must be marked estimates.

**Acceptance:** every allocation is rounded to an adequate class, alignment is
preserved, and deallocation returns to the same arena/class; report measured
internal slack and operation latency. Require lower slack on skewed arbitrary
sizes and no significant latency win/loss claim from one distribution alone.

### Allocation-site specialization

**Hypothesis:** A small number of stable, hot sites with a narrow size/lifetime
profile may benefit from a dedicated preconfigured arena/class route. It should
lose for high site cardinality, unstable sites, and shared multi-threaded sites
if routing or arena growth dominates.

**Implementation boundary:** specialize only sites meeting explicit sample,
size-variance and allocation-volume thresholds; express decisions in the
existing policy and use a precomputed immutable site lookup rather than
linear-searching assignments under a mutex. Preserve the default route for
unknown sites and make every applied route visible in policy diagnostics.

**Acceptance:** test known and unknown site hashes, concurrent lookup and
policy replacement, pointer ownership after replacement, and actual routed
arena IDs. Measure specialized hot-site, unstable-site and many-site controls.

## Strategy measurements

The first strategy matrix used five independently launched Release benchmark
processes and paired runs of system malloc, default FragmentX, and each
candidate. Each process ran one sample per case (Google Benchmark minimum
0.10 s). Ratios below are paired geometric means, with approximate two-sided
95% paired t intervals over log ratios (4 degrees of freedom). Raw JSON is in
`benchmarks/results/fragmentx-0.4/strategy-process-{1..5}.json`. Workloads are
synthetic controls: canonical sizes `{16,32,64,128,256,512}`, deterministic
arbitrary sizes from 1–1024 B, phase-separated long/short sites, uniform
lifetime control, and one hot versus 128 sites. They are not application
traces and each multi-thread case distributes work over eight benchmark
threads.

| Strategy / distribution | Candidate / default FragmentX | 95% interval | Candidate internal slack | Candidate / system malloc |
|---|---:|---:|---:|---:|
| Adaptive classes, arbitrary sizes, 1 thread | 2.40x | [1.89, 3.05] | 3.76% (default 14.60%) | 17.41x |
| Adaptive classes, arbitrary sizes, 8 threads | 2.26x | [2.12, 2.42] | 3.81% (default 15.01%) | 259.68x |
| Adaptive classes, canonical sizes, 1 thread | 2.08x | [1.87, 2.31] | 0% (both) | 6.45x |
| Adaptive classes, canonical sizes, 8 threads | 2.69x | [2.42, 2.99] | 0% (both) | 147.96x |
| Lifetime, uniform control, 1 thread | 1.96x | [1.82, 2.12] | not measured in this timing case | 5.55x |
| Lifetime, uniform control, 8 threads | 2.32x | [2.09, 2.57] | not measured in this timing case | 109.22x |
| Lifetime, phase separated, 1 thread | 1.86x | [1.77, 1.96] | not measured in this timing case | 6.96x |
| Lifetime, phase separated, 8 threads | 3.30x | [2.91, 3.76] | not measured in this timing case | 165.60x |
| Site specialization, one hot site, 1 thread | 2.18x | [2.12, 2.24] | not measured in this timing case | 15.00x |
| Site specialization, one hot site, 8 threads | 3.83x | [3.47, 4.22] | not measured in this timing case | 372.86x |
| Site specialization, 128 sites, 1 thread | 2.16x | [2.06, 2.27] | not measured in this timing case | 13.37x |
| Site specialization, 128 sites, 8 threads | 3.67x | [3.07, 4.38] | not measured in this timing case | 335.38x |

The intervals separate all candidate/default time ratios from 1 in the
regression direction in this small five-process experiment. Treat these as
exploratory, machine-specific results, not publication-grade inference. The
adaptive table sharply reduced measured internal slack for arbitrary sizes,
but also increased elapsed time; it did not improve canonical-size slack or
time. Lifetime grouping was slower on both its phase-separated target and its
uniform control, so the proposed locality/reclamation benefit was not
demonstrated. Site specialization was slower with both a hot site and many
sites; the precomputed route lookup removes linear-search scaling but the
separate arena policy did not pay for itself in this allocator. Every strategy
also lost to system malloc in these workloads. No performance strategy win is
claimed, and the internal-slack reduction is not evidence of lower resident
memory or better end-to-end performance.

## Baseline interpretation

The current results show that raw FragmentX allocation overhead must be
addressed before any strategy can fairly demonstrate a win. The one-thread
fixed-size gap is measurable; the much larger eight-thread gap is not explained
by routing or metadata microbenchmarks alone. A routing snapshot reduced the
measured path time, but the three policy strategies still regress relative to
default FragmentX. They remain independently selectable and should not be
combined until a target workload demonstrates a measurable benefit.
