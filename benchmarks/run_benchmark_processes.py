#!/usr/bin/env python3
"""Run selected Google Benchmark cases in independent fresh processes."""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import pathlib
import platform
import subprocess
import sys


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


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
    parser.add_argument("--executable", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--filter", required=True)
    parser.add_argument("--min-time", default="0.5s")
    parser.add_argument("--processes", type=int, default=5)
    parser.add_argument("--source-dir", type=pathlib.Path,
                        help="Source tree used to record the Git revision")
    args = parser.parse_args()
    executable = args.executable.resolve()
    if not executable.is_file():
        parser.error(f"benchmark executable not found: {executable}")
    if args.processes < 5:
        parser.error("at least five independent processes are required")
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    source = (args.source_dir or pathlib.Path(__file__).resolve().parents[1]).resolve()
    cache = executable.parent.parent / "CMakeCache.txt"
    compiler = cache_value(cache, "CMAKE_CXX_COMPILER")
    try:
        compiler_version = subprocess.check_output(
            [compiler, "--version"], cwd=source, text=True,
            stderr=subprocess.STDOUT).splitlines()[0] if compiler else None
    except (OSError, subprocess.CalledProcessError, IndexError):
        compiler_version = None
    common = [
        str(executable), f"--benchmark_filter={args.filter}",
        f"--benchmark_min_time={args.min_time}",
        "--benchmark_repetitions=1", "--benchmark_format=json",
    ]
    metadata = {
        "timestamp_local": dt.datetime.now().astimezone().isoformat(),
        "platform": platform.platform(), "system": platform.system(),
        "release": platform.release(), "machine": platform.machine(),
        "python": sys.version, "executable": str(executable),
        "executable_sha256": sha256(executable), "filter": args.filter,
        "compiler": compiler,
        "compiler_id": cache_value(cache, "CMAKE_CXX_COMPILER_ID"),
        "compiler_version": cache_value(cache, "CMAKE_CXX_COMPILER_VERSION") or compiler_version,
        "build_type": cache_value(cache, "CMAKE_BUILD_TYPE"),
        "cxx_flags": cache_value(cache, "CMAKE_CXX_FLAGS"),
        "release_flags": cache_value(cache, "CMAKE_CXX_FLAGS_RELEASE"),
        "min_time": args.min_time, "fresh_processes": args.processes,
        "git_revision": subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=source, text=True).strip(),
        "git_dirty": bool(subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=source, text=True).strip()),
        "runs": [],
    }
    for index in range(args.processes):
        result = output / f"run-{index + 1:02d}.json"
        stdout_path = output / f"run-{index + 1:02d}.stdout.txt"
        command = [*common, f"--benchmark_out={result}",
                   "--benchmark_out_format=json"]
        with stdout_path.open("w") as stdout:
            completed = subprocess.run(command, cwd=source, stdout=stdout,
                                       stderr=subprocess.STDOUT, check=False)
        metadata["runs"].append({
            "index": index + 1, "command": command,
            "exit_code": completed.returncode,
            "result_file": result.name if result.exists() else None,
            "stdout_file": stdout_path.name,
        })
        if completed.returncode:
            (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
            return completed.returncode
    (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
