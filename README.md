# FragmentX

**A workload-driven memory allocator research toolkit.**

[![CI](https://github.com/Mohi1038/fragmentx/actions/workflows/ci.yml/badge.svg?branch=fragmentx-0.11)](https://github.com/Mohi1038/fragmentx/actions/workflows/ci.yml)
[![Preview](https://img.shields.io/github/v/release/Mohi1038/fragmentx?include_prereleases&label=preview)](https://github.com/Mohi1038/fragmentx/releases)
[![MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

FragmentX captures allocation behavior, analyzes workload patterns, and measures allocator policies through trace replay. An optional runtime can route eligible application allocations through FragmentX arenas.

**Current release:** [0.11.0 experimental preview](https://github.com/Mohi1038/fragmentx/releases/tag/v0.11.0)

> [!WARNING]
> **Not production-ready.** Tested workloads show substantial RSS overhead in some cases, incomplete interception for some applications, and no general performance advantage. Use only with disposable workloads, verify application output and allocator coverage, and keep a normal launch path available.

## System overview

The isometric map follows an allocation workload from capture to optional runtime use. Candidate policies can fail the measured constraints; replay does not reproduce application scheduling.

<p align="center"><img src="docs/assets/fragmentx-architecture.svg" alt="Isometric FragmentX architecture map: capture, workload model, replay, evidence gate, and optional runtime" width="100%"></p>

<p align="center"><img src="docs/assets/fragmentx-workflow.gif" alt="Animated allocation signal moving through capture, workload analysis, replay, and application validation" width="100%"></p>

The runtime records which arena owns each pointer and uses that ownership on free or realloc. Foreign pointers are forwarded to the platform allocator. The shim loading successfully does not guarantee complete API coverage.

<p align="center"><img src="docs/assets/fragmentx-allocation-flow.svg" alt="Isometric runtime route from allocation request through policy routing and arena ownership to free, realloc, and foreign-pointer dispatch" width="100%"></p>

## Use it

### Build

Requires CMake 3.21+, a C++20 compiler, and standard platform build tools. Test configuration fetches GoogleTest if it is not already available.

```sh
git clone --branch v0.11.0 https://github.com/Mohi1038/fragmentx.git
cd fragmentx
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFRAGMENTX_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The default CLI path is `build/src/cli/fragmentx`:

```sh
FX=build/src/cli/fragmentx
$FX doctor
$FX capture --output workload.fxtrace -- ./your_program
$FX analyze workload.fxtrace --json
$FX report workload.fxtrace --format html --output workload-report.html
```

### Evaluate, then optionally run

```sh
$FX optimize workload.fxtrace --output candidate-policy.json
$FX benchmark workload.fxtrace --runs 5
```

Proceed only if optimization succeeds and writes a candidate policy:

```sh
$FX benchmark workload.fxtrace --policy candidate-policy.json --runs 5
$FX run --policy candidate-policy.json --summary -- ./your_program
```

Optimization can reject every candidate. Trace replay is serial and does not reproduce thread overlap, application computation, or scheduler choices. Replay results are not application performance results. For initial testing, use a disposable target and compare its behavior and output with a normal run.

## Platform scope

| Platform | Capture / replacement | Limits |
|---|---|---|
| Linux | `LD_PRELOAD` for eligible dynamic executables | Static, secure-execution, custom-allocator, or un-interposed calls can bypass the shim. Hosted Ubuntu CI passes; performance evidence is from an arm64 container, not native Linux hardware. |
| macOS | `DYLD_INSERT_LIBRARIES` for eligible processes | SIP and hardened runtime can block injection. Direct calls such as `malloc_zone_malloc` are not interposed. |
| Windows | No native process injection or allocator replacement | Native Windows validation has not been performed. |

## What the measurements say

Current SQLite and Git comparisons used five fresh processes in an Ubuntu 24.04 arm64 Docker container on Apple Silicon. FragmentX does not claim a universal speed or memory advantage.

| Workload | FragmentX default time vs system malloc | Peak RSS vs system malloc | Result |
|---|---:|---:|---|
| SQLite | 1.03× (95% CI 0.88–1.19) | 1.35× | Timing includes parity; RSS was about 35% higher. |
| Git pack | 0.96× (95% CI 0.52–1.79) | 2.78× | Timing is inconclusive; RSS was about 2.8× higher. |

The Git interval is wide, and some Git allocations used system fallback. These container results are not native Linux hardware evidence. Raw runs, commands, environment details, and limitations are in the [production-readiness report](docs/production-readiness-report.md).

## Project details

- [Platform support](docs/platform-support.md) · [safe evaluation and recovery](docs/operations.md)
- [Empirical replay metrics and limitations](docs/empirical-optimization.md)
- [Production-readiness plan](docs/production-readiness-plan.md) · [evidence report](docs/production-readiness-report.md)
- [0.11 implementation report](docs/fragmentx-0.11-report.md) · [benchmark methodology](benchmarks/README.md)
- [MIT License](LICENSE)

Source releases only; no prebuilt binary packages are attached. Review third-party dependency licenses before redistributing a build.
