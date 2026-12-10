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

## External application measurements

`run_external_workload.py` compares an unmodified SQLite CLI workload and Git
`pack-objects` in fresh child processes. Its JSON separates directly measured
wall time, child CPU time, peak RSS, stdout/database sizes and hashes from the
derived workload-unit rate. Each process is isolated so `getrusage` peak RSS
belongs to that target. The script supports system malloc, named preload
allocators, and FragmentX's native replacement library. FragmentX records
include its allocation, free, fallback, and policy-routing counters. The
runner rejects a FragmentX sample if it cannot confirm that the runtime
loaded, if the requested policy routed no allocations, or if it misses the
workload-specific `--minimum-fragmentx-owned-allocations` floor. Only
allocations served by FragmentX count; system-fallback allocations are
reported separately and excluded. Passing the floor confirms only that the
declared minimum was reached; it does not prove every allocator API was
intercepted. Audit direct allocator and platform-zone APIs for each
application. Because the runner preloads the library into the application
itself, timing and peak RSS remain measured for the target process rather
than a wrapper process.

Example Linux run with the SQLite and Git applications and alternative
allocators installed:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite --executable /usr/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir benchmarks/results/sqlite-linux \
  --backends system,jemalloc,mimalloc --repetitions 5 \
  --allocator-library jemalloc=/path/to/libjemalloc.so \
  --allocator-library mimalloc=/path/to/libmimalloc.so
python3 benchmarks/analyze_external_workload.py \
  benchmarks/results/sqlite-linux

git rev-list --objects <fixed-source-revision> > /tmp/fx-objects.txt
python3 benchmarks/run_external_workload.py \
  --app git-pack --executable /usr/bin/git --repository "$PWD" \
  --input /tmp/fx-objects.txt --git-threads 4 \
  --output-dir benchmarks/results/git-pack-linux \
  --backends system,jemalloc,mimalloc --repetitions 5 \
  --allocator-library jemalloc=/path/to/libjemalloc.so \
  --allocator-library mimalloc=/path/to/libmimalloc.so
```

To include FragmentX default and policy runs, pass its native replacement
library and a policy valid for the workload. Use the exact same application
input and at least five isolated repetitions:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite --executable /usr/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir benchmarks/results/sqlite-fragmentx-linux \
  --backends system,jemalloc,mimalloc,fragmentx-default,fragmentx-policy \
  --repetitions 5 --minimum-fragmentx-owned-allocations 20000 \
  --allocator-library jemalloc=/path/to/libjemalloc.so \
  --allocator-library mimalloc=/path/to/libmimalloc.so \
  --allocator-library fragmentx=/absolute/path/to/libfragmentx_malloc.so \
  --fragmentx-policy /absolute/path/to/sqlite-policy.json
python3 benchmarks/analyze_external_workload.py \
  benchmarks/results/sqlite-fragmentx-linux
```

The runner stores FragmentX's stderr summary in each raw JSON result. Check
output consistency and routing counters before interpreting performance. Use
a policy captured or selected for the same executable build and workload; a
test policy is not evidence of workload optimization.

Capture on Linux uses the exact same application input. The replay command
validates framing, address reuse, realloc transitions, alignment, failed
allocations, unmatched frees and capture loss before accepting a trace. Its
result is an ordered serial replay; even a Git trace with worker thread IDs is
not concurrent replay evidence.

```sh
build/src/cli/fragmentx capture --output git-pack.fxtrace -- \
  /usr/bin/git -C "$PWD" pack-objects --stdout --threads=4 \
  < /tmp/fx-objects.txt > /dev/null
build/src/cli/fragmentx benchmark git-pack.fxtrace --runs 5
python3 benchmarks/summarize_trace_records.py git-pack.fxtrace \
  --output git-pack-record-summary.json
python3 benchmarks/run_trace_replay.py --fragmentx build/src/cli/fragmentx \
  --trace git-pack.fxtrace --output-dir results/git-pack-replay --repetitions 5
python3 benchmarks/analyze_trace_replay.py results/git-pack-replay
```

On macOS, system-allocator runs are possible where the CLI is available.
`DYLD_INSERT_LIBRARIES` may be blocked by SIP or hardened runtime. A missing
FragmentX runtime summary is recorded as a failed sample, not accepted as an
uninstrumented success.
