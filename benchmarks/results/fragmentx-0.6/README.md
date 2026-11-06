# FragmentX 0.6 benchmark data

The 0.5 baseline source is commit `cb178e3` (`fragmentx-0.5`). The independent
allocator baseline uses that source with only the benchmark registration
extended to run 1/2/4/8 threads; allocator/runtime source was unchanged. The
candidate JSON was collected from the 0.6 working tree after the implementation
and final allocator tests.

Environment: Ubuntu 24.04 LinuxKit, Linux 6.10.14, AArch64 Apple M4 host,
GNU C++ 13.3.0, Google Benchmark 1.9.1, Release `-O3 -DNDEBUG`. The main
component/full-workload matrix has five independent processes per revision,
50 ms warm-up and 50 ms minimum measurement. The independent allocator and
arena lookup matrices use 100 ms for both warm-up and minimum measurement.
Paired runs alternate baseline-first and candidate-first order. Ratios in the
report are paired log ratios with approximate 95% t intervals (df=4); the
small sample and single host limit their generality.

Data groups:

- `baseline/`, `candidate-final/`: main component and full-workload matrices.
- `baseline-independent/`, `candidate-independent/`: fixed-size, independent
  allocator and system malloc thread scaling.
- `baseline-components/`, `candidate-components/`: isolated metadata and
  policy-route component runs.
- `baseline-arena/`, `candidate-final/arena-process-*.json`: isolated arena
  lookup scaling.
- `paired-baseline/`, `paired-candidate/`: interleaved full-workload process
  pairs with alternate run order.

The Release benchmark executable SHA-256 values are:

- 0.5 baseline (benchmark registrations extended for independent thread scaling):
  `80c02883368f1343875673cbaedb84ad9985ac1b35b248894d5ffbdc02b9b46d`
- 0.6 candidate: `3ff72151c4f433c1ec3d58423d7583dacb34313de0ac90c9aa63b30b0201eecc`

Benchmark diagnostics are not timing results: the
metadata probe snapshot reports an offline scan over a synthetic 1,024-live,
1,024-tombstone store. FragmentX slack is derived exactly from the request
sizes and policy class table; system allocator slack uses allocator-reported
usable sizes. Resident set size, physical page retention, and external
fragmentation were not measured. Hardware performance counters were unavailable
in this container.
