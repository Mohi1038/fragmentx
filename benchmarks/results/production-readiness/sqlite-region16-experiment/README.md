# SQLite under 16 MiB default-region configuration

This is the SQLite half of the experimental 16 MiB region-size study. The
candidate source is commit `f718dfa122627bb4db5330a56dfadf5f90e2a8d7` plus the
one-line `Config::region_size` patch preserved in
[`git-pack-region16-experiment/region-size-16MiB.patch`](../git-pack-region16-experiment/region-size-16MiB.patch).
The clean 64 MiB control is in
[`sqlite-region64-current/`](../sqlite-region64-current/). Both used Ubuntu
24.04 arm64 Docker Desktop on Apple Silicon, GCC 13.3 Release, the same SQL
script, five fresh processes per backend, and identical SQLite output/database
checks.

## Results

System SQLite peak RSS was 17.0 MiB in both configurations. FragmentX default
median RSS was 22.9 MiB with 64 MiB regions and 22.9 MiB with 16 MiB regions;
the policy mode was 24.9 and 25.0 MiB respectively. The SQLite process used
about 13.7 MiB of bump cursor in either configuration, so the 64 MiB general
region was not exhausted. Shrinking its capacity did not improve this
workload's RSS.

The paired 16/64 latency ratio was 1.142 (95% CI 0.987–1.321) for default and
1.193 (1.134–1.254) for policy. System timing itself changed by 12.2% between
the sequential run groups, which limits causal interpretation of the policy
ratio. Do not generalize this result beyond the measured workload. Both
FragmentX modes handled all 24,820 allocation attempts without system
fallback; outputs and databases were identical.

Raw per-process records, clean/dirty source metadata, output hashes and paired
analysis are saved in this directory and the 64 MiB control directory.
