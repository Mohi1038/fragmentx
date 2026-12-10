#!/usr/bin/env python3
"""Run isolated, repeated real-workload allocator comparisons and retain raw data."""
from __future__ import annotations
import argparse, datetime as dt, hashlib, json, os, pathlib, platform, subprocess, sys

def version(command: list[str]) -> str | None:
    try: return subprocess.check_output(command, text=True, stderr=subprocess.STDOUT).splitlines()[0]
    except (OSError, subprocess.CalledProcessError, IndexError): return None

def cache_value(cache: pathlib.Path, key: str) -> str | None:
    if not cache.is_file(): return None
    prefix = key + ":"
    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith(prefix): return line.split("=", 1)[-1]
    return None

def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--executable", type=pathlib.Path, default=pathlib.Path("build-bench/benchmarks/fragmentx_real_workload"))
    p.add_argument("--output-dir", type=pathlib.Path)
    p.add_argument("--backends", default="system,default,policy")
    p.add_argument("--scenarios", default="churn,mixed,lifetimes,cross_thread,bursty,phase,thread_lifecycle")
    p.add_argument("--threads", default="1,2,4,8,16")
    p.add_argument("--ops", type=int, default=4000, help="operations per thread (thread_lifecycle applies this per worker per lifecycle round)")
    p.add_argument("--repetitions", type=int, default=5)
    p.add_argument("--seed", type=int, default=732451)
    p.add_argument("--allocator-library", type=pathlib.Path, help="Optional jemalloc/mimalloc shared library for the system backend")
    args = p.parse_args()
    executable = args.executable.resolve()
    if not executable.is_file(): p.error(f"missing executable: {executable}; build Release with FRAGMENTX_BUILD_BENCHMARKS=ON")
    build_dir = executable.parent.parent
    cache = build_dir / "CMakeCache.txt"
    output = (args.output_dir or pathlib.Path("benchmarks/results/fragmentx-0.7") / dt.datetime.now().astimezone().strftime("%Y%m%d-%H%M%S-%z")).resolve()
    output.mkdir(parents=True, exist_ok=False)
    backends, scenarios = args.backends.split(","), args.scenarios.split(",")
    thread_counts = [int(v) for v in args.threads.split(",")]
    metadata = {
        "timestamp": dt.datetime.now().astimezone().isoformat(), "platform": platform.platform(),
        "system": platform.system(), "release": platform.release(), "machine": platform.machine(),
        "processor": platform.processor(), "logical_cpus": os.cpu_count(), "python": sys.version,
        "compiler": version([os.environ.get("CXX", "c++"), "--version"]),
        "compiler_id": cache_value(cache, "CMAKE_CXX_COMPILER_ID"),
        "compiler_version": cache_value(cache, "CMAKE_CXX_COMPILER_VERSION"),
        "cmake_generator": cache_value(cache, "CMAKE_GENERATOR"),
        "cmake_build_type": cache_value(cache, "CMAKE_BUILD_TYPE"),
        "cmake_cxx_flags": cache_value(cache, "CMAKE_CXX_FLAGS"),
        "cmake_release_flags": cache_value(cache, "CMAKE_CXX_FLAGS_RELEASE"),
        "cxx_standard": 20,
        "executable": str(executable), "executable_sha256": hashlib.sha256(executable.read_bytes()).hexdigest(),
        "git_revision": version(["git", "rev-parse", "HEAD"]), "git_dirty": bool(version(["git", "status", "--porcelain"])),
        "ops_per_thread": args.ops, "repetitions": args.repetitions, "seed": args.seed,
        "backends": backends, "scenarios": scenarios, "threads": thread_counts,
        "allocator_library": str(args.allocator_library.resolve()) if args.allocator_library else None,
        "allocator_library_sha256": hashlib.sha256(args.allocator_library.read_bytes()).hexdigest() if args.allocator_library else None,
        "warmup": "none; fresh-process startup and first-use allocations are included",
        "throughput_scope": "workload wall time includes worker creation/join, synchronization, and sample-vector bookkeeping",
        "latency_scope": "per-call steady-clock interval around allocator API; includes timer overhead",
        "policy_method": "Existing adaptive-size-class CandidateGenerator fed by the deterministic request-size histogram for the selected workload",
        "raw_metric_note": "Each row is from a fresh process. RSS is process peak from getrusage; current RSS is sampled before/after allocator destruction; FragmentX usable capacity is size-class-derived; system usable size is allocator-reported where supported."
    }
    (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    rows: list[dict] = []
    for threads in thread_counts:
        for scenario in scenarios:
            if scenario == "cross_thread" and threads < 2: continue
            for repetition in range(args.repetitions):
                order = backends[repetition % len(backends):] + backends[:repetition % len(backends)]
                for backend in order:
                    env = os.environ.copy()
                    if backend == "system" and args.allocator_library:
                        variable = "DYLD_INSERT_LIBRARIES" if platform.system() == "Darwin" else "LD_PRELOAD"
                        env[variable] = str(args.allocator_library.resolve()) + (":" + env[variable] if env.get(variable) else "")
                    command = [str(executable), backend, scenario, str(threads), str(args.ops), str(args.seed)]
                    run = subprocess.run(command, text=True, capture_output=True, env=env)
                    stem = f"{scenario}-{threads}t-r{repetition+1}-{backend}"
                    (output / f"{stem}.stdout").write_text(run.stdout)
                    (output / f"{stem}.stderr").write_text(run.stderr)
                    if run.returncode:
                        raise RuntimeError(f"failed {command}: exit {run.returncode}; see {stem}.stderr")
                    row = json.loads(run.stdout)
                    row.update({"repetition": repetition + 1, "seed": args.seed, "command": command})
                    rows.append(row)
                    (output / f"{stem}.json").write_text(json.dumps(row, indent=2) + "\n")
                    print(f"{scenario:14s} {threads:2d}t r{repetition+1} {backend:7s} {row['throughput_ops_s']:.0f} ops/s")
    (output / "results.json").write_text(json.dumps(rows, indent=2) + "\n")
    print(f"Raw results: {output}")
    return 0

if __name__ == "__main__": raise SystemExit(main())
