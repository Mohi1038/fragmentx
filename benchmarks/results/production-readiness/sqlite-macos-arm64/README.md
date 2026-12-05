# macOS arm64 SQLite allocator coverage investigation

This directory preserves a five-process Homebrew SQLite 3.51.2 comparison and
a longer call-tree sample made on native macOS 26.5 arm64. The five-run
comparison's SQL output and database hashes match across system malloc and
FragmentX preload. The values must not be interpreted as an allocator
performance comparison: the 400,000-row profile shows SQLite calling
`malloc_zone_malloc` / `_malloc_zone_malloc_instrumented_or_legacy` directly,
while FragmentX's `malloc` interposition reports only 151 allocations. The
preload therefore does not own all of SQLite's allocator traffic.

`profile/sqlite-400k-profile.sql` is the original workload with its recursive
row limit changed from 20,000 to 400,000 for sampling duration. The two
`sample` files were collected at 1 ms intervals for up to 5 seconds from the
system and FragmentX processes. `fragmentx-runtime-summary.txt` contains the
matching runtime counters. These are diagnostic call trees, not hardware
counter profiles or statistically comparable timing runs.

The old five-run comparison was made before the runner required a coverage
floor. Reproduce the current rejection check from the repository root with:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite \
  --executable /opt/homebrew/opt/sqlite/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir /tmp/fragmentx-sqlite-macos-coverage-gate \
  --backends system,fragmentx-default \
  --repetitions 5 \
  --allocator-library fragmentx="$PWD/build_011_release_macos/src/runtime/libfragmentx_malloc.dylib" \
  --minimum-fragmentx-owned-allocations 1000
```

The current runner is expected to stop at FragmentX repetition 1 and preserve
its raw JSON record, because this workload reports only 151 FragmentX
allocations. A deliberate nonzero exit is the expected result.

Homebrew jemalloc and mimalloc were not installed on this machine. The short
run's exact application, library, runner and input hashes are recorded in
`metadata.json`.
