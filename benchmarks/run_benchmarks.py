#!/usr/bin/env python3
"""Run FragmentX Google Benchmarks and save results with machine metadata."""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import pathlib
import platform
import subprocess
import sys

try:
    import resource
except ImportError:  # resource is unavailable on Windows
    resource = None


def command_output(args: list[str], cwd: pathlib.Path) -> str | None:
    try:
        return subprocess.check_output(args, cwd=cwd, text=True, stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def cache_value(cache: pathlib.Path, key: str) -> str | None:
    if not cache.is_file():
        return None
    prefix = key + ":"
    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith(prefix):
            return line.split("=", 1)[-1]
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=pathlib.Path, default=pathlib.Path("build-bench"))
    parser.add_argument("--output-dir", type=pathlib.Path)
    parser.add_argument("--min-time", default="1s")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--filter", default=".*", help="Google Benchmark filter")
    args = parser.parse_args()

    root = pathlib.Path(__file__).resolve().parents[1]
    build_dir = args.build_dir.resolve()
    suffix = ".exe" if os.name == "nt" else ""
    executable = build_dir / "benchmarks" / f"fragmentx_benchmarks{suffix}"
    if not executable.is_file():
        multi_config_candidates = [
            build_dir / "benchmarks" / config / f"fragmentx_benchmarks{suffix}"
            for config in ("Release", "RelWithDebInfo")
        ]
        executable = next((path for path in multi_config_candidates if path.is_file()), executable)
        if not executable.is_file():
            parser.error(f"benchmark executable not found: {executable}; build it first")

    stamp = dt.datetime.now().astimezone().strftime("%Y%m%d-%H%M%S-%z")
    output_dir = (args.output_dir or pathlib.Path("benchmarks/results") / stamp).resolve()
    output_dir.mkdir(parents=True, exist_ok=False)
    result_path = output_dir / "results.json"
    command = [
        str(executable),
        f"--benchmark_filter={args.filter}",
        f"--benchmark_min_time={args.min_time}",
        f"--benchmark_repetitions={args.repetitions}",
        "--benchmark_report_aggregates_only=true",
        "--benchmark_format=json",
        f"--benchmark_out={result_path}",
    ]
    completed = subprocess.run(command, cwd=root, check=False, stdout=subprocess.DEVNULL)
    peak_rss = None
    if resource is not None:
        peak_rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
        if platform.system() != "Darwin":
            peak_rss *= 1024

    cache = build_dir / "CMakeCache.txt"
    compiler_path = cache_value(cache, "CMAKE_CXX_COMPILER")
    compiler_version = command_output([compiler_path, "--version"], root) if compiler_path else None
    inherited_allocator_env = {
        key: os.environ[key]
        for key in ("LD_PRELOAD", "DYLD_INSERT_LIBRARIES", "FRAGMENTX_BENCH_TRACE")
        if os.environ.get(key)
    }
    metadata = {
        "timestamp_local": dt.datetime.now().astimezone().isoformat(),
        "platform": platform.platform(),
        "system": platform.system(),
        "release": platform.release(),
        "machine": platform.machine(),
        "processor": platform.processor() or None,
        "logical_cpu_count": os.cpu_count(),
        "python": sys.version,
        "compiler": {
            "path": compiler_path,
            "id": cache_value(cache, "CMAKE_CXX_COMPILER_ID"),
            "version": cache_value(cache, "CMAKE_CXX_COMPILER_VERSION") or compiler_version,
        },
        "build_type": cache_value(cache, "CMAKE_BUILD_TYPE"),
        "generator": cache_value(cache, "CMAKE_GENERATOR"),
        "cmake_cxx_flags": cache_value(cache, "CMAKE_CXX_FLAGS"),
        "cmake_release_flags": cache_value(cache, "CMAKE_CXX_FLAGS_RELEASE"),
        "allocator_preload_environment": inherited_allocator_env,
        "benchmark_process_peak_rss_bytes": peak_rss,
        "git_revision": command_output(["git", "rev-parse", "HEAD"], root),
        "git_dirty": command_output(["git", "status", "--porcelain"], root) != "",
        "benchmark_command": command,
        "exit_code": completed.returncode,
        "results_file": result_path.name if result_path.exists() else None,
    }
    (output_dir / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(f"Results:  {result_path}")
    print(f"Metadata: {output_dir / 'metadata.json'}")
    return completed.returncode


if __name__ == "__main__":
    raise SystemExit(main())
