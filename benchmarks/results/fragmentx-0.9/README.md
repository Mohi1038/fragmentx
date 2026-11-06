# FragmentX 0.9 — reproduced 0.8 baseline

These four result folders reproduce the final FragmentX 0.8 Release workload
matrices from commit `0c3ac63bbb809ddb96ae12d050197187a0ba4aa8` before any
0.9 source changes. The Linux and macOS executable hashes match the recorded
0.8 hashes (`031ad043...` and `83893b04...`).

The matrix is unchanged from 0.8: seed 732451, five fresh-process repetitions,
4,000 operations per worker, thread counts 1/2/4/8/16, and all seven workloads.
Linux is the Ubuntu 24.04 LinuxKit AArch64 container hosted on Apple M4; macOS
is native arm64 Apple M4. Linux allocator variants are system glibc, jemalloc,
and mimalloc. Each folder contains per-process JSON/stdout/stderr and
environment metadata. These results are a container and host baseline, not a
native Linux server baseline.

The metadata stores each exact executable hash, OS/compiler/build flags, Git
revision, seed, workload parameters, allocator library hash, and command.
`baseline-metadata-component-macos.json` and its text output are the
pre-change metadata microbenchmark baseline. Mac `sample` and Linux `perf`
availability are reported in the 0.9 engineering report.

Exact workload reproduction commands (run before any source changes):

```sh
# Linux validation container
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.9/baseline-linux-glibc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.9/baseline-linux-jemalloc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5 --backends system \
  --allocator-library /usr/lib/aarch64-linux-gnu/libjemalloc.so.2
python3 benchmarks/run_real_workloads.py \
  --executable build_07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.9/baseline-linux-mimalloc \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5 --backends system \
  --allocator-library /usr/lib/aarch64-linux-gnu/libmimalloc.so.2

# Native macOS
python3 benchmarks/run_real_workloads.py \
  --executable build_macos07/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.9/baseline-macos-native \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
```
