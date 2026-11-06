# FragmentX 0.6 — Fast-Path Architecture and Synchronization Optimization

## Baseline and staged plan

The implementation baseline is the clean `fragmentx-0.5` checkpoint at
`cb178e3`. The committed 0.5 forensics report and raw benchmark/profile data
are the primary evidence. Its Release setup found a 34 ns fixed 64 B
FragmentX allocation/free pair versus 5.5 ns for system malloc, a 16.5 ns
single-thread policy route, 24 ns arena lookup at 64 arenas, and 14.7 ns
metadata insert/take. Policy workloads bypass the existing TLS cache; the
cache push/pop probe itself measured about 1 ns versus 9.6 ns for a global
free-list pair. Linux hardware counters were unavailable. These are exploratory
microbenchmarks on one LinuxKit/AArch64 environment; full-path wins must decide
whether a change is retained.

### Stages

1. **Capture 0.6 baseline.** Preserve the current source checkpoint and record
   fresh independent Release-process measurements for default and policy
   workloads, shared and independent allocators, thread scaling, arena lookup,
   metadata churn, and the adaptive-size-class experiment. Retain all raw JSON.
2. **Arena indexing.** Keep a short vector scan for up to four active arenas,
   then use an active-only ID hash index. This keeps common lookup work low and
   avoids retaining entries for destroyed IDs. Compare lookup scaling and full
   workloads; validate create/destroy and stale IDs.
3. **Metadata evidence and tombstone control.** Add an offline diagnostic
   snapshot for live/tombstone counts and successful/unsuccessful probe-length
   distributions. Reuse tombstones correctly and compact a shard when deleted
   slots, rather than live entries, drive probe growth. Measure churn and full
   allocator impact before retaining this change.
4. **Policy-aware bounded TLS cache.** Add small caches keyed by arena ID and
   size class, usable by more than one active policy arena. Cache entries are
   counted separately from live allocations. Cross-thread frees enter the
   freeing thread's cache; cache overflow returns blocks to the owning arena.
   Policy replacement takes the existing exclusive lifecycle lock, drains all
   policy cache entries, then reclaims only arenas with no live or cached
   allocations. Cache memory has a fixed per-thread bound. Over-aligned blocks
   bypass these caches. Test outstanding pointers across replacement and
   deallocation from another thread.
5. **Policy snapshot read path.** Keep immutable `shared_ptr` snapshots for
   lifetime safety. Remove redundant policy-state reads in allocator calls and
   ensure a single route result controls the rest of the operation. No raw
   snapshot pointers or hand-rolled reclamation are allowed. Retain only if
   complete allocator measurements improve without harming default routing.
6. **Validation and report.** Run requested Debug, Release, ASan and TSan
   suites where toolchains support them. Compare repeated independent Release
   processes against the captured baseline and system malloc. Report measured
   latency, throughput, measured internal slack, metadata bytes, retained
   arenas/cache bounds, regressions, and platform limitations. Adaptive size
   classes remain a separate comparison.

## Safety invariants

- Every returned pointer remains associated with its arena and class in the
  metadata ownership table; a cross-thread free never inserts a block into a
  different arena's free list.
- A cached free block is not a live user allocation, but it keeps the arena
  unreclaimable until drained or reused. Cache slots are bounded.
- Policy arena cache access occurs under the allocator's shared lifecycle lock;
  replacement drains those slots under the exclusive lock before reclaiming.
- The default and long-lived arenas remain permanent. Existing policy format,
  routing semantics, alignment, realloc, and trace formats remain unchanged.
- `shared_ptr` remains the snapshot lifetime mechanism. No raw-pointer RCU or
  unsynchronized reclamation is introduced.

## Current implementation findings

- `AllocationRouter` stores a boolean policy flag separately from an immutable
  atomic `shared_ptr`; the allocator queries the flag more than once per
  operation, and policy routing loads the snapshot.
- The TLS cache currently covers only the default arena and has a fixed
  64-block-per-class capacity. Policy routing bypasses it.
- `ArenaManager::get_arena` locks and linearly scans active `unique_ptr`s.
- `MetadataStore` uses linear probing and tombstones, but only live occupancy
  influences rehashing. Deleted slots can therefore lengthen probes without
  raising the growth trigger. Probe diagnostics currently do not exist.
- `Arena::live_allocations` currently tracks policy-owned allocations until
  direct deallocation. A policy cache must introduce a separate cached-block
  count and update both transitions explicitly.
