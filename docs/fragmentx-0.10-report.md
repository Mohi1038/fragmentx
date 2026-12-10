# FragmentX 0.10 — Real-World Workload Validation

**Status:** completed as an evidence-gathering milestone; not a 1.0 release
candidate. The experiment did not establish a practical, end-to-end application
advantage for FragmentX. It did identify trace/reporting defects, preserve the
0.9 baseline, validate capture against two real programs in LinuxKit, and
quantify the cost of serial trace replay.

## Summary

FragmentX cannot currently replace the allocator of an arbitrary application.
The `fragmentx capture` interposer records libc allocation calls; it does not
route those calls into FragmentX. Consequently the real application runs below
compare system malloc, jemalloc and mimalloc, while FragmentX is assessed
separately through serial replay of the captured traces. These are different
experiments. No claim that FragmentX improves application time, RSS, or memory
retention is supported by this milestone.

The strongest trace-level result is Git pack replay: FragmentX has lower
class-derived internal slack than the system allocator on both replay hosts,
but allocation API latency is about 1.8–2.3 times higher. The SQLite trace
shows no stable slack benefit; on LinuxKit its derived slack is higher than
system malloc. Replay is serial even for the multithreaded Git capture, and the
reported region reservation difference is virtual reserved space, not RSS.

## Source and history

Work was performed on branch `fragmentx-0.10`. The clean 0.9 checkpoint is
`d3cedec615dbbc319fc2096e23d340d740525589`; its original implementation and
results remain unchanged. Before source edits, the full 0.9 Release workload
matrix was rebuilt and run for five fresh processes on macOS and LinuxKit.
Raw per-process output and comparison data are under
[`benchmarks/results/fragmentx-0.10`](../benchmarks/results/fragmentx-0.10/README.md).

The 0.1–0.3 source milestone boundaries cannot be reconstructed reliably from
the existing interwoven history. They are not fabricated. The 0.4–0.9 history
and reports remain intact. The 0.9 baseline build identified itself as 0.3.0;
the project version now reports 0.10.0.

0.10 source changes are intentionally limited to audited correctness and
reporting problems:

- Trace workload `total_frees` now counts ended allocation lifetimes rather
  than subtracting lifetimes from all raw records. Realloc and failure records
  are not frees. A regression test covers this case.
- `fragmentx run --policy` no longer silently launches a target while implying
  that a policy was applied. Since process allocator replacement is not
  implemented, it returns an explicit unsupported status and does not launch
  the target.
- The source instrumentation realloc wrapper passes old/new addresses to an
  additive hook. It no longer reconstructs an expired pointer after realloc;
  the existing pointer-based hook remains available.
- Added isolated external-workload execution, output validation, trace record
  summaries, paired replay runs, and reproduction instructions. These tools
  distinguish measured process behavior from replay-derived allocator data.

No new allocator algorithm or fast-path optimization was introduced.

## Method

### 0.9 baseline reproduction

The pre-change Release baseline used seven existing workloads, system/default/
policy backends, worker counts 1/2/4/8/16 (cross-thread excludes one worker),
4,000 operations per worker, seed 732451, and five fresh process repetitions.
Backend order rotates. Both machines reported 67/67 tests passing before the
changes. macOS is native Apple M4 / arm64 with AppleClang 21.0.1. LinuxKit is
Ubuntu 24.04 / AArch64 in Docker running on that same Apple M4; it is explicitly
not native Linux hardware.

The fresh runs do not reproduce all old timings tightly. The paired tables
`0.9-reproduction-macos-paired.csv` and `0.9-reproduction-linuxkit-paired.csv`
retain per-scenario estimates and 95% intervals. For example, macOS 8-worker
system churn throughput shifted about −26% (95% interval approximately
−28% to −25%); policy throughput was within about −5% to +2%. LinuxKit system
churn was about −5% with a wide interval spanning zero. This is evidence that
the unpinned workload harness has appreciable run-to-run/environment drift;
small differences should not be treated as allocator effects.

The harness does not warm up or pin CPUs. Per-operation latency includes clock
measurement overhead; full workload time includes worker startup/join,
synchronization and sample collection. RSS is process peak RSS, not retained
memory after teardown. Keep these measurements scoped to the harness.

### Real applications

Two existing applications were selected:

1. **SQLite CLI**, running a deterministic SQL workload that inserts 20,000
   rows, builds/queries indexes, then updates and deletes a burst. This
   exercises mixed-size temporary and longer-lived database allocations.
2. **Git `pack-objects`**, packing 16,397 object IDs from the fixed 0.9 source
   commit with `--threads=4`. It exercises bursty multiworker allocation and
   cross-thread lifetime patterns.

Each application/backend pair ran in five fresh processes with backend order
rotated. Exact executable/version, command, input and output hashes, library
hashes, environment, timings and peak RSS are in each result directory's
`metadata.json` and per-run JSON. SQLite query output and database hashes match
across allocators on a given host. Git pack output is validated using
`git index-pack`; all outputs validate. Compression/output bytes may differ
between backends while representing valid packs, so exact pack hashes are not
treated as a semantic equivalence test.

The final LinuxKit matrices include system malloc, jemalloc and mimalloc. The
macOS SQLite and Git runs use the system allocator only; compatible preload
comparisons were not available there. Peak RSS comes from the child process
resource usage. Neither this number nor output database size is allocator
retention after workload completion.

### Capture and trace validity

The final LinuxKit SQLite capture has 49,617 raw events: 24,806 allocations,
24,790 frees, 21 reallocs, zero allocation failures, one thread, zero dropped
events/write failures, and no duplicate live allocation IDs. The Git pack
capture has 42,575 raw events: 4,653 allocations, 20,960 frees, 16,962
reallocs, zero failures, five thread IDs, zero drops/write failures, and no
duplicate IDs. Both traces pass the trace reader and record-level validation.
The difference between raw free records and ended lifetimes reflects realloc
and event semantics; it is not silently repaired.

Final traces and their hashes, record summaries and replay logs are in
`captures-linuxkit-final`. These are LinuxKit captures, not native Linux.
macOS `DYLD_INSERT_LIBRARIES` capture of the installed SQLite CLI did not yield
a valid trace and is recorded as a failed capture, not workload evidence.

## Results

### Actual application process comparisons (LinuxKit container)

The following are five paired fresh-process runs. Ratios are candidate/system;
elapsed-time ratios above 1 mean slower. Approximate 95% paired log intervals
are produced by the committed analysis script. `Peak RSS` is directly
measured. Output hashes are correctness checks, not performance metrics.

| Application | Backend | Median elapsed | Elapsed ratio (95% CI) | Median peak RSS | RSS ratio (95% CI) |
|---|---:|---:|---:|---:|---:|
| SQLite | system | 61.40 ms | 1.000 | 16.71 MiB | 1.000 |
| SQLite | jemalloc | 65.82 ms | 1.080 [1.026, 1.137] | 30.96 MiB | 1.858 [1.849, 1.867] |
| SQLite | mimalloc | 62.93 ms | 1.017 [0.944, 1.096] | 22.31 MiB | 1.339 [1.332, 1.345] |
| Git pack | system | 126.84 ms | 1.000 | 39.04 MiB | 1.000 |
| Git pack | jemalloc | 122.14 ms | 1.005 [0.908, 1.113] | 84.88 MiB | 2.173 [2.053, 2.300] |
| Git pack | mimalloc | 119.71 ms | 0.943 [0.885, 1.005] | 79.35 MiB | 2.020 [1.920, 2.126] |

The confidence intervals are based on only five pairs and should be read as
uncertainty, not as a guarantee of future performance. SQLite jemalloc is
slower in this run and uses more peak RSS; SQLite mimalloc time is not
separated from system by the interval. Git time ratios for both alternatives
include 1, while measured peak RSS is roughly 2.0–2.2 times system malloc.
Therefore these runs do not establish an alternative allocator as a general
winner. All application process results here are conventional allocator
comparisons, **not FragmentX application runs**.

Native macOS SQLite system runs had median elapsed time about 32.6 ms and peak
RSS about 9.23 MiB. Native macOS Git system runs are retained separately. They
are not combined statistically with LinuxKit or compared across different
application/toolchain versions.

### FragmentX serial trace replay

The replay runner launches five fresh processes per host, with five internal
measurements per process. The table shows the median API latency and
class-derived internal slack; latency ratios are paired FragmentX/system
geometric means with 95% intervals. Git's recorded trace contains multiple
threads, but the replay engine processes it serially and therefore does not
reproduce concurrent scheduling or contention.

| Trace / replay host | FragmentX latency | System latency | FX/system (95% CI) | FX internal slack | System internal slack |
|---|---:|---:|---:|---:|---:|
| SQLite / macOS | 104.56 ns/op | 24.06 ns/op | 4.317 [3.854, 4.836] | 21.75% | 21.83% |
| SQLite / LinuxKit | 130.60 ns/op | 46.46 ns/op | 2.820 [2.533, 3.140] | 21.75% | 10.42% |
| Git pack / macOS | 55.42 ns/op | 30.37 ns/op | 1.826 [1.697, 1.964] | 18.85% | 24.68% |
| Git pack / LinuxKit | 77.29 ns/op | 34.07 ns/op | 2.278 [2.189, 2.371] | 18.85% | 21.43% |

Internal slack is a derived class-capacity metric, not measured RSS. The Git
trace has 2.6–5.8 percentage points less derived slack, depending on host, at
the cost of materially higher replay API latency. SQLite slack is almost equal
on macOS and worse for FragmentX on LinuxKit. System allocator usable-size and
class accounting differ by platform, explaining some host sensitivity. The
reported 77–94 MB region reservation delta is virtual reservation/accounting,
not physical RSS or memory returned to the OS. These replay data do not
demonstrate a practical application memory saving.

The optimizer did not select an applicable policy for the SQLite trace under
its latency constraints; the multithreaded Git trace also cannot validate
concurrent policy behavior through a serial replay. No generated policy is
claimed to have been applied to either application.

### Profiling evidence

On macOS, `/usr/bin/sample` recorded a five-second profile of
`fragmentx benchmark` replaying the Git trace. The raw sample is
`profiles/git-pack-trace-replay-macos.sample.txt`. Of 4,253 sampled stacks,
about 1,467 included `PolicyEvaluator::replay`, 1,405 included
`Allocator::statistics`, and 789 included `MetadataStore::memory_usage_bytes`.
These inclusive stack counts overlap and must not be added. They show that
replay statistics and metadata scans are visible costs in the benchmark
process, not that metadata locking is the dominant cost of real application
execution. No hardware performance counters were available; `perf` was absent
from LinuxKit and `xctrace` was unavailable with Command Line Tools only.

## Metric provenance and unavailable measurements

| Metric | Status | Meaning / limitation |
|---|---|---|
| Child elapsed time, child CPU, peak RSS | Measured | External application process measurements; five runs; peak RSS is not post-exit retention. |
| Work units/s | Derived | Fixed row/object count divided by measured elapsed time. |
| Output hashes and sizes | Measured | Determinism/validity controls; Git pack bytes can vary while validation succeeds. |
| Replay alloc/free API latency | Measured by replay harness | Clock overhead and serial replay included; not application latency. |
| Internal slack | Derived | Requested-size versus allocator class/usable capacity from recorded trace and replay allocator accounting. |
| Arena reservation delta | Derived virtual reservation | Not RSS, committed pages, or returned memory. |
| Application retained memory after completion | Unavailable | Process exits; current harness does not measure allocator retention after workload teardown in a persistent process. |
| Application FragmentX RSS/latency | Unavailable | FragmentX cannot replace malloc in the external process. |
| Concurrent FragmentX replay | Unavailable | Current replay is serial and has no schedule reproduction. |
| FragmentX per-app metadata/cache overhead | Unavailable in actual applications | App processes did not execute FragmentX. |
| Native Linux result | Unavailable | Linux data are LinuxKit container results on Apple M4, not native Linux. |

## Correctness and validation

The 0.9 baseline passed 67/67 tests on macOS and LinuxKit. After 0.10 changes,
69/69 tests passed on each environment in Debug, Release, ASan, TSan and UBSan
builds (10 platform/configuration combinations). New coverage includes the
realloc lifetime count and verifies that `fragmentx run --policy` exits
unsupported without starting its target. Final logs are committed in the
results directory. TSan/ASan results apply to the test suite, not a proof of
all allocator executions. Builds still emit pre-existing conversion warnings
in workload shift analysis and a GoogleTest character conversion warning.

The Release install step placed the CLI, public headers, static libraries,
interposer, and CMake package under a temporary prefix, and the installed CLI
reported version 0.10.0. A capture smoke test against `/usr/bin/true` exited
without a trace because that target generated no captured heap events; this
checked CLI startup but did not validate relocated dynamic capture end to end.

The Linux results use Docker/LinuxKit on Apple Silicon; they are not native
Linux validation. Native macOS builds/tests ran on arm64. Windows was outside
this milestone's validation scope.

## Limitations and release readiness

The answer to the milestone question is **not yet demonstrated**: the data do
not show a practical, measurable FragmentX advantage in an actual application.
There is a narrow trace-replay signal that Git's observed size distribution
maps to lower class-derived slack, but it costs 1.8–2.3x API latency, does not
replay concurrent scheduling, and has not been measured as application RSS.
SQLite provides no consistent slack win. We cannot recommend FragmentX as a
drop-in performance or memory replacement on this evidence.

Before 1.0, the project needs a supported and safe application integration
that actually applies FragmentX to real programs, concurrent replay or another
valid method for testing multithreaded policies, persistent-process retention
and post-workload memory-return measurements, native Linux runs, and a more
controlled benchmark harness with warm-up and CPU/environment control. Policy
behavior, supported integration modes, installation/relocation, public API
and ABI policy, and error behavior need release documentation and validation.
Real application runs should then be repeated across more workloads and
allocator configurations. Until those gaps are closed, 0.10 is an evaluation
milestone rather than evidence for a 1.0 declaration.

## Concise changelog

- Preserved and reproduced the 0.9 baseline before source changes.
- Corrected trace free-lifetime counts and realloc source-hook pointer handling.
- Made unapplied process policy execution fail explicitly.
- Added reproducible SQLite/Git application runs, capture validation, paired
  serial trace replay, profiling evidence, raw data and this report.
- No allocator strategy or performance optimization was added; no practical
  FragmentX application win is claimed.
