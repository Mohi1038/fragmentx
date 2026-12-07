# FragmentX

FragmentX is an independent C++20 project for capturing allocation workloads,
analyzing fragmentation, exploring allocator policies, and testing an
experimental allocator runtime.

> **Status: experimental — not production-ready.** Do not use FragmentX as a
> general-purpose or system-wide allocator replacement for production services.
> Current external-workload tests show materially higher RSS than system malloc,
> incomplete interception for some applications, and variable performance.
> Read the [production-readiness report](docs/production-readiness-report.md)
> before evaluating allocator replacement.

## Current scope

- **Linux:** process capture and allocator replacement use `LD_PRELOAD` for
  eligible dynamically linked programs. Static, secure-execution, or
  allocator-specific callers may bypass the shim.
- **macOS:** process capture and allocator replacement use
  `DYLD_INSERT_LIBRARIES` for eligible, non-protected processes. SIP or hardened
  runtime restrictions can prevent injection. Direct allocator-zone calls such
  as `malloc_zone_malloc` are not currently interposed.
- **Windows:** no process-injection or native allocator-replacement backend is
  provided. The shared library and instrumented capture API may be usable, but
  Windows has not passed native validation and is not a supported replacement
  target.

The runtime handshake proves that FragmentX loaded; it does not prove that it
handled every allocation. Check the runtime summary and application-specific
coverage before interpreting results. A successful coverage floor is a
sanity check, not proof of complete API interception. See
[`docs/platform-support.md`](docs/platform-support.md) for details.

## Build

Requirements: CMake 3.21+, a C++20 compiler, and the platform's standard build
tools.

```sh
git clone https://github.com/fragmentx/fragmentx.git
cd fragmentx
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DFRAGMENTX_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The executable is `build/src/cli/fragmentx` (the exact path can vary by
generator). Install with:

```sh
cmake --install build --prefix "$PWD/install"
```

Package relocation and consumer validation are described in the production
readiness report. Build and test on the target operating system before using
its capture or replacement backend.

## Try the analysis workflow

```sh
build/src/cli/fragmentx doctor
build/src/cli/fragmentx capture --output workload.fxtrace -- ./your_program
build/src/cli/fragmentx analyze workload.fxtrace --json
```

To test allocator replacement on an eligible development workload:

```sh
build/src/cli/fragmentx run --summary -- ./your_program
```

Policy-based execution uses `fragmentx run --policy policy.json --summary --
./your_program`. Allocator replacement changes memory behavior inside the
target process. Start with disposable, non-production workloads, verify output
correctness, and preserve a straightforward way to run the program without
FragmentX.

Trace replay evaluates an ordered trace; it does not execute the original
application. Replay results alone are not evidence of application performance.

## Performance evidence

FragmentX makes no universal performance claim. A macOS arm64 allocator API
microbenchmark improved after a profiled site-hash cache change, but that result
does not establish application-level gains. The latest SQLite and Git
comparisons were run in an Ubuntu arm64 Docker container hosted on Apple
Silicon, not native Linux hardware. SQLite default timing was statistically
compatible with system malloc in that run, with 35% higher median RSS. Git
latency was inconclusive and FragmentX used 2.66–2.78× system RSS. Some Git
allocations fell back to system malloc. Raw data, reproduction commands,
uncertainty intervals, and limitations are in
[`docs/production-readiness-report.md`](docs/production-readiness-report.md).

## Documentation

- [Platform support and interposition limits](docs/platform-support.md)
- [Safe evaluation, disabling, and failure recovery](docs/operations.md)
- [Production-readiness plan and release gates](docs/production-readiness-plan.md)
- [Production-readiness report and benchmark evidence](docs/production-readiness-report.md)
- [0.11 implementation report](docs/fragmentx-0.11-report.md)
- [Benchmark methodology](benchmarks/README.md)

## License

FragmentX is licensed under the [MIT License](LICENSE). Third-party dependency
licenses must also be reviewed when redistributing a build.
