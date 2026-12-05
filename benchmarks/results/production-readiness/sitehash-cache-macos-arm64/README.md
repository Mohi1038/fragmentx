# Site-hash cache experiment — macOS arm64

This experiment addresses a profile finding, not an application-level performance claim.

## Environment and source

- macOS 26.5, Apple Silicon arm64, AppleClang 21.0.0.21000101, C++20, Release.
- Before source: `9b5d69d97feb2ecf1e77d11358f176b6457e658f`.
- After source: the same source plus the uncommitted change to `include/fragmentx/capture.hpp` that adds the thread-local site-hash cache.
- Filter: `benchmark_fragmentx_allocator/256/real_time/threads:1`.
- Five independent process invocations per source, 0.1 second minimum benchmark time. Raw JSON is stored as `before-1.json` through `before-5.json` and `after-1.json` through `after-5.json`.

## Results

| Source | Individual ns/op | Median |
|---|---|---:|
| Before | 1077.8, 1077.6, 1081.0, 1075.8, 1077.6 | 1077.6 |
| After | 28.2, 28.2, 32.3, 29.6, 28.9 | 28.9 |

The paired geometric reduction is 36.7× (95% Student-t interval 34.2–39.2× over log ratios; pair order is the run number).

A same-build five-repetition run (`fragmentx-0.8-sitehash-cache.json`) measured system malloc at 16.6 ns/op median and FragmentX at 28.2 ns/op median. The before/after ratio is a microbenchmark result only. No external application result has yet been rerun after this change.

## Profile evidence

The pre-change sample is `fragmentx-fragmentx-allocator.sample.txt`; the post-change sample is `fragmentx-sitehash-cache.sample.txt`. Before the change, the call tree put 3,049 of 4,270 main-thread samples under `dladdr()` and dyld symbol lookup from `site_hash_from_address()`. Afterward, `dladdr()` is absent from the sampled tree; samples include `do_allocate`, `MetadataStore::insert`, `MetadataStore::take`, and allocator bookkeeping. macOS `/usr/bin/sample` is statistical call-stack evidence, not hardware counters.

The system allocator sample and its benchmark JSON are included for context. CPU frequency and thread-affinity warnings from Google Benchmark are expected on this macOS host; they affect reported metadata/frequency estimation, not the wall-clock measurements.

## Reproduction

Configure and build the baseline source:

```sh
git worktree add --detach /tmp/fragmentx-sitehash-baseline 9b5d69d97feb2ecf1e77d11358f176b6457e658f
cmake -S /tmp/fragmentx-sitehash-baseline -B /tmp/fragmentx-sitehash-baseline/build-release \
  -DCMAKE_BUILD_TYPE=Release -DFRAGMENTX_BUILD_TESTS=OFF \
  -DFRAGMENTX_BUILD_BENCHMARKS=ON -DFRAGMENTX_BUILD_EXAMPLES=OFF
cmake --build /tmp/fragmentx-sitehash-baseline/build-release --parallel 4
```

For each source, execute five fresh processes, storing output with a unique `--benchmark_out` path:

```sh
build/benchmarks/fragmentx_benchmarks \
  --benchmark_filter='benchmark_fragmentx_allocator/256/real_time/threads:1$' \
  --benchmark_min_time=0.1s --benchmark_format=json \
  --benchmark_out=/tmp/run-N.json
```

The after profile used:

```sh
FRAGMENTX_PROFILE_SECONDS=4 bash benchmarks/profile_macos.sh \
  build_prod_profile_macos/benchmarks/fragmentx_benchmarks \
  /tmp/fragmentx-sitehash-cache \
  'benchmark_fragmentx_allocator/256/real_time/threads:1$'
```

The profile scripts generated the two retained sample files. Results must be reproduced on Linux and in multi-callsite and application workloads before treating this fast path as validated for release.
