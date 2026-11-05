# FragmentX 0.3 workload-fidelity checkpoint

The trace exercises a mixed C++ workload and four producer threads that issue
`malloc`, `realloc`, and 64-byte aligned allocations. It was captured through
the Linux loader interposition path and replayed against system malloc and
FragmentX.

- `linux-mixed-workload.fxtrace`: captured 1.2 trace (922,328 bytes).
- `linux-mixed-benchmark.txt`: five serial replay repetitions.
- `linux-mixed-policy.json.report.json`: repeated empirical optimizer run with
  per-metric provenance and no selected candidate.
- `linux-mixed-optimize.txt`: console output from that optimizer run.
- `environment.json`: compiler, OS/container, architecture, build options,
  hashes, and replay configuration.

Reproduce the capture and replay from the repository root inside the Ubuntu
24.04 validation container:

```sh
cmake --build build_linux --target fragmentx fragmentx_benchmark_workload --parallel 4
./build_linux/src/cli/fragmentx capture \
  --output benchmarks/results/fragmentx-0.3/replay.fxtrace -- \
  ./build_linux/benchmarks/fragmentx_benchmark_workload
./build_linux/src/cli/fragmentx benchmark \
  benchmarks/results/fragmentx-0.3/linux-mixed-workload.fxtrace --runs 5
./build_linux/src/cli/fragmentx optimize \
  benchmarks/results/fragmentx-0.3/linux-mixed-workload.fxtrace \
  --output /tmp/fragmentx-policy.json
```

The optimizer report is its own five repetition run: it measured a 90.07
ns/op system baseline. The saved standalone replay file above is a separate
run and reported 98.88 ns/op for system malloc and 298.55 ns/op for
FragmentX. These numbers should not be combined as if they were one run.
The optimizer rejected all four candidates because a serial replay cannot
validate a multithreaded source trace; the report records that reason for each
candidate.

This is validation evidence, not a representative production benchmark. The
captured schedule is not reproduced. This Debug LinuxKit result is not
representative of production, and no speedup is claimed. Validation completed
with 48/48 tests passing on macOS Debug, macOS ASan, Linux Debug, and Linux
TSan. Linux TSan found a ring-buffer slot reuse race during this work; the
consumer now copies the slot type before releasing it, and the full TSan suite
passes with that fix.
