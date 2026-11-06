# FragmentX 0.5 — Performance Forensics

## Scope and staged method

This milestone holds allocation algorithms and policy behavior constant while
measuring where the existing cost comes from.

1. **Freeze provenance.** Use the committed 0.4 source and retained 0.4
   Release JSON as the baseline. Record the exact source commit, toolchain,
   flags, workload, executable checksum, and independent process samples.
2. **Measure path components.** Run size-class lookup, default and policy
   routing, arena lookup, free-list operations, metadata insert/take/lookup,
   cache operations, region bump allocation, and full allocator allocate/free
   in optimized builds. Compare policy-off and policy-on under matched size,
   lifetime, thread count, and operation sequence.
3. **Separate harness costs.** Compare direct allocator operation loops with
   trace replay and application-shaped loops. Keep trace decoding, validation,
   metrics collection, setup/teardown, and warm-up outside timed regions where
   the existing harness permits it.
4. **Profile hot paths.** Use sampling or hardware counters when available.
   Report unavailable events/tools explicitly and avoid attributing a cost to a
   component based only on inclusive call stacks or additive microbenchmarks.
5. **Change only measured bottlenecks.** Any implementation change must have a
   narrow hypothesis, preserve semantics, pass existing correctness and
   concurrency checks, and improve paired repeated Release measurements.
   Otherwise keep the code unchanged and record the prioritized proposal.

## Initial source-level hypotheses (not measurements)

- Each managed allocation stores metadata, and each free performs a metadata
  take. Those operations use a shard mutex and open-addressed probing.
- Arena lookup takes a manager mutex and linearly scans arena objects. It is
  reached on the hot path for ownership accounting and deallocation.
- The thread cache is used only when no policy is active. Policy-routed
  allocations therefore reach a mutex-protected per-arena free list instead.
- Per-operation statistics update multiple relaxed atomics. Lifecycle locking
  is conditionally bypassed only for permanent default arenas.
- A custom class table is searched by binary search during routing, then the
  chosen class is used by the arena free list. Its memory-slack benefit may
  trade against route and synchronization costs.
- The trace replay and benchmark adapters may add work beyond allocator calls;
  their contribution must be measured separately.

These are questions to test, not conclusions. No 0.5 performance change has
been justified yet.
