# FragmentX 0.4 Release baseline

This is the unmodified 0.3 allocator baseline used to evaluate 0.4 strategies.
The tagged source snapshot is `fragmentx-0.3-accumulated` at commit
`887ec113258b5d1cb104a389ecffa7f7cb2b3fcb`. No strategy code was present when
these data were captured.

## Reproduction

In the Ubuntu 24.04 LinuxKit validation container:

```sh
cmake -S . -B build_release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON \
  -DFRAGMENTX_BUILD_BENCHMARKS=ON \
  -DFRAGMENTX_INTERPOSITION=ON
cmake --build build_release --parallel 4
for run in 1 2 3 4 5; do
  ./build_release/benchmarks/fragmentx_benchmarks \
    --benchmark_filter='benchmark_(system_allocator|fragmentx_allocator|system_mixed_size|fragmentx_mixed_size|system_reallocate|fragmentx_reallocate|system_live_set|fragmentx_live_set|system_fragmentation|fragmentx_fragmentation|application_workload_system|application_workload_fragmentx)' \
    --benchmark_min_time=0.10s \
    --benchmark_format=json \
    --benchmark_out="benchmarks/results/fragmentx-0.4/baseline-process-${run}.json"
done
./build_release/benchmarks/fragmentx_benchmarks \
  --benchmark_filter='benchmark_(metadata_insert_take|metadata_lookup|default_routing)' \
  --benchmark_min_time=0.25s --benchmark_repetitions=7 \
  --benchmark_report_aggregates_only=true --benchmark_format=json \
  --benchmark_out=benchmarks/results/fragmentx-0.4/components-release.json
```

`baseline-release.json` contains a separate seven-repetition run of the full
comparison suite. Each `baseline-process-N.json` is an independent process run
and supports paired comparisons. The timing interval uses paired log ratios
with a two-sided 95% t interval and 4 degrees of freedom; it is exploratory,
not a publication-grade sample size.

## Evidence

See [the 0.4 experiment plan](../../../docs/fragmentx-0.4-experiments.md) for
measured medians, paired ratios and the strategy hypotheses. The largest
measured issue is the multi-thread FragmentX path: it is over 120 times slower
than system malloc in these container microbenchmarks. Routing and metadata
microbenchmarks do not explain the whole gap. `perf` was unavailable and no
third-party allocator library was installed, so the baseline compares against
the platform's system allocator only. No strategy improvement is claimed from
this baseline.
