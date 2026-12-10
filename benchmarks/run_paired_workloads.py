#!/usr/bin/env python3
"""Interleave matching baseline and candidate real-workload processes."""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=pathlib.Path, required=True)
    parser.add_argument("--candidate", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--backends", default="system,default,policy")
    parser.add_argument("--scenarios", default=(
        "churn,mixed,lifetimes,cross_thread,bursty,phase,thread_lifecycle"))
    parser.add_argument("--threads", default="1,2,4,8,16")
    parser.add_argument("--ops", type=int, default=4000)
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--seed", type=int, default=732451)
    args = parser.parse_args()
    baseline, candidate = args.baseline.resolve(), args.candidate.resolve()
    for executable in (baseline, candidate):
        if not executable.is_file():
            parser.error(f"missing executable: {executable}")
    if args.repetitions < 5:
        parser.error("at least five paired repetitions are required")
    root = args.output_dir.resolve()
    before_dir, after_dir = root / "before", root / "after"
    before_dir.mkdir(parents=True, exist_ok=False)
    after_dir.mkdir()
    backends, scenarios = args.backends.split(","), args.scenarios.split(",")
    thread_counts = [int(value) for value in args.threads.split(",")]
    metadata = {
        "timestamp": dt.datetime.now().astimezone().isoformat(),
        "platform": platform.platform(), "system": platform.system(),
        "release": platform.release(), "machine": platform.machine(),
        "python": sys.version, "baseline_executable": str(baseline),
        "baseline_sha256": sha256(baseline), "candidate_executable": str(candidate),
        "candidate_sha256": sha256(candidate), "ops_per_thread": args.ops,
        "baseline_build": build_facts(baseline),
        "candidate_build": build_facts(candidate),
        "repetitions": args.repetitions, "seed": args.seed,
        "threads": thread_counts, "scenarios": scenarios, "backends": backends,
        "pairing": "same workload parameters; baseline/candidate process order alternated by repetition",
    }
    (root / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    for threads in thread_counts:
        for scenario in scenarios:
            if scenario == "cross_thread" and threads < 2:
                continue
            for repetition in range(args.repetitions):
                order = backends[repetition % len(backends):] + backends[:repetition % len(backends)]
                for backend in order:
                    pair = [("before", baseline), ("after", candidate)]
                    if repetition % 2:
                        pair.reverse()
                    for label, executable in pair:
                        command = [str(executable), backend, scenario, str(threads),
                                   str(args.ops), str(args.seed)]
                        run = subprocess.run(command, text=True, capture_output=True,
                                             env=os.environ.copy())
                        stem = f"{scenario}-{threads}t-r{repetition + 1}-{backend}"
                        outdir = before_dir if label == "before" else after_dir
                        (outdir / f"{stem}.stdout").write_text(run.stdout)
                        (outdir / f"{stem}.stderr").write_text(run.stderr)
                        if run.returncode:
                            raise RuntimeError(f"failed {command}: exit {run.returncode}")
                        row = json.loads(run.stdout)
                        row.update({"repetition": repetition + 1, "seed": args.seed,
                                    "command": command})
                        (outdir / f"{stem}.json").write_text(json.dumps(row, indent=2) + "\n")
                        print(f"{scenario:14s} {threads:2d}t r{repetition + 1} "
                              f"{label:6s} {backend:7s} {row['throughput_ops_s']:.0f} ops/s")
    print(f"Paired results: {root}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
