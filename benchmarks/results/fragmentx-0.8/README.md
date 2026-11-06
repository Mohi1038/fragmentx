# FragmentX 0.8 baseline reproduction

These result folders reproduce the FragmentX 0.7 benchmark matrices from the
unchanged `9eb5585914a22231ff5f8a6182917e09d3ad9ec3` Release binaries. They were
run before any 0.8 source changes. The binary SHA-256 values match those recorded
in the 0.7 report.

The matrices use seed 732451, 4,000 operations per worker, five fresh-process
repetitions, thread counts 1, 2, 4, 8, and 16, and all seven 0.7 scenarios.
`baseline-linux-glibc` compares system/glibc, default FragmentX, and policy
FragmentX in the LinuxKit AArch64 container. `baseline-linux-jemalloc` and
`baseline-linux-mimalloc` isolate the alternative allocator comparisons.
`baseline-macos-native` contains the native macOS matrix.

Each folder includes per-process JSON and stdout/stderr, aggregate results, and
environment metadata. Linux results are container measurements, not native
Linux host measurements. Timing methodology and known limitations are
documented in `docs/fragmentx-0.7-report.md`.

Exact reproduction commands:

```sh
# Linux container
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.8/baseline-linux-glibc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.8/baseline-linux-jemalloc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5 --backends system \
  --allocator-library /usr/lib/aarch64-linux-gnu/libjemalloc.so.2
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.8/baseline-linux-mimalloc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5 --backends system \
  --allocator-library /usr/lib/aarch64-linux-gnu/libmimalloc.so.2

# Native macOS
python3 benchmarks/run_real_workloads.py \
  --executable build_macos07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.8/baseline-macos-native \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
```
