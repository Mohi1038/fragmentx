# SQLite after the site-hash cache

- Source revision: `b124cf00b87c96527f46f14f143f6fcc310c5392` (contains the cache implementation from `e1bf7026`).
- Environment: Ubuntu 24.04 arm64 in Docker Desktop on Apple Silicon; glibc 2.39; GCC 13.3; Release `-O3 -DNDEBUG`.
- Workload: the same committed `sqlite_mixed_lifetimes.sql` input as the earlier ownership-gated dataset, five fresh processes per backend, one isolated application process per run.
- Backends: system malloc, jemalloc 5.3.0, mimalloc 2.1.2, FragmentX default, and the same observed-top-site policy. FragmentX-owned floor: 20,000.

## Results

Paired comparison is against system malloc in this same run:

| Backend | Median wall time | Paired ratio (95% CI) | Median peak RSS | RSS ratio |
|---|---:|---:|---:|---:|
| system | 58.6 ms | 1.00 | 17.1 MiB | 1.00 |
| jemalloc | 62.5 ms | 1.01 (0.81–1.26) | 19.9 MiB | 1.16 |
| mimalloc | 61.6 ms | 0.94 (0.75–1.17) | 17.1 MiB | 1.00 |
| FragmentX default | 63.3 ms | 1.03 (0.88–1.19) | 23.0 MiB | 1.35 |
| FragmentX policy | 69.9 ms | 1.23 (1.02–1.49) | 25.1 MiB | 1.47 |

Both FragmentX modes served all 24,820 allocation attempts with no system fallback; the policy routed 24,780. Outputs and database hashes matched across all repetitions. Reported metadata memory is 3,263,552 bytes default and 3,206,208 bytes policy. The older ownership-gated baseline run measured system SQLite at 26.0 ms; its environment/run conditions differ enough that a causal before/after speedup is not claimed. This current comparison shows default timing is statistically compatible with system timing while RSS remains 35% higher; the policy run is slower in this small workload.

## Reproduction

The full command, source/build metadata, per-process JSON, output consistency record and paired analysis are retained in this directory. Re-run:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite --executable /usr/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir /tmp/sqlite-sitehash-cache \
  --backends system,jemalloc,mimalloc,fragmentx-default,fragmentx-policy \
  --allocator-library jemalloc=/usr/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/usr/lib/aarch64-linux-gnu/libmimalloc.so.2.1 \
  --allocator-library fragmentx=/absolute/path/to/libfragmentx_malloc.so \
  --fragmentx-policy benchmarks/results/production-readiness/inputs/sqlite-ubuntu24-arm64-policy.json \
  --repetitions 5 --minimum-fragmentx-owned-allocations 20000
```
