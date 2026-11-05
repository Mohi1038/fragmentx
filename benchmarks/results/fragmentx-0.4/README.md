# FragmentX 0.4 Release baseline

This is the unmodified 0.3 allocator baseline used to evaluate 0.4 strategies.
The tagged source snapshot is `fragmentx-0.3-accumulated` at commit
`c7d49cf1c9653b0848e7453aaac3228b12b4a238`. No strategy code was present when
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

## First measured runtime-path change

Before testing allocation strategies, the permanent default arenas were made
independent of the policy-replacement lifecycle lock. Policy-owned arena
allocations and frees continue to take that lock; default-routed operations
that observed no active/retired policy use an immutable default decision. A
policy arena's live count is decremented only after its free-list operation.
The implementation is commit `92c85b5709a30847f221f6fa1813e9c68b74ab90`.

Five new process runs show lower FragmentX times in every paired workload.
Paired geometric ratios below compare the changed path with the accumulated
baseline; intervals are approximate 95% paired t intervals on log ratios.

| Workload | Changed path / original FragmentX | Approximate 95% interval |
|---|---:|---:|
| fixed 16 B | 0.741x | [0.569, 0.965] |
| fixed 64 B | 0.775x | [0.608, 0.987] |
| mixed sizes, one thread | 0.764x | [0.703, 0.829] |
| mixed sizes, eight threads | 0.366x | [0.268, 0.501] |
| realloc sequence | 0.707x | [0.597, 0.839] |
| live set, one thread | 0.746x | [0.615, 0.905] |
| live set, eight threads | 0.428x | [0.351, 0.523] |
| application-shaped, one thread | 0.722x | [0.688, 0.758] |
| application-shaped, eight threads | 0.415x | [0.295, 0.582] |

This is a statistically separated improvement over the original FragmentX
path in these five paired container runs, including narrow fixed-size tests.
However, the changed FragmentX path still measured about 34–36 ns/op for
fixed-size one-thread allocation versus about 5.5 ns/op for system malloc,
and about 889–1045 ns/op at eight threads versus 18–21 ns/op for system malloc
on mixed/live workloads. It remains slower in every comparison. This runtime
change is not evidence for any of the three allocation strategies.

`fastpath-process-1.json` through `fastpath-process-5.json` contain the raw
runs. The paired result was measured after the change represented in commit
`92c85b5`; the benchmark executable hash and test result are recorded in
`fastpath-environment.json`.

## 0.4 strategy experiments

`strategy-process-1.json` through `strategy-process-5.json` contain the
independent Release runs for the three strategy candidates. Reproduce after
building the Release benchmark target with:

```sh
for run in 1 2 3 4 5; do
  ./build_release/benchmarks/fragmentx_benchmarks \
    --benchmark_filter='benchmark_strategy_' \
    --benchmark_min_time=0.10s --benchmark_format=json \
    --benchmark_out="benchmarks/results/fragmentx-0.4/strategy-process-${run}.json"
done
```

The matrix compares system malloc, default FragmentX, and each policy candidate
on arbitrary and canonical size mixes, phase-separated and uniform lifetime
sets, and hot-site and 128-site controls, at one and eight threads. The
experiment report in `docs/fragmentx-0.4-experiments.md` has the paired ratios,
approximate intervals, and interpretation. None of the candidates improved
latency: all were slower than default FragmentX and system malloc in these
synthetic tests. Adaptive classes did lower internal slack for arbitrary-size
requests (about 14.6% to 3.8% at one thread, and 15.1% to 3.1% at eight), while
also increasing latency. This is a utilization metric only; RSS and
application-level impact were not measured. The five-process intervals are
exploratory, not publication-grade evidence.
