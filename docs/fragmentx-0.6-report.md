# FragmentX 0.6 — Fast-Path Architecture and Synchronization Optimization

## Summary

The committed [0.5 performance-forensics report](./fragmentx-0.5-forensics.md)
is the baseline source of evidence. 0.6 adds a bounded, policy-aware thread
cache and lifecycle-safe cache draining;
an active-only arena ID index with a short scan for the common few-arena case;
and tombstone-aware metadata compaction with an offline probe diagnostic. The
router now has a known-policy route entry point, but immutable snapshots remain
`shared_ptr`-owned. No raw snapshot pointer, epoch scheme, or new allocation
strategy was introduced.

The strongest evidence is workload-specific. In repeated Release runs, the
shared eight-thread adaptive-size workload improved about 1.27x and the shared
eight-thread site-specialized workload about 1.41x versus the 0.5 source. Their
approximate paired 95% intervals exclude 1.0. The 64-arena lookup component
improved about 4.6x and the 256-arena case about 18.6x. Fixed-size independent allocator throughput did not
show a convincing change. The adaptive-class slack benefit remains: the exact
class-derived one-thread ratio is 14.60% for default classes and 3.76% for
adaptive classes.

FragmentX still trails system `malloc` substantially on these complete
workloads: the 0.6 candidate took about 22.5 us versus 1.41 us for the
one-thread adaptive-size batch, and about 385 us versus 1.55 us for the
eight-thread batch. These results do not support a general claim that
FragmentX is faster than the system allocator.

## Changes and safety

### Policy-aware per-thread cache

The existing default-only cache remains in place. Each `ThreadCache` now also
has eight direct-mapped policy-arena slots, each holding eight blocks for each
of the 18 small classes. This is a fixed maximum of 1,152 policy blocks, or
about 4.5 MiB of retained blocks per thread if every cached block is 4 KiB,
plus pointer/size bookkeeping. The cache supports several arenas at once;
arena-ID collisions flush that slot back to its owner. See
[`thread_cache.hpp`](../src/runtime/thread_cache.hpp#L40) and the allocation and
free paths in [`allocator.cpp`](../src/runtime/allocator.cpp#L432).

Cross-thread frees still use the `AllocationRecord` to identify the owning
arena and class, then enter the freeing thread's cache under the allocator's
shared lifecycle lock. An arena now tracks `cached_blocks` separately from
user-live allocations. Cache reuse moves one block from cached to live;
overflow returns cached blocks to the owner. Policy replacement and clearing
take the exclusive lifecycle lock, drain every registered policy cache, then
retire/reclaim arenas. Reclamation waits for both `live_allocations` and
`cached_blocks` to reach zero. Tests cover two routed arenas, cross-thread
free/reuse, outstanding pointers across replacement, and repeated replacement
without arena accumulation in
[`test_policy_replay.cpp`](../tests/unit/test_policy_replay.cpp#L186).

Only allocations using the configured default alignment enter these caches.
Other alignments bypass size-class caches and are not placed in a free list
that could return them at an incompatible alignment. Arena free-list lookup
also searches for a block that meets the requested alignment, including after
the default cache flushes blocks. Explicit tests cover both cases in
[`test_allocator.cpp`](../tests/unit/test_allocator.cpp#L112) and
[`test_allocator.cpp`](../tests/unit/test_allocator.cpp#L126).

The per-thread cache is bounded. Total cache memory still scales with the
number of threads that have touched an allocator; the existing registry keeps
those per-thread cache objects until allocator destruction. Retired policy
arenas remain bounded by the allocator's existing `max_arenas` admission check
and outstanding-pointer lifetime rule.

### Arena lookup

`ArenaManager` keeps its existing ID-sorted owning vector and an active-only
hash index. With at most four active arenas, it scans the short vector to avoid
hash-table overhead; larger sets use the index. Create/destroy update both
structures under the manager mutex, and destroyed IDs leave no retained index
entry. The index implementation is in
[`arena_manager.cpp`](../src/runtime/arena_manager.cpp#L82) and its regression
test is in [`test_arena_manager.cpp`](../tests/unit/test_arena_manager.cpp#L35).

### Policy snapshot route

The allocator already determines policy state before routing. It now calls
`route_policy` directly on that path instead of re-reading the policy-enabled
atomic flag inside `route`. The route still loads an immutable
`shared_ptr<const RoutingPolicy>` and pins it through the complete decision.
This removes one redundant state check, not the shared-pointer synchronization
cost. In the same-binary single-thread route component, the direct entry point
was about 2.3% faster [1.00, 1.05]; this small isolated difference did not
produce a clear full-path policy gain by itself. It does not justify custom
RCU or raw-pointer lifetime machinery. See
[`allocation_router.cpp`](../src/runtime/allocation_router.cpp#L47) and
[`allocation_router.hpp`](../src/runtime/allocation_router.hpp#L57).

### Metadata probes and tombstones

`MetadataStore` now counts slots ever used since the last rehash, so deletion
tombstones count toward the occupancy trigger. When that trigger is reached,
the shard is rebuilt at the same capacity if its live load fits; it grows only
when live entries require more room. An offline diagnostic snapshot reports
table slots, live entries, tombstones, metadata bytes, and successful probe
mean/p95/max without adding counters to the allocation hot path. Implementation
and API: [`metadata_store.cpp`](../src/runtime/metadata_store.cpp#L42) and
[`metadata_store.hpp`](../src/runtime/metadata_store.hpp#L35).

On a synthetic store configured for 4,096 records, with 1,024 live records and
1,024 tombstones, the snapshot reported 4,544 slots, 385,600 metadata bytes,
1.40 successful probes on average, p95 of 3 and maximum 9. These are measured
table/probe counts for that synthetic setup, not a universal workload profile.
The isolated insert/take component was about 2.6% slower at one thread and
about 5.8% faster at eight threads; metadata lookup did not separate from the
baseline. The single-thread insert cost is a small but real tradeoff for
preventing tombstone-only probe growth.

### Benchmark metric correction

The old multithreaded FragmentX slack benchmark read global allocator counters
while workers were in different setup phases. 0.6 now computes each worker's
reserved class capacity from its own live request set and exact active policy
class table. The counter is named `policy_derived_internal_slack_ratio` to
distinguish this exact class-derived value from system `malloc` usable-size
measurements. The repeated 1- and 8-thread values now agree. This metric does
not measure RSS, page retention, or external fragmentation.

## Measurements

Baseline source is the committed 0.5 checkpoint `cb178e3`. Release runs used
Ubuntu 24.04 LinuxKit on an AArch64 Apple M4 host, Linux 6.10.14, GNU C++ 13.3,
Google Benchmark 1.9.1 and `-O3 -DNDEBUG`. Most suites used five independent
processes, 50 ms warm-up and 50 ms minimum measurement; independent allocator
and arena lookup comparisons used 100 ms. Paired ratios use process-index
matched log ratios and approximate two-sided 95% t intervals with four degrees
of freedom. Run order was alternated in the paired suite. These small samples
describe this machine and harness only.

The final candidate Release benchmark executable SHA-256 is
`3ff72151c4f433c1ec3d58423d7583dacb34313de0ac90c9aa63b30b0201eecc`. The 0.5
baseline benchmark executable (with only benchmark registrations extended for
independent allocator thread scaling) is
`80c02883368f1343875673cbaedb84ad9985ac1b35b248894d5ffbdc02b9b46d`.

For the workload rows, one iteration is 128 allocations plus 128 frees. Values
are median nanoseconds per batch; speedup above 1 means the candidate was
faster. Interleaved paired samples are under
[`paired-baseline/`](../benchmarks/results/fragmentx-0.6/paired-baseline/) and
[`paired-candidate/`](../benchmarks/results/fragmentx-0.6/paired-candidate/).

| Workload | 0.5 baseline | 0.6 candidate | Paired speedup (approx. 95% interval) | Finding |
|---|---:|---:|---:|---|
| Shared allocator, adaptive classes, 1 thread | 23.14 us | 22.15 us | 1.02x [0.97, 1.08] | Not separated |
| Shared allocator, adaptive classes, 8 threads | 492.10 us | 390.92 us | 1.27x [1.15, 1.41] | Improvement in this workload |
| Shared allocator, site-specialized policy, 1 thread | 20.37 us | 17.51 us | 1.10x [0.89, 1.35] | No clear result |
| Shared allocator, site-specialized policy, 8 threads | 671.13 us | 459.26 us | 1.41x [1.18, 1.68] | Improvement in this workload |
| Shared allocator, default classes, 8 threads | 72.89 us | 77.63 us | 0.91x [0.79, 1.05] | Candidate trended slower; not separated |

The class-derived internal slack was 14.60% for default classes and 3.76% for
adaptive classes in both 1- and 8-thread runs. This is a memory-efficiency
tradeoff retained from the separate adaptive-size-class experiment, not a new
strategy in 0.6.

The 64-byte independent allocator case remained noisy. Dedicated 100 ms
processes put baseline/candidate medians near 59.5/60.4 ns at one thread and
71.1/71.0 ns at eight threads, with broad per-process variation at eight
threads. System allocator medians varied from 10.2 to 11.1 ns at one thread
and 12.5 to 14.0 ns at eight threads despite identical system-allocation code.
That run-to-run drift limits any precise FragmentX/system ratio. No credible
fixed-size independent-allocator improvement was demonstrated.

Arena lookup was measured alone in five baseline/candidate Release processes:

| Active arenas | 0.5 baseline | 0.6 candidate | Speedup [approx. 95% interval] |
|---:|---:|---:|---:|
| 1 | 7.35 ns | 7.34 ns | 1.07x [0.89, 1.29] |
| 16 | 15.51 ns | 8.71 ns | 1.76x [1.73, 1.80] |
| 64 | 39.72 ns | 8.76 ns | 4.63x [4.41, 4.86] |
| 256 | 163.46 ns | 8.75 ns | 18.59x [18.14, 19.04] |

The 1-arena case is unchanged; the index matters as arena count grows. The
complete fixed-size allocator path, which commonly uses cached permanent
arena pointers already, did not show a statistically clear improvement.

## Validation

All 59 tests passed on Linux in Debug, Release, ASan and TSan builds. The full
59-test suite also passed in macOS Debug. TSan initially exposed an
unsynchronized policy-arena vector read on default-pointer frees during policy
replacement; the lookup is now restricted to policy-owned frees while holding
the lifecycle shared lock, and the final TSan suite passed without reports.

The earlier 0.5 report found Linux `perf` unavailable and macOS `xctrace`
unavailable. No new hardware-counter or flame-graph evidence was collected in
0.6. The measured complete-workload changes above, rather than isolated lookup
microbenchmarks, determine the conclusions.

## Remaining bottlenecks and next work

- Policy routing still incurs an atomic `shared_ptr` load. A safe faster
  snapshot/lifetime mechanism was not established; the measured route delta is
  inconclusive.
- Every managed allocation/free still does a sharded metadata table operation.
  The current table is mutex-protected; metadata insert/take remains a
  significant portion of the minimum allocation path.
- Default 8-thread workload changes are inconclusive, and fixed-size
  independent allocations remain roughly six times slower than system
  `malloc` in this harness.
- The policy cache reduces shared policy workload time but does not bring
  FragmentX close to system `malloc` on the synthetic arbitrary-size workload.
- Cache bytes are bounded per thread, not globally across an unbounded number
  of threads. The allocator registry retains each thread cache until allocator
  destruction, matching the pre-existing registry lifetime model.
- RSS, page release, external fragmentation, and hardware contention counters
  remain unmeasured. No performance claim should be generalized beyond the
  recorded workloads and platform.

For raw samples and exact commands/configuration, see
[`benchmarks/results/fragmentx-0.6/README.md`](../benchmarks/results/fragmentx-0.6/README.md).
