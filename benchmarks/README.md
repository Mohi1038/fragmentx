# Allocator microbenchmarks

Build the benchmark executable with:

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_BENCHMARKS=ON \
  -DFRAGMENTX_BUILD_TESTS=OFF \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build-bench --parallel
```

Run a short smoke comparison with:

```sh
./build-bench/benchmarks/fragmentx_benchmarks \
  --benchmark_min_time=0.01s --benchmark_repetitions=1
```

The suite includes fixed-size allocate/free pairs, mixed-size churn, realloc
sequences, 64-object live-set churn, and a half-freed mixed-size fragmentation
snapshot. System and FragmentX comparisons include 1, 2, 4, and 8 benchmark
threads. A request style object graph benchmark adds data access and mixed
lifetimes. Component cases isolate routing and metadata operations. Run component
cases with:

```sh
./build-bench/benchmarks/fragmentx_benchmarks \
  --benchmark_filter='benchmark_(metadata|default_routing)' \
  --benchmark_min_time=1s --benchmark_repetitions=5 \
  --benchmark_report_aggregates_only=true
```

For a complete repeatable run, the Python runner stores Google Benchmark JSON
alongside a `metadata.json` file containing the OS, CPU, compiler, build type,
Git revision, command line, and the benchmark process peak RSS. The RSS value is
for the selected suite, so use `--filter` to measure one workload at a time:

```sh
python3 benchmarks/run_benchmarks.py --build-dir build-bench \
  --min-time 1s --repetitions 5
```

An alternative allocator can be compared by preloading it, for example on
Linux:

```sh
LD_PRELOAD=/path/to/libjemalloc.so python3 benchmarks/run_benchmarks.py \
  --build-dir build-bench --filter='benchmark_system_.*'
```

The runner records this environment in the metadata.
Install and identify the allocator version yourself so the result can be
reproduced. On macOS, use `DYLD_INSERT_LIBRARIES` where the target process
permits library insertion; SIP and hardened-runtime restrictions still apply.

For a repeatable captured workload, build the included C++ cache workload and
FragmentX CLI, record its allocation trace, then run the optional serial replay
benchmarks:

```sh
cmake --build build-bench --target fragmentx fragmentx_benchmark_workload --parallel
./build-bench/src/cli/fragmentx capture --output workload.fxtrace -- \
  ./build-bench/benchmarks/fragmentx_benchmark_workload
FRAGMENTX_BENCH_TRACE=workload.fxtrace \
  python3 benchmarks/run_benchmarks.py --build-dir build-bench \
  --filter='benchmark_trace_replay_.*' --min-time 1s --repetitions 5
```

The workload includes concurrent producer threads, direct `malloc`/`realloc`,
and 64-byte aligned allocations so captures exercise the v1.2 trace semantics.
Replay remains serial and reports that scheduling was not reproduced. If loader
injection is blocked, use `fragmentx/instrumentation.hpp` wrappers in a rebuilt
target under `CaptureSession`; arbitrary unmodified processes cannot use this
fallback.

Trace replay uses allocation sizes and lifetime order from the trace, replacing
recorded addresses with fresh pointers. It runs the event sequence serially; it
does not reproduce application computation, thread scheduling, or peak RSS of
the original program. Keep the source trace with private sensitive details
removed, and record which application produced it.

Use the same executable, options, and machine for before/after comparisons.
Do not compare Debug and Release results. Docker results describe the container
and host combination, not a native Linux machine. The short smoke command is
only for checking that the harness starts; it is not performance evidence.

To profile the benchmark workload on native Linux or macOS:

```sh
benchmarks/profile_linux.sh build-bench/benchmarks/fragmentx_benchmarks
# On macOS instead:
benchmarks/profile_macos.sh build-bench/benchmarks/fragmentx_benchmarks
```

Linux profiling requires `perf` and may require kernel permissions. On macOS,
the script uses Xcode Instruments (`xctrace`) when available and otherwise uses
the built-in `sample` stack sampler. The profile scripts retain a baseline
benchmark result and collect a CPU profile for the selected workload.

These benchmarks report allocator micro-workloads, allocator-reported internal
fragmentation, and process peak RSS for the selected run. They do not establish
application-level wins or external fragmentation. Use representative captured
traces, collect repeated native runs, and also benchmark the original
application end to end before publishing performance claims.
