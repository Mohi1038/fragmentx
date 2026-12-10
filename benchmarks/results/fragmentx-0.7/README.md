# FragmentX 0.7 raw evaluation data

The 0.6 checkpoint is commit `43ea500` and its measurements are in
[`fragmentx-0.6`](../fragmentx-0.6/README.md). The 0.7 benchmark executable
source is recorded by commit `843ce4d` (the later runner metadata and report
commits do not change the benchmark workload); each `metadata.json` records its
own executable SHA-256 and Git revision.

The Linux Release executable hash is
`044b589caa85380b6b05a7f6f10507a90b025e93cc13c188d34f1bee2e27ca12`; the
native macOS Release executable hash is
`4f15b0cb809563db5d883ab478a02e1850c711e47d8dfbaf8620836e0a6de6ef`.

## Reproduce the matrices

Build a Release executable with the benchmark option enabled, then run the
process runner:

```sh
cmake -S . -B build-real -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=ON \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build-real --target fragmentx_real_workload fragmentx --parallel 4
python3 benchmarks/run_real_workloads.py \
  --executable build-real/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/my-run \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
```

The Linux allocator variants were run with the same executable and matrix, with
`--backends system --allocator-library <shared-library>` for each allocator.
The recorded container libraries are jemalloc `5.3.0-2build1` and mimalloc
`2.1.2+ds-2`. The source runner rotates backend order across repetitions for
the three-way comparisons. Each row is a fresh process with a fixed workload
seed. There is no warm-up: first-use costs are included. Timing runs were not
CPU-pinned.

`linux-container-glibc-registry/`, `linux-container-jemalloc-registry/`, and
`linux-container-mimalloc-registry/` contain the LinuxKit-on-Apple-Silicon
results. `macos-native-registry/` contains native Darwin results. Each folder
has `results.json`, per-process JSON, stdout/stderr captures, and
`metadata.json`. The Linux result is a container measurement, not a native
Linux-machine result.

## Workload definitions and measurement scope

- `churn`: immediate allocation/use/free, with sizes distributed over small
  and medium requests.
- `mixed`: mixed sizes and a bounded 128-object live set per worker.
- `lifetimes`: three of four objects are freed after four subsequent requests;
  the fourth lives until workload end. They use distinct site IDs.
- `cross_thread`: each producer allocates a batch, a barrier hands the batch to
  the next worker, and that different thread frees it. For 4000 requested ops,
  3840 allocations per worker are replayed because batches have 256 objects.
- `bursty`: object count grows between bursts; a burst frees 90% of its live
  set and retains the rest.
- `phase`: request sizes shift across small, medium, and large distributions
  over twelve phases.
- `thread_lifecycle`: four generations of worker threads share one allocator;
  each generation joins before the next is created. At 16 workers this creates
  64 cache objects before allocator destruction.

`system` uses the platform allocator. `default` uses FragmentX without an
allocation policy. `policy` uses the existing adaptive-size-class candidate
generator fed by the deterministic scenario request histogram. Policy
generation is outside the timed workload.

The operation latency fields use a steady-clock interval around each API call
and include timer overhead. Throughput wall time includes worker construction,
join, barriers, and sample bookkeeping. `peak_rss_bytes_measured` is the
process-wide high-water RSS. Current RSS is sampled immediately before and
after allocator destruction. FragmentX region bytes are mapped virtual ranges;
the corresponding unmap count at destruction is exact, while the RSS delta is
the observed process-resident change. FragmentX internal slack is derived from
the configured size-class table; system slack uses the platform allocator's
usable-size API. Metadata bytes are reported by FragmentX's metadata table.

The allocator API does not report cached block bytes or free-list bytes. The
registered cache-object count is now measured. The runner also records a
conservative 9 MiB-per-cache capacity estimate; deriving the actual class
payload limits gives about 5.37 MiB plus bookkeeping. Total cache capacity
therefore has no process-wide bound if an allocator sees an unbounded number
of worker threads. External fragmentation and physical pages returned during
the workload are unavailable. The RSS-before/after-destruction difference is
not an allocator-only page counter.

## Captured traces

- `captured-trace.fxtrace`: Linux interposition capture of the included
  multithreaded C++ workload; the CLI analyzed it as 8,758 allocations, 8,364
  frees, 10 live-at-exit objects, and 5 observed threads.
- `captured-trace-macos.fxtrace`: raw macOS interposition capture of the same
  workload. The parser rejected it with `Realloc result address is already
  live`; it is retained as a failed-validation sample, not used in the
  benchmark comparisons.
- `captured-fragmentx-doctor-macos.fxtrace`: successful native macOS capture
  and analysis of `fragmentx doctor` (6 allocations, 0 frees, all live at
  process exit). This is a valid but very small application trace.

The Linux capture is a project workload fixture, not an independent production
application. The multithreaded performance results come from live concurrent
workers, not serial trace replay.
