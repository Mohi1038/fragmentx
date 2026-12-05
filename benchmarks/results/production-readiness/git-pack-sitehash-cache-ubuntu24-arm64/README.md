# Git pack after the site-hash cache

- Source revision: `b124cf00b87c96527f46f14f143f6fcc310c5392` (contains the cache implementation from `e1bf7026`).
- Environment: Ubuntu 24.04 arm64 in Docker Desktop on Apple Silicon; glibc 2.39; GCC 13.3; Release `-O3 -DNDEBUG`.
- Workload: the same fixed object-ID list and `/src` repository as the earlier ownership-gated dataset, `git pack-objects --stdout --threads=1`, five fresh processes per backend.
- Backends: system malloc, jemalloc 5.3.0, mimalloc 2.1.2, FragmentX default, and the same observed-top-site policy. FragmentX-owned floor: 25,000.

## Results

Paired comparison is against system malloc in this same run:

| Backend | Median wall time | Paired ratio (95% CI) | Median peak RSS | RSS ratio |
|---|---:|---:|---:|---:|
| system | 2735.6 ms | 1.00 | 40.6 MiB | 1.00 |
| jemalloc | 2334.6 ms | 0.84 (0.51–1.39) | 64.4 MiB | 1.56 |
| mimalloc | 2329.1 ms | 0.96 (0.44–2.12) | 50.4 MiB | 1.24 |
| FragmentX default | 2576.0 ms | 0.96 (0.52–1.79) | 112.8 MiB | 2.78 |
| FragmentX policy | 2777.8 ms | 0.97 (0.52–1.84) | 108.1 MiB | 2.66 |

Each backend produced an identical validated 8,044,018-byte pack. FragmentX default intercepted 25,858 of 80,488 attempts (67.9% system fallback); policy mode intercepted 51,069 of 80,489 (36.6% fallback) and policy-routed 24,290. End-of-process reported metadata memory was about 1 MiB; this does not explain the 72 MiB peak RSS gap versus system malloc. The wide latency intervals mean this run does not establish a runtime winner. The earlier ownership-gated run measured system Git at 1013 ms; current runs are much slower across all backends, so do not treat cross-run ratios as causal cache effects. Repeat under stable native Linux conditions and investigate host/container load and RSS before release conclusions.

## Reproduction

The complete command, environment metadata, per-process raw JSON, pack validation, output consistency and paired analysis are retained in this directory. Re-run:

```sh
python3 benchmarks/run_external_workload.py \
  --app git-pack --executable /usr/bin/git \
  --input benchmarks/results/production-readiness/inputs/git-pack-objects-18600085.txt \
  --repository . --git-threads 1 --output-dir /tmp/git-pack-sitehash-cache \
  --backends system,jemalloc,mimalloc,fragmentx-default,fragmentx-policy \
  --allocator-library jemalloc=/usr/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/usr/lib/aarch64-linux-gnu/libmimalloc.so.2.1 \
  --allocator-library fragmentx=/absolute/path/to/libfragmentx_malloc.so \
  --fragmentx-policy benchmarks/results/production-readiness/inputs/git-pack-ubuntu24-arm64-policy.json \
  --repetitions 5 --minimum-fragmentx-owned-allocations 25000
```
