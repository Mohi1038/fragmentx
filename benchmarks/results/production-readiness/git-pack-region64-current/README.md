# Git pack with the 64 MiB default region (contemporaneous control)

Clean-source control for the 16 MiB region-size experiment. It uses source
revision `f718dfa122627bb4db5330a56dfadf5f90e2a8d7`, Ubuntu 24.04 arm64 in
Docker Desktop on Apple Silicon, GCC 13.3 Release, the fixed 18,737-object
input, and five fresh process runs per backend. Its input, runner, build,
allocator-library hashes, output validation, raw records and paired analysis
are included here.

| Backend | Median time | Peak RSS | Paired ratio vs system (95% CI) |
|---|---:|---:|---:|
| system | 924.6 ms | 40.6 MiB | 1.00 |
| FragmentX default | 1063.2 ms | 112.8 MiB | 1.155 (1.117–1.195) |
| FragmentX policy | 997.4 ms | 108.1 MiB | 1.106 (1.038–1.178) |

Both FragmentX modes pass the 25,000-owned-allocation sanity floor. The default
owns 25,858 allocations (67.9% fallback); policy owns 51,069 (36.6% fallback).
All pack outputs are identical and validated. This is a container result, not
native Linux hardware evidence.
