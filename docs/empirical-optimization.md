# Empirical policy optimization

`fragmentx optimize trace.fxtrace` evaluates each generated policy by replaying
the trace's ordered `Alloc`, `Free`, and logical `Realloc` records through the
actual FragmentX allocator. It runs the same operation sequence repeatedly and
compares it with the platform C allocator. Policy routing uses recorded site
hashes; generated arena definitions are materialized and policy IDs remapped to
runtime IDs. A policy is selected only when it passes constraints and improves
the measured objective over the system baseline.

## Trace fidelity and validation

Trace v1.2 records requested alignment, realloc's old and returned addresses and
result, allocation failures, and a final capture summary with dropped-event and
write-failure counts. The reader remains compatible with v1.1 traces; missing
alignment is treated as the platform default. Empirical replay rejects traces
with malformed records, missing end sentinels or v1.2 summaries, duplicate event
IDs, reused live addresses, unmatched frees, dropped events, write failures, or
allocation failures.

Realloc replay preserves logical ownership behavior: null input, successful
growth/shrink, moved or in-place recorded results, failed realloc, and a
successful zero-size release. Fresh addresses are used, and success/null
outcomes are checked. Allocator-specific in-place growth is not reproduced.
Captured allocation failures are rejected because their application control
flow cannot be safely reproduced by merely issuing the same request again.

## Metric provenance

Reports mark individual values as measured, derived, estimated, or unavailable.
Allocation/free latency is measured around allocator calls. Throughput is
derived from timed calls. Requested live bytes come from the trace. Allocator
reserved bytes use runtime capacity counters or the platform's usable-size API
where available; unsupported system APIs fall back to an estimate. Internal
fragmentation is derived from requested and usable/capacity bytes. Metadata bytes
report FragmentX's measured metadata table capacity, not all process memory.
Region reservation slack is a derived virtual reservation difference, not RSS
or physical commitment. External fragmentation is unavailable because the
runtime does not expose free-space topology.

## Concurrency limits

Replay is serial and preserves the trace file's total event order. It identifies
multi-threaded traces but does not recreate parallel overlap, lock contention,
thread-local allocator behavior, application computation, or scheduler choices.
Timestamps alone do not encode synchronization dependencies. Exact concurrent
replay would require synchronization/blocking events or application-level
checkpoints, neither of which is captured today. Reports therefore state that
the original schedule was not reproduced. The optimizer measures such traces
for diagnostics but does not select a policy from serial replay of a
multithreaded source trace.

## Capture without loader injection

When loader injection is unavailable, source-instrument allocation sites with
`fragmentx/instrumentation.hpp` and wrap the workload in a `CaptureSession`.
The wrappers capture malloc/calloc/free/realloc and aligned allocation without
global interposition. This requires rebuilding or modifying the target;
FragmentX cannot instrument an arbitrary unmodified process without platform
support for code injection.

Process capture on Linux and macOS uses the platform's dynamic-loader
interposition. Hardened and SIP-protected macOS processes may block it. Traces
from forked or detached descendants also require care: the owner process must
remain alive until all traced descendants stop writing.

## Runtime policy lifecycle

Policies can alter allocation-site arena placement, arena type and size, and
supported size-class overrides. `Region` arenas use bump-only allocation and
do not recycle individual frees. Policy-routed allocations bypass the legacy
thread cache because it is not partitioned by arena. Fixed-pool assignments
accept objects up to their configured pool size; larger requests use the default
arena. Thread affinity and per-policy cache capacity are not runtime controls.

Policy replacement synchronizes with allocation and free operations. After
routing switches, old policy arenas are retired and reclaimed when their live
allocation count reaches zero. Outstanding pointers remain valid and are freed
through their original arena. Replacement is rejected if live retired arenas
plus the new policy would exceed the configured arena limit.

Alternative allocator comparisons remain in the benchmark suite and require a
locally installed allocator. FragmentX does not claim speedups unless repeated
measurements support them.
