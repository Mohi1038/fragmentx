# FragmentX 0.10 — Real-World Workload Validation

## Repository audit and staged plan

### Audit scope

The audit was completed against the clean `fragmentx-0.9` checkpoint
`d3cedec615dbbc319fc2096e23d340d740525589` before source changes. The complete
0.9 Release workload matrix has been rebuilt and reproduced on native macOS
and in the available LinuxKit container. Their executables and raw samples are
retained in `benchmarks/results/fragmentx-0.10/baseline-reproduced-*`.

### Architecture and API findings

- The allocator, policies, capture APIs, traces, optimizer and benchmark code
  are shared C++20 components. Public headers live in `include/fragmentx`.
- `Allocator` routes allocations through default or policy arenas, keeps
  ownership/size/alignment in a sharded `MetadataStore`, and uses bounded
  per-thread caches whose leases are drained when a thread exits. Policy
  replacement retains arenas while metadata says allocations remain live.
- Policy generation can change arena routing and size classes. The runtime
  supports adaptive classes as an experimental policy. Existing reports show
  reduced derived class slack on some synthetic distributions, but no
  consistent runtime speedup or general RSS benefit.
- The public `fragmentx run --policy` command currently parses `--policy` but
  does not deserialize, validate, or apply the policy; it directly execs the
  target. It must not be described as a FragmentX allocator execution path.
  The interposition libraries trace libc heap calls; they do not replace
  process `malloc` with FragmentX.
- Capture supports Linux `LD_PRELOAD` and macOS `DYLD_INSERT_LIBRARIES` and
  records malloc/calloc/realloc/free and aligned entry points. It has no
  process-tree aggregation mode. Trace validation checks record framing,
  summary placement, address reuse, unmatched frees, realloc state, alignment,
  allocation failures and loss counters in the empirical replay reader. A
  capture is eligible only if those checks pass and summary counters show no
  dropped events or write failures.
- Replay replays allocation lifetimes in a serial process with new addresses.
  It is useful for comparing allocator API behavior under the recorded
  sequence, but cannot reproduce application computation, concurrent
  scheduling/contention, RSS of the original process, or application wall
  time. Multithreaded replay is intentionally not presented as multithreaded
  evidence.
- The trace-to-workload parser derived `total_frees` by subtracting allocation
  lifetime records from all raw allocation/free/realloc/failure records.
  Realloc and failure records therefore inflated the deallocation count. This
  is a confirmed analysis bug; 0.10 counts ended lifetimes directly and adds a
  realloc regression trace.
- GCC warned that the source instrumentation wrapper reconstructed the old
  pointer after `realloc` solely to serialize its address. The wrapper now
  passes integer addresses to an additive address-based hook; the existing
  pointer-based hook remains source-compatible. ASan/TSan and realloc capture
  tests cover the changed path.
- `run_real_workloads.py` provides deterministic in-repository workload
  controls, isolated processes, backend rotation and raw JSON. It records
  latency and peak RSS but has no warm-up; API latency includes clock overhead
  and total workload time includes thread startup, joins, synchronization and
  sample collection. These controls are not production evidence.
- Existing 0.9 results show no general speedup over system malloc and report
  LinuxKit-on-Apple-Silicon only. macOS sampling exists; `perf` was not found
  in the available LinuxKit image, and `xctrace` is unavailable because this
  host has Command Line Tools rather than full Xcode.
- The 0.1–0.3 source boundaries are not reconstructable. The accumulated
  pre-0.4 tree is accurately labeled `fragmentx-0.3-accumulated`; no artificial
  milestone commits will be created. The 0.4–0.9 source/evidence commits and
  reports remain in history.
- Release metadata was stale: CMake and `fragmentx version` identified the
  0.9 source as `0.3.0`; the 0.10 work now sets it to `0.10.0`. Existing APIs
  have no formal ABI stability
  declaration; the project builds a static library by default and currently
  has tests for core ownership, alignment, realloc, policy replacement,
  capture and replay.

### Evaluation design

The application candidates are selected by workload properties and
instrumentation feasibility, not expected outcome:

1. **SQLite CLI / embedded SQLite workload** — mixed-size database page,
   parser, statement and long-lived connection allocations. Use the available
   SQLite shared library and command-line application where installed. If a
   CLI must be built, record its exact source/version/build options. A
   multi-thread SQLite test is a separate control and is not mislabeled as an
   unmodified application.
2. **Git object packing or repacking** — substantial allocation activity,
   bursty memory and a mix of short-lived work buffers and longer-lived object
   state. Run an in-process Git subcommand when possible. Any subprocesses
   outside the captured PID are documented and excluded from trace claims.
3. **A C/C++ build or compiler workload** — realistic high allocation volume;
   use a direct compiler process for a complete per-process capture. A build
   driver that launches workers is useful as application timing evidence but
   not as a complete trace unless all child processes are captured and
   reconciled.

At least two application families must yield validated captures before any
trace is used for policy evaluation. For each trace, retain application and
version, exact command/input fixture, exit status, output size/hash, trace
hash, trace format, summary record, number of event types, distinct threads,
allocation failures, drops/write failures, unmatched live objects, and trace
reader result. Invalid or partial captures remain raw evidence and are not
silently repaired or replayed as complete workloads.

Run actual applications under their normal system allocator and available
jemalloc/mimalloc preload backends as isolated fresh processes. This produces
real application latency/throughput/RSS comparisons only among allocators
that actually replace that process's allocator. FragmentX replay is reported
separately. Since the current project cannot replace malloc in an arbitrary
process, policy-enabled FragmentX application execution is unavailable until
a supported integration is implemented and validated; trace replay must not
stand in for it.

For all allocator comparisons, preserve original 0.9 workload controls and
application inputs, use paired backend order across at least five fresh
processes, record raw output/environment/binary/library hashes, report median
and paired uncertainty intervals, and retain unfavorable outcomes. Separate
actual measurements (process time, peak RSS, allocator API timing where
instrumented, FragmentX metadata/cache/region counters) from derived values
(class slack, ratios), estimates, and unavailable metrics. Peak RSS is not
equivalent to retained memory after completion; query post-workload and
post-teardown residency separately where platform tools provide it.

### Work stages

1. Freeze/reproduce 0.9 baseline and source provenance (complete).
2. Implement small, reviewable fixes required for trace/capture provenance,
   application policy integration feasibility, and version reporting; add
   focused regression tests before relying on new evidence.
3. Capture and validate representative application traces; keep invalid
   captures and document exclusions.
4. Run repeated actual application allocator comparisons where compatible,
   plus separate trace replay and API microbenchmarks. Profile only observed
   regressions or bottlenecks.
5. Run Debug/Release, ASan/TSan and available native macOS validation; rerun
   LinuxKit only as container evidence. Native Linux hardware is not
   available in this environment.
6. Publish a 0.10 report with raw artifacts, exact commands, paired analysis,
   metric provenance, practical-workload conclusion and 1.0 readiness gaps.

No new allocator strategy is planned in this milestone. Any source change
must address an audited measurement or correctness gap and be compared with
the frozen 0.9 source. If process-level FragmentX allocation cannot be made
safe and complete without an architectural rewrite, that capability remains
unavailable and the report will say so.
