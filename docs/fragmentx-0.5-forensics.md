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

These were questions to test. The results below distinguish measured costs
from code-path hypotheses and record one narrowly scoped change supported by
the repeated measurements.

## Method and reproducibility

The Linux allocator measurements use the Ubuntu 24.04 LinuxKit container on an
Apple M4 host: Linux 6.10.14, AArch64, 10 logical CPUs, GNU C++ 13.3.0, CMake
3.28.3, Google Benchmark 1.9.1, Release `-O3 -DNDEBUG`. Each comparison has
five independent processes. Every case had a 0.10 s warm-up and a 0.10 s
minimum measurement, with one measured sample per case per process. Ratios
are paired within process; intervals are approximate two-sided 95% t
intervals over log ratios (4 degrees of freedom). These intervals describe
this setup and small sample, not variation across machines or applications.

Baseline source is `862245558693c9588079737ca250a0049c7c5770` (forensics
probes, before the allocator change); candidate source is
`aa72d204f9933d7bea05af9544442d516889438d` (permanent arena pointer cache).
The corresponding Linux benchmark executable hashes and raw samples are recorded in
`benchmarks/results/fragmentx-0.5/forensics-environment.json`.

Reproduce the matched full-path/component matrix in the Linux validation
container with:

```sh
./build_release/benchmarks/fragmentx_benchmarks \
  --benchmark_filter='benchmark_(system_allocator/64|fragmentx_allocator/64|metadata_insert_take|metadata_lookup|default_routing|policy_routing|size_class_lookup|free_list_pair|thread_cache_pair|shared_lock_cycle|arena_manager_lookup|region_bump_alloc|arena_allocate_free|strategy_sizes_system|strategy_sizes_fragmentx_default|strategy_sizes_adaptive)' \
  --benchmark_min_time=0.10s --benchmark_min_warmup_time=0.10 \
  --benchmark_format=json --benchmark_out=run.json
```

Run that command in five fresh processes for each source revision. The trace
comparison uses the same trace path for all three cases:

```sh
FRAGMENTX_BENCH_TRACE=benchmarks/results/fragmentx-0.3/linux-mixed-workload.fxtrace \
  ./build_release/benchmarks/fragmentx_benchmarks \
  --benchmark_filter='benchmark_trace_replay_' \
  --benchmark_min_time=0.10s --benchmark_min_warmup_time=0.10 \
  --benchmark_format=json --benchmark_out=trace.json
```

The checked-in `trace-exact-process-*.json` are five independent executions.
The trace reader, sorting, validation and address-index construction occur
before the timed replay loop. The harness-only case traverses the same
predecoded event array and updates the same live-pointer slots, but substitutes
no-op allocation and free callbacks.

## Full-path results

Each `benchmark_fragmentx_allocator/64` and system counterpart iteration is
one 64-byte allocate/free pair. The size-distribution strategy iteration is
128 allocations plus 128 frees, alternating free order over the same
deterministic 1–1024 B request set. Timings below are geometric means across
five independent processes; ratio intervals use paired log ratios.

| Workload | Default FragmentX / system | Candidate / default | Candidate / system | Measured internal slack, default → adaptive |
|---|---:|---:|---:|---:|
| Fixed 64 B pair, each benchmark thread owns its allocator | 6.21x [5.40, 7.14] | — | — | — |
| Arbitrary-size distribution, 1 thread, after cache change | 6.72x [6.12, 7.37] | adaptive 2.41x [2.20, 2.64] | adaptive 16.19x [15.98, 16.41] | 14.60% → 3.76% |
| Arbitrary-size distribution, 8 threads, after cache change | 43.47x [42.03, 44.95] | adaptive 5.93x [5.10, 6.90] | adaptive 257.85x [217.13, 306.21] | 15.06% → 3.70% |

The large 8-thread costs occur with a shared `Allocator` and a synchronized
size sequence, which makes threads hit the same arena and size-class lists.
They should not be read as a general workload distribution. Adaptive classes
lower measured internal slack by about 74% at one thread and 75% at eight, but
the candidate still loses on elapsed time. The 18-class route adds about 1.7 ns
in the isolated one-thread routing benchmark; most of the full-path penalty
comes from enabling the policy path, which bypasses the thread-local cache and
adds synchronization. On the single-thread case,
the adaptive strategy completed one 256-operation batch in about 12.0 us,
versus 5.00 us for default FragmentX and 0.74 us for system malloc. At eight
threads the corresponding batch times were about 291 us, 49.1 us and 1.13 us.
These are measured elapsed times, not estimated fragmentation scores.
Internal slack is measured from requested bytes and allocator-reported usable
or reserved bytes for the half-live sample. Resident set size, page residency,
and external fragmentation were not measured.

## Component measurements

The following are isolated operation benchmarks, not additive estimates of
full-path time. They use the same optimized Linux build; medians/geometric
means across five processes are shown.

| Component | 1 thread | 8 threads | Interpretation |
|---|---:|---:|---|
| System `malloc` + `free`, 64 B | 5.5 ns/pair | — | System allocator floor in this harness |
| FragmentX `allocate` + `deallocate`, 64 B | 34.0 ns/pair | — | About 6.2x system malloc |
| Metadata insert + take | 14.7 ns/pair | 25.3 ns/pair | One metadata insert and one ownership-removing take |
| Metadata lookup | 7.7 ns | 11.5 ns | Separate lookup, as used by realloc |
| Default router, 64 B | 3.2 ns | — | Policy-free size route |
| Policy router, one assignment | 16.5 ns | 56.4 ns | Immutable policy lookup and route; cost nearly independent of assignment count |
| Adaptive policy router, 18 custom classes | 18.3 ns | 43.8 ns | At one thread, about 10.3% above the same policy route without custom classes; paired interval [1.09, 1.12]. Eight-thread ratio is too noisy to interpret. |
| Arena-manager lookup, one arena | 5.8 ns | — | Mutex plus vector lookup |
| Arena-manager lookup, 64 arenas | 24.0 ns | — | Linear scan cost grows with arena count |
| Mutex free-list push + pop | 9.6 ns | — | One global list round trip |
| Thread-local cache push + pop | 1.0 ns | — | About 9.8x cheaper than that free-list pair |
| Shared-mutex lock + unlock | 4.8 ns | 6.6 ns | Microbenchmark only; does not reproduce policy-path lock contention |
| Arena allocate + free-list return | 15.4 ns | — | Direct arena path, excluding ownership metadata and routing |
| Region bump allocation | 0.27 ns | — | Pointer arithmetic on a pre-reserved region |
| 64 KiB region acquire + release | 878 ns | — | Includes OS mapping/unmapping; arena creation, not each small allocation |

Microbenchmark results are lower bounds for isolated components. Do not sum
them: their branch state, cache state, lock sharing and setup differ from the
full allocator loop. The 0.27 ns bump result is especially a measure of the
inlined cursor update, not page commitment or touching application data.

## Call-graph evidence

macOS Release sampling used `/usr/bin/sample` at 1 ms intervals for 8 seconds
on a 20-second benchmark invocation. The source was the pre-cache 0.5 baseline;
the sample reports are in `benchmarks/results/fragmentx-0.5/profiles/`. These
call graphs are evidence about where sampled CPU stacks went, not clean timing
results. The active developer tools did not include `xctrace`, and LinuxKit
did not contain `perf`, so hardware event counters were unavailable.

The one-thread default allocator graph places samples in `do_allocate`,
`MetadataStore::insert`/`take`, and `ArenaManager::get_arena`. The adaptive
one-thread graph has routing and metadata among its most frequent allocator
children. Apple libc++ implements the atomic shared-pointer load used by policy
routing through `std::__sp_mut` lock/unlock calls; the graph samples those
mutexes inside `AllocationRouter::route`.

The adaptive eight-thread graph shows additional blocking. `lifecycle_mutex`
lock/unlock paths enter libc++ `shared_mutex` code and the OS
`__psynch_mutexwait`/`__psynch_mutexdrop` paths. The same stacks include policy
routing, arena and metadata mutexes. Thus the multi-thread cost is not just
the custom class-table binary search. Policy arenas bypass the thread-local
cache, so both allocation and free reach shared arena free lists; each operation
also takes lifecycle protection so arena replacement cannot reclaim a live
arena. The benchmark highlights this worst case because all threads follow the
same size sequence.

The trace replay loop adds less than the allocator itself in this test. For
17,506 predecoded operations, median replay times were 9.23 us for the
harness-only control, 72.75 us with system malloc and 345.90 us with
FragmentX. Thus loop traversal was about 12.7% of system replay and 2.7% of
FragmentX replay; FragmentX replay took 4.76x system malloc [4.70, 4.82]. Trace
decoding, sorting and validation were excluded from all timed results, so this
does not measure end-to-end optimizer time.

## Measured change: permanent arena pointer cache

`ArenaManager::get_arena` takes a mutex and scans a vector. The allocator's
default and long-lived arenas are created during construction and are never
reclaimed. The measured one-arena lookup cost and the sampled default path
supported caching pointers to those two permanent arenas in `Allocator::Impl`.
Policy-owned arenas still use the manager lookup under lifecycle protection;
policy replacement and outstanding-pointer behavior are unchanged.

The change is `aa72d20`. Paired results compare five clean pre-change and five
post-change processes:

| Workload | After / before | Approx. 95% interval | Finding |
|---|---:|---:|---|
| Fixed 64 B pair, separate allocator per benchmark thread | 1.042x | [0.961, 1.130] | Not statistically separated from no change |
| Shared default allocator, arbitrary sizes, 1 thread | 0.913x | [0.825, 1.012] | Not statistically separated from no change |
| Shared default allocator, arbitrary sizes, 8 threads | 0.391x | [0.339, 0.451] | 60.9% lower time |

Only the shared-allocator 8-thread benchmark separates from no change. It does
not make FragmentX universally faster: after the change, the 8-thread default
case remained 43.5x slower than system malloc. The independent-allocator fixed-size
case did not show a separated gain.

## Bottleneck ranking and next work

1. **Policy-path synchronization and shared free lists.** The cache comparison
   (1.0 ns TLS pair vs 9.6 ns mutex-list pair), the 5.9x adaptive/default
   8-thread ratio, and sampled shared-mutex/free-list blocking identify this
   as the highest-priority problem. Next investigate bounded per-thread caches
   for policy arenas, with owner metadata and replacement-safe flushing. Do not
   ship a cache until concurrent free, policy replacement, arena reclamation,
   and memory bounds are proven.
2. **Policy snapshot routing.** Policy route is about 16.8 ns at one thread,
   compared with 2–7 ns for default routing. On Apple libc++, sampled
   `std::__sp_mut` locks occur in the atomic `shared_ptr` snapshot load. Test a
   lifetime-safe snapshot/pinning design against the existing path; do not
   replace it with an unprotected raw pointer.
3. **Metadata ownership table.** Insert/take costs 15–27 ns and is mandatory
   for correct pointer ownership, realloc and policy-safe deallocation. Measure
   probe lengths and shard contention before changing its synchronization.
4. **Policy arena lookup.** The measured vector scan grows from about 5.8 ns at
   one arena to 24 ns at 64. Default permanent arenas now bypass it; policy
   arenas still need lifecycle-safe indexing if workloads create many arenas.
5. **Adaptive class lookup.** The custom 18-class route adds about 1.7 ns at
   one thread in isolation, but the policy/caching/synchronization costs are
   much larger. Keep this low priority until those are addressed.
6. **OS mapping and region bumping.** Mapping/unmapping costs about 0.88 us per
   region acquire/release, while an already-reserved bump is below 1 ns in this
   loop. Region acquisition is not the per-allocation bottleneck except during
   arena creation or exhaustion.

Instruction counts, cache misses and branch mispredictions were not measured.
No claim is made about those counters. No new allocation strategy or policy
behavior was added in 0.5.

## Correctness and validation

The pointer cache is limited to permanent arenas; policy arena lifetime still
uses the existing shared lifecycle lock and live-allocation retirement rule.
The full 54-test suite passed on Linux Release, Linux TSan, and macOS Debug
after the change. No sanitizer race was reported.
