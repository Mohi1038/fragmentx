# FragmentX 0.10 experiment artifacts

The `baseline-reproduced-*` folders are fresh Release reproductions of
0.9 source commit `d3cedec615dbbc319fc2096e23d340d740525589`, built before
any source modifications on branch `fragmentx-0.10`. Each folder contains
one JSON result and stdout/stderr pair per fresh process, plus the runner's
environment/configuration metadata. There are 5 repetitions for each of 7
scenarios, 5 worker counts, and 3 backends (cross-thread workload omits 1
worker). Seed: `732451`; 4,000 operations per worker; backend order rotates.

| Host | Native status | Compiler | Benchmark executable SHA-256 |
|---|---|---|---|
| macOS 26.5, Darwin 25.5, arm64 Apple M4 | Native | AppleClang 21.0.1, Release `-O3 -DNDEBUG` | `d96301734217cc9846b53977a809fd1570731ea6de18ca8965d70187ed4644d9` |
| Ubuntu 24.04, LinuxKit 6.10.14, AArch64, Docker on Apple M4 | Container; **not native Linux** | GNU 13.3.0, Release `-O3 -DNDEBUG` | `45e2c58903f82992162f00aaf202acd5ebda9c169b246ace9c61ccd9c0d9b1ff` |

The corresponding 0.9 Release test logs are
`test-baseline-macos-release.txt` and `test-baseline-linuxkit-release.txt`;
both report 67/67 passing tests. These are correctness baselines, not proof
that all behavior is production ready.

## Reproduction

On native macOS, at the recorded source revision:

```sh
cmake -S . -B build_010_baseline_macos -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON -DFRAGMENTX_BUILD_BENCHMARKS=ON \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build_010_baseline_macos --parallel 4
ctest --test-dir build_010_baseline_macos --output-on-failure
python3 benchmarks/run_real_workloads.py \
  --executable build_010_baseline_macos/benchmarks/fragmentx_real_workload \
  --output-dir benchmarks/results/fragmentx-0.10/baseline-reproduced-macos \
  --threads 1,2,4,8,16 --ops 4000 --repetitions 5
```

The same CMake and runner commands ran inside
`fragmentx-linux-validation`, with `/src` mounted to this checkout and output
folder `baseline-reproduced-linuxkit`.

The runner has no warm-up or CPU pinning. API latency includes clock overhead;
wall time includes worker startup/join, synchronization, and sample
bookkeeping. RSS uses per-process `getrusage` peak. Use the raw per-process JSON
for comparisons; do not infer application performance from these in-repository
controls. The source revision and executable hash are in each `metadata.json`.
