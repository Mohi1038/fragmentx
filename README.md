<div align="center">

# FragmentX

### Capture real allocation behavior. Test allocator policies. See what the evidence says.

[![CI](https://github.com/Mohi1038/fragmentx/actions/workflows/ci.yml/badge.svg?branch=fragmentx-0.11)](https://github.com/Mohi1038/fragmentx/actions/workflows/ci.yml)
[![Latest prerelease](https://img.shields.io/github/v/release/Mohi1038/fragmentx?include_prereleases&label=preview)](https://github.com/Mohi1038/fragmentx/releases)
[![MIT License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**FragmentX is an experimental C++20 toolkit for studying memory allocation in applications.** It captures allocation traces, analyzes workload patterns, empirically evaluates allocator policies, and can run eligible programs with its allocator runtime.

![FragmentX workflow: capture, analyze, replay, compare, and optionally run a policy](docs/assets/fragmentx-workflow.gif)

*An explanatory animation of the workflow—not a live benchmark or a claim that a policy improves performance.*

</div>

> [!WARNING]
> **Experimental preview — not production-ready.** Do not use FragmentX as a general-purpose or system-wide allocator replacement for production services. Tested workloads show substantial RSS overhead in some cases, incomplete allocator interception for some applications, and no general performance advantage. Evaluate only on disposable workloads, verify application output, and keep an easy way to run without FragmentX.

## What it does

FragmentX is built to answer a practical question: **does a workload-specific allocation policy measurably help this application?**

It brings together five pieces:

- **Capture:** record eligible allocation, free, and realloc calls from a process, or add instrumentation to code you build.
- **Workload analysis:** summarize sizes, allocation sites, lifetimes, alignments, and fragmentation indicators.
- **Policy experiments:** replay a validated ordered trace against the system allocator and FragmentX policy candidates, measuring allocator-call latency and allocator-reported memory metrics.
- **Runtime:** provide arenas, size classes, ownership tracking, and policy routing for supported targets.
- **CLI:** inspect the environment, capture and analyze traces, compare policies, and launch a test process with FragmentX.

FragmentX does **not** guarantee that its optimizer finds a valid policy, that a captured trace reproduces a concurrent application's schedule, or that a policy improves the original application. Measurements and limitations belong beside every result.

## The workflow

![FragmentX architecture from application capture through trace analysis and policy evaluation to an optional runtime launch](docs/assets/fragmentx-architecture.svg)

1. **Capture** an eligible application or instrument allocation sites in a build you control.
2. **Analyze** the `.fxtrace` file to understand the recorded workload.
3. **Generate and evaluate** candidate policies through serial trace replay. The optimizer selects a policy only when its measured candidate meets configured constraints and objective requirements.
4. **Inspect and compare** the result. A trace replay is a controlled allocator experiment; it does not run the original application's computation.
5. **Optionally launch** a disposable application process with a policy using `fragmentx run`. Check the runtime summary to confirm allocations were routed, and independently check application correctness and coverage.

## How allocation routing works

![Allocation request routing through policy arenas, default arenas, ownership metadata, and foreign-pointer forwarding](docs/assets/fragmentx-allocation-flow.svg)

The runtime tracks which allocator owns each returned pointer. A later free or realloc is sent to that owner; pointers allocated outside FragmentX are forwarded to the system allocator. This ownership check is part of the replacement design, but it does not make every allocator API or application configuration interceptable.

## Quick start

### Build and test

Requirements: CMake 3.21+, a C++20 compiler, and the platform's standard build tools. Tests fetch GoogleTest during configuration if it is not already installed.

```sh
git clone --branch v0.11.0 https://github.com/Mohi1038/fragmentx.git
cd fragmentx
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The CLI is `build/src/cli/fragmentx` with the default CMake layout. Define a short shell variable for the examples below:

```sh
FX=build/src/cli/fragmentx
$FX doctor
```

### Capture and inspect a workload

```sh
$FX capture --output workload.fxtrace -- ./your_program --some-input
$FX analyze workload.fxtrace --json
$FX report workload.fxtrace --format html --output workload-report.html
```

Process capture uses the platform loader and only sees calls through intercepted allocation interfaces. If injection is unavailable, use the instrumentation API in [`include/fragmentx/instrumentation.hpp`](include/fragmentx/instrumentation.hpp) and rebuild the target. See the [platform support guide](docs/platform-support.md).

### Evaluate a policy

```sh
$FX optimize workload.fxtrace --output candidate-policy.json
$FX benchmark workload.fxtrace --runs 5
$FX benchmark workload.fxtrace --policy candidate-policy.json --runs 5
$FX policy inspect candidate-policy.json
```

Optimization can reject all candidates when none meets its configured constraints. Replay is serial: it does not reproduce thread overlap, scheduler decisions, application computation, or lock contention. Do not treat replay output as application-level performance evidence.

Only continue with the policy commands below if `optimize` succeeds and writes the policy file. If all candidates are rejected, use the report to understand why; do not apply an unvalidated policy.

### Run a disposable application with the runtime

```sh
$FX run --summary -- ./your_program --some-input
$FX run --policy candidate-policy.json --summary -- ./your_program --some-input
```

This changes allocation behavior inside the child process. Start with a small disposable input, compare its output to a normal run, and read the summary's FragmentX allocation and fallback counts. A successful launch handshake only proves the runtime loaded; it does not prove complete allocator coverage. Ordinary execution without `fragmentx run` is the rollback path. The [operations guide](docs/operations.md) covers safe evaluation and recovery.

## Platform support

| Platform | Current capability | Important limits |
|---|---|---|
| Linux | `LD_PRELOAD` capture and allocator replacement for eligible dynamically linked programs | Static binaries, secure-execution programs, custom allocators, or un-interposed entry points can bypass the shim. Hosted Ubuntu CI passes; application performance was measured in an arm64 container, not on native Linux hardware. |
| macOS | `DYLD_INSERT_LIBRARIES` capture and replacement for eligible, non-protected processes | SIP and hardened runtime can block injection. Direct allocator-zone calls such as `malloc_zone_malloc` are not interposed. |
| Windows | Shared analysis/runtime components and instrumented capture API | No native process injection or allocator replacement backend; no native Windows validation. |

See [platform support](docs/platform-support.md) and the [0.11 implementation report](docs/fragmentx-0.11-report.md) for the exact interposed APIs and test matrix.

## Performance evidence

FragmentX makes no universal speed or memory-efficiency claim. The latest five-process SQLite and Git comparisons were run in an Ubuntu 24.04 arm64 Docker container hosted on Apple Silicon. Paired intervals for Git latency are wide, and FragmentX retained substantially more RSS in both workloads.

| Workload | FragmentX default wall time vs system malloc | FragmentX default peak RSS vs system malloc | Reading |
|---|---:|---:|---|
| SQLite workload | 1.03× (95% CI 0.88–1.19) | 1.35× | Timing is compatible with parity in this run; RSS was about 35% higher. |
| Git pack workload | 0.96× (95% CI 0.52–1.79) | 2.78× | Timing is inconclusive; RSS was about 2.8× higher. |

These are workload-specific container results, not native Linux hardware evidence or a ranking of allocators. Policy mode was slower for SQLite in the same session; neither result demonstrates a general improvement. Raw data, system details, commands, uncertainty intervals, and fallback counts are in the [production-readiness report](docs/production-readiness-report.md).

## Release status

[`v0.11.0`](https://github.com/Mohi1038/fragmentx/releases/tag/v0.11.0) is an **experimental source prerelease**. CI checks builds and tests on hosted Ubuntu and macOS runners; it does not certify production performance, complete allocator coverage, or native Linux hardware behavior. No prebuilt binary packages are provided.

## Documentation

- [Platform support and interposition limits](docs/platform-support.md)
- [Safe evaluation, disabling, and failure recovery](docs/operations.md)
- [Production-readiness plan and release gates](docs/production-readiness-plan.md)
- [Production-readiness report and benchmark evidence](docs/production-readiness-report.md)
- [0.11 implementation report](docs/fragmentx-0.11-report.md)
- [Empirical replay metrics and limitations](docs/empirical-optimization.md)
- [Benchmark methodology](benchmarks/README.md)

## Contributing

Start with a reproducible workload and a specific correctness or measurement question. Run the test suite on your target, preserve raw benchmark data and environment details, and report regressions alongside improvements. See [GitHub Issues](https://github.com/Mohi1038/fragmentx/issues) for discussion.

## License

FragmentX is licensed under the [MIT License](LICENSE). Review third-party dependency licenses before redistributing a build.
