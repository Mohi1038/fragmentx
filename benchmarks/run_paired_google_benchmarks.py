#!/usr/bin/env python3
"""Run the same Google Benchmark selection in alternating fresh processes."""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import pathlib
import platform
import subprocess
import sys


def digest(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def cache_value(cache: pathlib.Path, key: str) -> str | None:
    if not cache.is_file():
        return None
    prefix = key + ":"
    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith(prefix):
            return line.split("=", 1)[-1]
    return None


def build_facts(executable: pathlib.Path) -> dict:
    build_dir = executable.parent.parent
    cache = build_dir / "CMakeCache.txt"
    compiler = cache_value(cache, "CMAKE_CXX_COMPILER")
    try:
        compiler_version = subprocess.check_output(
            [compiler, "--version"], text=True, stderr=subprocess.STDOUT
        ).splitlines()[0] if compiler else None
    except (OSError, subprocess.CalledProcessError, IndexError):
        compiler_version = None
    source_dir = executable.parent.parent.parent
    try:
        revision = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=source_dir, text=True).strip()
        dirty = bool(subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=source_dir, text=True).strip())
    except (OSError, subprocess.CalledProcessError):
        revision, dirty = None, None
    return {
        "build_dir": str(build_dir),
        "source_dir": str(source_dir), "git_revision": revision, "git_dirty": dirty,
        "build_type": cache_value(cache, "CMAKE_BUILD_TYPE"),
        "compiler": compiler,
        "compiler_id": cache_value(cache, "CMAKE_CXX_COMPILER_ID"),
        "compiler_version": cache_value(cache, "CMAKE_CXX_COMPILER_VERSION") or compiler_version,
        "cxx_flags": cache_value(cache, "CMAKE_CXX_FLAGS"),
        "release_flags": cache_value(cache, "CMAKE_CXX_FLAGS_RELEASE"),
    }


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--before-executable", type=pathlib.Path, required=True)
    p.add_argument("--after-executable", type=pathlib.Path, required=True)
    p.add_argument("--output-dir", type=pathlib.Path, required=True)
    p.add_argument("--filter", required=True)
    p.add_argument("--min-time", default="0.2s")
    p.add_argument("--pairs", type=int, default=5)
    a = p.parse_args()
    before, after = a.before_executable.resolve(), a.after_executable.resolve()
    if not before.is_file() or not after.is_file():
        p.error("both benchmark executables must exist")
    if a.pairs < 5:
        p.error("at least five fresh-process pairs are required")
    root = a.output_dir.resolve()
    before_dir, after_dir = root / "before", root / "after"
    before_dir.mkdir(parents=True, exist_ok=False)
    after_dir.mkdir()
    metadata = {
        "timestamp": dt.datetime.now().astimezone().isoformat(),
        "platform": platform.platform(), "system": platform.system(),
        "machine": platform.machine(), "python": sys.version,
        "before_executable": str(before), "before_sha256": digest(before),
        "after_executable": str(after), "after_sha256": digest(after),
        "before_build": build_facts(before), "after_build": build_facts(after),
        "filter": a.filter, "min_time": a.min_time, "paired_fresh_processes": a.pairs,
        "pairing": "execution order alternates before/after by pair index",
    }
    (root / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    for index in range(a.pairs):
        order = [("before", before), ("after", after)]
        if index % 2:
            order.reverse()
        for label, executable in order:
            outdir = before_dir if label == "before" else after_dir
            result = outdir / f"run-{index + 1:02d}.json"
            command = [str(executable), f"--benchmark_filter={a.filter}",
                       f"--benchmark_min_time={a.min_time}",
                       "--benchmark_repetitions=1", "--benchmark_format=json",
                       f"--benchmark_out={result}", "--benchmark_out_format=json"]
            with (outdir / f"run-{index + 1:02d}.stdout.txt").open("w") as stdout:
                run = subprocess.run(command, stdout=stdout, stderr=subprocess.STDOUT,
                                     check=False)
            if run.returncode:
                raise RuntimeError(f"benchmark failed: {command}")
    print(root)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
