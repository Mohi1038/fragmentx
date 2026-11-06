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

## 0.10 real-application experiment reproduction

The retained final app matrices are `app-sqlite-linuxkit-verified`,
`app-git-pack-linuxkit-verified`, `app-sqlite-macos-verified`, and
`app-git-pack-macos-system`. LinuxKit app runner metadata records source
revision `e1ffdc81261cefa6666a47e6b3c89f4f4617967d` and `source_dirty=false`;
the final additive realloc instrumentation hook landed afterward and does not
change the external app runner or allocator. App binary/library hashes and
invocation arguments are in each directory's `metadata.json`. SQLite input is
`benchmarks/workloads/sqlite_mixed_lifetimes.sql`; Git input is the retained
`git-rev-list-0.9.txt` object list and fixed repository revision.

Inside the LinuxKit container, with the repository mounted at `/src` and the
same allocator libraries installed, reproduce the app matrices with:

```sh
python3 benchmarks/run_external_workload.py \
  --app sqlite --executable /usr/bin/sqlite3 \
  --input benchmarks/workloads/sqlite_mixed_lifetimes.sql \
  --output-dir benchmarks/results/fragmentx-0.10/app-sqlite-linuxkit-verified \
  --backends system,jemalloc,mimalloc \
  --allocator-library jemalloc=/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/lib/aarch64-linux-gnu/libmimalloc.so.2 \
  --repetitions 5

python3 benchmarks/run_external_workload.py \
  --app git-pack --executable /usr/bin/git \
  --input benchmarks/results/fragmentx-0.10/git-rev-list-0.9.txt \
  --repository . --git-threads 4 \
  --output-dir benchmarks/results/fragmentx-0.10/app-git-pack-linuxkit-verified \
  --backends system,jemalloc,mimalloc \
  --allocator-library jemalloc=/lib/aarch64-linux-gnu/libjemalloc.so.2 \
  --allocator-library mimalloc=/lib/aarch64-linux-gnu/libmimalloc.so.2 \
  --repetitions 5
```

The SQLite binary path differs on the native macOS host; use the exact path
recorded in `app-sqlite-macos-verified/metadata.json`. The native macOS Git
system-only command is likewise recorded in its metadata. The final validated
captures are `captures-linuxkit-final/sqlite.fxtrace` and
`captures-linuxkit-final/git-pack.fxtrace`. They were captured with the
FragmentX `capture` command and are accepted only after trace validation and
zero loss-counter checks. The two traces are captured from LinuxKit processes,
not native Linux.

For each captured trace, the replay reproduction on a host is:

```sh
python3 benchmarks/run_trace_replay.py \
  --fragmentx build_010_dev_macos/src/cli/fragmentx \
  --trace benchmarks/results/fragmentx-0.10/captures-linuxkit-final/sqlite.fxtrace \
  --output-dir benchmarks/results/fragmentx-0.10/replay-sqlite-linuxkit-trace-on-macos \
  --repetitions 5 --runs-per-process 5
```

Use `build_010_dev_linux/src/cli/fragmentx` and the matching LinuxKit output
directory for the container replay. The retained per-process stdout/stderr, JSON summaries and
paired analyses are the source for the report tables. Replay executes the
allocation lifetime sequence serially; it does not reproduce the Git worker
schedule or app execution. Do not interpret it as application timing or RSS.

The macOS profile was collected with `/usr/bin/sample` against the Git trace
replay benchmark; raw stacks are retained in `profiles/`. The samples are
inclusive stacks, not additive component times. Hardware counters were not
available in the recorded environments.

## Final validation logs

The `test-{debug,release,asan,tsan,ubsan}-{macos,linuxkit}-final.txt` files
record final 69/69 CTest results. LinuxKit means the same Apple-hosted
container described above. The earlier `test-baseline-*` files record the
pre-edit 0.9 result of 67/67.
