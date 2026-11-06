# FragmentX 0.9 — Metadata Fast Path & Synchronization Optimization

## Result

0.9 makes two bounded changes to the existing ownership table:

1. Slot state is now a plain enum protected by the existing per-shard mutex.
   Every read and write of a slot, including rehash and diagnostics, already
   occurs while that mutex is held. The prior atomic byte and its acquire /
   release operations added synchronization that the mutex already supplied.
2. The default table starts with 16,384 slots and 256 active shards instead of
   65,536 slots and 1,024 shards. Shards still grow their tables as needed; the
   shard count is fixed for a store's lifetime. Explicit constructor capacities
   retain their existing behavior.

The first change did **not** produce a repeatable end-to-end speedup. The
smaller default reservation cut reported metadata-table memory by about 72% for
small live sets and 44% at 16,384 live records in the controlled table sweep.
At 65,536 live records the reduction was about 5%, because both tables grew.
Complete allocator workloads did not show a consistent performance change
across platforms. The result is a memory-footprint improvement with no proven
general throughput improvement.

## Existing metadata and ownership path

`MetadataStore` maps an allocation address to the requested size, reserved
size, arena, size class, and alignment in [`metadata_store.hpp`](../src/runtime/metadata_store.hpp#L17).
The constructor chooses a power-of-two number of active shards based on the
requested starting capacity, with a ceiling of 1,024 shards. Each cache-line
aligned shard owns a mutex and an open-addressed, power-of-two slot vector.
Pointer hashing uses a 64-bit finalizer; low hash bits select the shard, the
next bits select the initial slot, and collisions use linear probing. Removal
leaves tombstones. At 60% used slots, insertion compacts tombstones or doubles
the shard table while holding that shard's mutex. See
[`metadata_store.cpp`](../src/runtime/metadata_store.cpp#L12) and
[`metadata_store.cpp`](../src/runtime/metadata_store.cpp#L208).

The allocator inserts metadata on every successful allocation route, including
thread-cache reuse ([`allocator.cpp`](../src/runtime/allocator.cpp#L490)).
`deallocate` calls `take` before interpreting ownership or returning storage;
that removal is the ownership handoff and works for cross-thread frees
([`allocator.cpp`](../src/runtime/allocator.cpp#L616)). In-place realloc first
looks up the record and then updates it with `insert`; moving realloc allocates
new storage and takes the old record during deallocation
([`allocator.cpp`](../src/runtime/allocator.cpp#L766)). Policy replacement does
not replace the metadata table and existing arena identifiers remain in each
outstanding record.

`lookup`, `insert`, `remove`, and `take` each lock one shard. The `take`
operation combines ownership lookup and removal under the same lock. Rehash
and diagnostics hold the shard lock for their full scan. `size()` is an
approximate sum of atomic shard counts. These synchronization and ownership
semantics are unchanged.

## Profiling and design selection

The pre-change macOS Release profile was captured with `/usr/bin/sample` for
eight seconds while running metadata insert/take. It shows the shard mutex
lock/unlock and pthread mutex calls in both `insert` and `take`; `maybe_rehash`
also appears in the sampled stack because it is called under the lock for each
insert. The profile does not show that table rebuilding itself is frequent:
the steady benchmark repeatedly reuses one key and the rehash threshold branch
normally returns immediately. The post-change profile still shows mutex work,
as expected; removing atomic slot operations does not remove the ownership
lock. Profiles are retained in
[`baseline-metadata-sample.txt`](../benchmarks/results/fragmentx-0.9/baseline-metadata-sample.txt)
and [`after-metadata-sample.txt`](../benchmarks/results/fragmentx-0.9/after-metadata-sample.txt).

Linux `perf` was not installed in the validation container and `xctrace` was
unavailable on the macOS host. Therefore there are no hardware-counter,
cache-miss, branch-misprediction, or lock-wait-duration claims. Sampling shows
where execution was observed, not how long a thread waited on a lock.

Alternatives were assessed against the ownership requirements:

- A `shared_mutex` reader design was tried. On macOS it was substantially
  slower for the insert/take and lookup component cases, so it was rejected;
  its raw trial output is in
  [`experiment-shared-mutex-macos`](../benchmarks/results/fragmentx-0.9/experiment-shared-mutex-macos/).
- Thread-local metadata cannot identify a pointer freed by another thread
  without an owner header, a second ownership map, or a transfer protocol.
  Those add metadata or synchronization and were not supported by the current
  measurements.
- Lock-free indexing would need safe record publication and reclamation while
  preserving the atomic `take` handoff. The profiles do not justify that
  complexity.
- The current 1,024-shard limit was not increased. The worker-count tests did
  not show that collisions were the dominant component cost, and increasing
  the table count would further increase the fixed metadata footprint.

The selected synchronization change is therefore deliberately small: slot
state is non-atomic because all slot accesses use the existing shard mutex.
The selected memory change uses 256 starting shards, enough for the tested
1–16-worker workloads, while retaining table growth for larger live sets. This
does not dynamically add shards later.

## Benchmarks and measured results

All baseline binaries and workload matrices were reproduced from the clean
0.8 checkpoint `0c3ac63bbb809ddb96ae12d050197187a0ba4aa8` before source
changes. The reproduced executable hashes match the 0.8 record. The complete
baseline raw matrices are in
[`benchmarks/results/fragmentx-0.9/`](../benchmarks/results/fragmentx-0.9/).

The end-to-end run uses seed `732451`, 4,000 operations per worker, five fresh
process repetitions, 1/2/4/8/16 workers, and the seven 0.8 scenarios: churn,
mixed sizes, lifetimes, cross-thread frees, bursty, phase changes, and thread
lifecycle. Paired runs use identical workload keys and alternate baseline / 0.9
process order. Component benchmarks also use five fresh-process pairs. The
paired analysis uses log ratios with a two-sided 95% Student-t interval over
the five paired runs. These small samples and the many reported workload
comparisons require cautious interpretation.

### Metadata component tests

The interleaved raw component results and paired summaries are:

- Linux container: [`metadata runs`](../benchmarks/results/fragmentx-0.9/interleaved-metadata-linux-final/),
  [`paired CSV`](../benchmarks/results/fragmentx-0.9/paired-metadata-linux-final.csv).
- Native macOS: [`metadata runs`](../benchmarks/results/fragmentx-0.9/interleaved-metadata-macos-final/),
  [`paired CSV`](../benchmarks/results/fragmentx-0.9/paired-metadata-macos-final.csv).

Median operation time and paired change (negative means faster after 0.9):

| Host | Component | Workers | 0.8 median | 0.9 median | Paired time change, 95% CI |
|---|---|---:|---:|---:|---:|
| macOS | insert + take | 1 | 13.27 ns | 12.96 ns | +1.3% [-5.6%, +8.7%] |
| macOS | insert + take | 8 | 19.78 ns | 19.27 ns | -2.2% [-5.4%, +1.2%] |
| macOS | lookup | 8 | 9.14 ns | 8.88 ns | -5.3% [-19.2%, +11.0%] |
| macOS | allocator allocate + free | 1 | 28.27 ns | 27.83 ns | -0.9% [-3.4%, +1.7%] |
| macOS | allocator allocate + free | 8 | 41.94 ns | 40.93 ns | -1.8% [-3.7%, +0.1%] |
| Linux container | insert + take | 1 | 18.60 ns | 17.89 ns | -14.5% [-36.6%, +15.5%] |
| Linux container | insert + take | 8 | 29.10 ns | 28.74 ns | -2.8% [-20.2%, +18.5%] |
| Linux container | lookup | 8 | 11.43 ns | 11.52 ns | -0.5% [-9.3%, +9.1%] |
| Linux container | allocator allocate + free | 1 | 34.08 ns | 33.27 ns | -2.2% [-3.4%, -1.1%] |
| Linux container | allocator allocate + free | 8 | 58.09 ns | 57.03 ns | +0.7% [-5.0%, +6.7%] |

Insert-only, `take`, `remove`, lookup, probe counts, and table memory are
separate benchmark cases. Linux timings have much wider intervals and strong
run-to-run variation. The data does not establish a portable fast-path speedup.
The complete allocator pair does not establish a reliable speedup on either
host.

### Metadata table memory

`memory_usage_bytes()` counts `sizeof(MetadataStore)` and slot-vector capacity;
it excludes system allocator bookkeeping and is not RSS. The 1,024 cache-line
aligned shard objects occupy a fixed baseline even when only some shards are
active. For each row, the benchmark inserted the listed live-record count into
the default-constructed store and retained all inserted records.
Separately, it inserted the same count into an explicitly sized store and
removed half of those records to measure probe and tombstone behavior.

| Live records | 0.8 default-store bytes | 0.9 default-store bytes | Reduction | 0.9 bytes / live record | 0.9 active shards |
|---:|---:|---:|---:|---:|---:|
| 256 | 3,801,152 | 1,048,640 | 72.4% | 4,096.3 | 256 |
| 2,048 | 3,801,152 | 1,048,640 | 72.4% | 512.0 | 256 |
| 16,384 | 3,801,152 | 2,131,008 | 43.9% | 130.1 | 256 |
| 65,536 | 7,854,656 | 7,471,168 | 4.9% | 114.0 | 256 |

The 0.8 store begins with 65,536 slots across 1,024 shards; 0.9 begins with
16,384 slots across 256 shards. At larger counts, both grow their per-shard
tables. The separate explicitly sized table had 128, 1,024, 8,192, and 32,768
live records after half the inserted entries were removed. Its reported
metadata was 163,392; 385,600; 2,231,360; and 7,858,240 bytes respectively.
Probe p95 was 3 for the first three sizes and 4 at 32,768 live records;
maximum probes grew from 6 to 26 across the sweep. The max is sensitive to a
few clustered hashes; no pathological correctness case was observed.

The workload executable reports 3,801,152 metadata bytes after its small
churn workload under 0.8 and 1,048,640 under 0.9, independent of 1, 8, or 16
workers because the table belongs to the allocator, not each worker. This is a
direct metadata-table estimate after the workload, not peak metadata usage.
The measured Linux-container peak RSS did not move at the runner's reported
resolution for this workload. Native macOS RSS fell in these runs, but that
result did not reproduce in the container and is not claimed as a general RSS
reduction.

### End-to-end behavior

Final raw paired process sets and CSVs:

- Native macOS: [`interleaved runs`](../benchmarks/results/fragmentx-0.9/interleaved-macos-final/),
  [`paired CSV`](../benchmarks/results/fragmentx-0.9/paired-macos-final.csv).
- LinuxKit container: [`interleaved runs`](../benchmarks/results/fragmentx-0.9/interleaved-linux-final/),
  [`paired CSV`](../benchmarks/results/fragmentx-0.9/paired-linux-final.csv).
- Linux system allocator alternatives: [`jemalloc`](../benchmarks/results/fragmentx-0.9/final-linux-jemalloc/)
  and [`mimalloc`](../benchmarks/results/fragmentx-0.9/final-linux-mimalloc/),
  where available. These are system-backend runs and do not use FragmentX's
  metadata table.

No consistent end-to-end throughput or latency advantage emerged across
default FragmentX, policy FragmentX, and the system backend. There are isolated
scenario-level gains and losses, with many confidence intervals spanning zero.
Some native macOS system-backend rows shifted substantially between binaries
even though that backend does not use FragmentX metadata. That is evidence of
binary-layout / host sensitivity in this short, unpinned harness; those shifts
cannot be attributed to the metadata change. On the Linux container, system
RSS was identical at the reported measurement granularity. These results do
not support superiority claims over system malloc, jemalloc, or mimalloc.

The current workload harness includes allocator API latency distributions,
throughput, and process peak RSS, but includes thread start/join and sample
bookkeeping in whole-workload time. It is a deterministic in-repository
workload suite, not external production-application evidence.

## Correctness and sanitizer validation

The suite now has 67 tests. New direct metadata coverage checks address reuse,
collision-heavy probing across multiple shards, concurrent insert/lookup,
cross-thread take, and growth beyond the reduced default capacity. The allocator
suite adds destruction after workers have completed cross-thread frees. The
existing policy tests cover replacement with outstanding allocations,
concurrent policy replacement, cache exit/reclamation, alignment, and realloc.

| Platform/configuration | Result |
|---|---|
| Linux container Debug | 67/67 passed |
| Linux container Release | 67/67 passed |
| Linux container ASan | 67/67 passed |
| Linux container TSan | 67/67 passed |
| Native macOS Debug | 67/67 passed |
| Native macOS Release | 67/67 passed |
| Native macOS ASan | 67/67 passed |
| Native macOS TSan | 67/67 passed |

Logs are retained as `test-*.txt` under the 0.9 results directory. No
sanitizer diagnostics were reported.

## Reproduction

All builds use C++20. Release flags are `-O3 -DNDEBUG`. Native macOS is Apple
M4 arm64 / Darwin 25.5 / AppleClang 21. Linux measurements are Ubuntu 24.04,
LinuxKit 6.10.14, AArch64, GNU 13.3 inside Docker on the same Apple host. Linux
container results are not native Linux server measurements. The runner performs
no warm-up and pins no CPU. `perf` and `xctrace` were unavailable.

From the repository root, build the candidate benchmark targets with
`FRAGMENTX_BUILD_BENCHMARKS=ON`. The exact workload command shape is:

```sh
python3 benchmarks/run_paired_workloads.py \
  --baseline /path/to/fragmentx-0.8/fragmentx_real_workload \
  --candidate build_macos07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.9/reproduction \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5

python3 benchmarks/analyze_paired_results.py \
  --before benchmarks/results/fragmentx-0.9/reproduction/before \
  --after benchmarks/results/fragmentx-0.9/reproduction/after \
  --output benchmarks/results/fragmentx-0.9/reproduction/paired.csv
```

The 0.8 baseline can be rebuilt from the recorded checkpoint with
`git worktree add --detach /tmp/fragmentx-08 0c3ac63bbb809ddb96ae12d050197187a0ba4aa8`,
then configure it as Release with tests off and benchmarks on. The raw folders
include executable SHA-256, commands, per-process output, and environment
metadata. Component pairs use `run_paired_google_benchmarks.py`; analysis uses
`analyze_google_benchmark_pairs.py`.

## Limitations and changelog

- The metadata table still serializes mutation and lookup on one shard mutex.
  `take` must remain atomic with respect to ownership transfer.
- 256 shards is a fixed compromise; the store does not add shards dynamically.
- The lower default capacity can trigger earlier per-shard growth for large
  concurrent live sets. Existing growth, collision, and concurrency tests pass,
  but a production allocation trace with sustained tens of thousands of live
  pointers is still needed to tune the default.
- No lock-wait tracing or hardware counters were available, and five paired
  process samples give limited power for subtle differences.
- Estimated metadata bytes exclude general-purpose allocator bookkeeping and
  are distinct from mapped regions, RSS, and requested bytes.

**0.9 changelog:** removed redundant atomic state operations under the existing
shard mutex; lowered default metadata preallocation from 65,536 to 16,384 slots
(1,024 to 256 starting shards); expanded collision, concurrency, reuse, growth,
and destruction tests; added fresh-process paired component and workload
runners, paired confidence-interval analysis, memory scaling counters, and raw
baseline / candidate results. The improvement measured in 0.9 is metadata
reservation size for small and medium live sets; a general runtime speedup was
not demonstrated.
