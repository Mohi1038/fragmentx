# FragmentX 0.5 Performance Forensics

The detailed findings and prioritized follow-up plan are in
[`docs/fragmentx-0.5-forensics.md`](../../../docs/fragmentx-0.5-forensics.md).

## Retained evidence

- `forensics-exact-before-process-1..5.json`: five Release processes built from
  the exact committed baseline revision at
  source `8622455`, before caching permanent arena pointers.
- `forensics-exact-after-process-1..5.json`: matched processes at source
  `aa72d20`, after the pointer-cache change.
- `forensics-components-extra-1..5.json`: repeated adaptive policy routing and
  OS region acquire/release component measurements.
- `trace-exact-process-1..5.json`: harness-only, system malloc, and FragmentX
  replay over the same 17,506-operation captured trace.
- `profiles/`: macOS `sample` CPU call graphs and benchmark invocation logs.
- `forensics-environment.json`: platform, source and executable hashes,
  configuration, and raw-file checksums.

All allocator latency and route/metadata measurements are actual timings. The
only harness-only substitution is explicitly labeled and performs no memory
allocation. Fragmentation values are not used to estimate latency. See the
report for profiler limitations and the distinction between sampled stacks
and timing evidence.

## Reproduction

Use the filter, warm-up and minimum run time recorded in the report. Run each
benchmark command in five fresh processes for the baseline and candidate source
commits. For replay, set `FRAGMENTX_BENCH_TRACE` to
`benchmarks/results/fragmentx-0.3/linux-mixed-workload.fxtrace`; trace loading,
sorting, and validation are outside the measured replay loop.

Linux `perf` and macOS `xctrace` were unavailable in the validation setup.
Therefore hardware cache-miss, branch-misprediction, and instruction-count
results are not present. The macOS call graphs are the available profiling
evidence; they are not used as clean performance samples.
