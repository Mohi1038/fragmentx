# Git pack with a 16 MiB default region

This is an experimental configuration study, not a release setting. The
candidate was built from source revision `f718dfa122627bb4db5330a56dfadf5f90e2a8d7`
with exactly one source change: `Config::region_size` changed from 64 MiB to
16 MiB. The source was dirty for the candidate run; see `region-size-16MiB.patch`.
The 64 MiB control was built from the same revision with a clean tree. Both
used GCC 13.3 Release (`-O3 -DNDEBUG`) in Ubuntu 24.04 arm64 Docker Desktop on
Apple Silicon. Workload and backend order were the fixed 18,737-object Git pack
input, five fresh processes per backend, with output pack validation.

The 16 MiB run used a 20,000 FragmentX-owned allocation sanity floor because
its default backend did not meet the prior 25,000 floor. The original
25,000-floor rejection is preserved separately under
[`git-pack-region16-floor25k-rejection/`](../git-pack-region16-floor25k-rejection/).
This lower floor does not make allocator coverage equivalent to the 64 MiB
control.

## Results

| FragmentX mode | 64 MiB median RSS | 16 MiB median RSS | RSS ratio, 16/64 (95% CI) | Paired latency ratio, 16/64 (95% CI) |
|---|---:|---:|---:|---:|
| Default | 112.8 MiB | 64.7 MiB | 0.574 (0.574–0.574) | 1.009 (0.987–1.031) |
| Top-site policy | 108.1 MiB | 60.0 MiB | 0.556 (0.556–0.556) | 0.996 (0.963–1.030) |

These paired t intervals use log ratios across five same-index process
repetitions. `getrusage` peak RSS is coarse in this container, so the zero
width of the RSS intervals reflects repeatable page-level values, not high
precision.

| Git metric | 64 MiB | 16 MiB |
|---|---:|---:|
| Default allocations served by FragmentX | 25,858 / 80,488 (32.1%) | 23,426 / 80,489 (29.1%) |
| Default system-fallback share | 67.9% | 70.9% |
| Policy allocations served by FragmentX | 51,069 / 80,490 (63.5%) | 48,600 / 80,490 (60.4%) |
| Policy system-fallback share | 36.6% | 39.6% |
| Default active region capacity | 96 MiB | 24 MiB |
| Policy active region capacity | 224 MiB | 152 MiB |
| Pack output | 8,044,018 bytes, identical hashes | 8,044,018 bytes, identical hashes |

The smaller region reduced Git RSS by about 48 MiB without a clear latency
change. Default mode served 2,432 fewer allocations and failed the old
25,000-owned-allocation gate. Policy mode served 2,469 fewer allocations; its
explicit policy arena sizes mean total active region capacity remains 152 MiB.
Both modes still used substantially more RSS than system malloc (64.7 vs 40.6
MiB default; 60.0 vs 40.6 MiB policy).

This is a useful memory/coverage tradeoff, not a general improvement. The
runtime fell back more often, and the reduction did not make Git's memory use
competitive with system malloc. Do not change the default solely from this
result. A multi-region/reclamation design or a clearly named opt-in memory
profile requires additional correctness and workload validation.

## Reproduction

Apply the included one-line patch to the clean control source, then configure
the Release build:

```sh
git apply region-size-16MiB.patch
cmake -S . -B build_region16 -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=OFF -DFRAGMENTX_BUILD_BENCHMARKS=OFF \
  -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build build_region16 --target fragmentx_malloc --parallel 4
```

Then run the same workload command documented in the metadata and per-process
JSON in this directory. The paired raw control is in
[`git-pack-region64-current/`](../git-pack-region64-current/). Both directories
include environment and library hashes, output validation, and paired analysis.
