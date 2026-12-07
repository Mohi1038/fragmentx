# SQLite with the 64 MiB default region (contemporaneous control)

Clean-source control for the 16 MiB region-size experiment. It uses source
revision `f718dfa122627bb4db5330a56dfadf5f90e2a8d7`, Ubuntu 24.04 arm64 in
Docker Desktop on Apple Silicon, GCC 13.3 Release, the committed mixed-lifetime
SQL input, and five fresh process runs per backend. The metadata and raw records
retain input, executable, allocator-library and build details.

| Backend | Median time | Peak RSS | Paired ratio vs system (95% CI) |
|---|---:|---:|---:|
| system | 27.6 ms | 17.0 MiB | 1.00 |
| FragmentX default | 32.7 ms | 22.9 MiB | 1.122 (0.967–1.300) |
| FragmentX policy | 30.9 ms | 24.9 MiB | 1.075 (0.986–1.173) |

SQLite output and database hashes match across backends and repetitions. This
is a container result, not native Linux hardware evidence.
