#!/usr/bin/env python3
"""Run isolated, repeated external-application allocator comparisons.

Supported targets are the SQLite CLI and Git pack-objects. One worker process
executes exactly one target process so RUSAGE_CHILDREN describes that target's
CPU time and peak RSS rather than a cumulative suite maximum. FragmentX runs
are accepted only when its exit summary proves runtime use and policy routing,
and when an explicit workload-specific floor of FragmentX-owned allocations
is met. System-fallback allocations do not count toward this floor. Passing it
is a coverage sanity check, not proof that every allocator API was intercepted.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import pathlib
import platform
import re
import resource
import subprocess
import sys
import tempfile
import time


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


def cpu_model() -> str | None:
    cpuinfo = pathlib.Path("/proc/cpuinfo")
    if not cpuinfo.is_file():
        return None
    for line in cpuinfo.read_text(errors="replace").splitlines():
        key, separator, value = line.partition(":")
        if separator and key.strip().lower() in ("model name", "hardware", "model"):
            return value.strip()
    return None


def version(executable: pathlib.Path, app: str) -> str:
    command = [str(executable), "--version"] if app == "git-pack" else [str(executable), "--version"]
    run = subprocess.run(command, text=True, capture_output=True, check=False)
    return (run.stdout or run.stderr).splitlines()[0] if run.returncode == 0 else f"exit={run.returncode}"


def command_for(args: argparse.Namespace, database: pathlib.Path | None) -> list[str]:
    if args.app == "sqlite":
        assert database is not None
        return [str(args.executable), "-batch", str(database)]
    return [str(args.executable), "-C", str(args.repository), "pack-objects",
            "--stdout", f"--threads={args.git_threads}"]


def worker(args: argparse.Namespace) -> int:
    output_file = pathlib.Path(args.worker_output)
    database = output_file.with_suffix(".sqlite") if args.app == "sqlite" else None
    pack_path = output_file.with_suffix(".pack") if args.app == "git-pack" else None
    if database is not None:
        database.unlink(missing_ok=True)
    if pack_path is not None:
        pack_path.unlink(missing_ok=True)
    command = command_for(args, database)
    target_env = os.environ.copy()
    target_env.pop("LD_PRELOAD", None)
    target_env.pop("DYLD_INSERT_LIBRARIES", None)
    target_env.pop("FRAGMENTX_POLICY", None)
    target_env.pop("FRAGMENTX_SUMMARY", None)
    if args.allocator_path:
        variable = "DYLD_INSERT_LIBRARIES" if platform.system() == "Darwin" else "LD_PRELOAD"
        target_env[variable] = str(pathlib.Path(args.allocator_path).resolve())
    if args.backend in ("fragmentx-default", "fragmentx-policy"):
        target_env["FRAGMENTX_SUMMARY"] = "1"
    if args.backend == "fragmentx-policy":
        target_env["FRAGMENTX_POLICY"] = str(args.fragmentx_policy)
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.perf_counter_ns()
    with args.input.open("rb") as stdin_stream:
        if args.app == "sqlite":
            run = subprocess.run(command, stdin=stdin_stream, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, check=False, env=target_env)
            out_bytes = run.stdout
            stderr = run.stderr
            output_digest = hashlib.sha256(out_bytes).hexdigest()
            output_size = len(out_bytes)
        else:
            with pack_path.open("wb") as packed:
                run = subprocess.run(command, stdin=stdin_stream, stdout=packed,
                                     stderr=subprocess.PIPE, check=False, env=target_env)
            output_digest = sha256(pack_path)
            output_size = pack_path.stat().st_size
            stderr = run.stderr
    elapsed = time.perf_counter_ns() - start
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    max_rss = int(after.ru_maxrss * (1 if platform.system() == "Darwin" else 1024))
    record = {
        "app": args.app,
        "backend": args.backend,
        "repetition": args.repetition,
        "command": command,
        "exit_code": run.returncode,
        "elapsed_ns_measured": elapsed,
        "child_user_cpu_ns_measured": int((after.ru_utime - before.ru_utime) * 1e9),
        "child_system_cpu_ns_measured": int((after.ru_stime - before.ru_stime) * 1e9),
        "peak_rss_bytes_measured": max_rss,
        "work_units_derived": args.work_units,
        "work_units_per_second_derived": args.work_units / (elapsed / 1e9) if elapsed else 0.0,
        "stdout_bytes_measured": output_size,
        "stdout_sha256": output_digest,
        "stderr": stderr.decode(errors="replace"),
        "input_sha256": sha256(args.input),
    }
    if pack_path is not None:
        with tempfile.TemporaryDirectory(prefix="fragmentx-git-pack-check-") as temp_dir:
            repository = pathlib.Path(temp_dir) / "verify-repository"
            init = subprocess.run([str(args.executable), "init", "--quiet", str(repository)],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
            if init.returncode == 0:
                with pack_path.open("rb") as packed:
                    verified = subprocess.run([str(args.executable), "-C", str(repository),
                                                "index-pack", "--stdin"], stdin=packed,
                                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                               check=False)
                record["pack_validation_exit_code"] = verified.returncode
                record["pack_validation_stderr"] = verified.stderr.decode(errors="replace")
                record["pack_validated"] = verified.returncode == 0
            else:
                record["pack_validation_exit_code"] = init.returncode
                record["pack_validation_stderr"] = init.stderr.decode(errors="replace")
                record["pack_validated"] = False
        pack_path.unlink(missing_ok=True)
    if database is not None and database.exists():
        record["database_bytes_measured"] = database.stat().st_size
        record["database_sha256"] = sha256(database)
        database.unlink()
    if args.backend in ("fragmentx-default", "fragmentx-policy"):
        stderr_text = stderr.decode(errors="replace")
        if "FragmentX Native Allocator Runtime Summary" not in stderr_text:
            record["fragmentx_runtime_confirmed"] = False
            output_file.write_text(json.dumps(record, indent=2) + "\n")
            return 3
        record["fragmentx_runtime_confirmed"] = True
        for key, pattern in {
            "fragmentx_policy": r"Active Policy:\s*(.+)",
            "fragmentx_allocations": r"Total Allocations:\s*(\d+)",
            "fragmentx_deallocations": r"Total Deallocations:\s*(\d+)",
            "fragmentx_fallback_allocations": r"Fallback Allocations:\s*(\d+)",
            "fragmentx_policy_routed_allocations": r"Policy-routed Allocations:\s*(\d+)",
        }.items():
            match = re.search(pattern, stderr_text)
            if match:
                record[key] = match.group(1).strip() if key == "fragmentx_policy" else int(match.group(1))
        if not record.get("fragmentx_allocations", 0):
            output_file.write_text(json.dumps(record, indent=2) + "\n")
            return 3
        fallback_allocations = record.get("fragmentx_fallback_allocations", 0)
        record["fragmentx_owned_allocations"] = max(
            record["fragmentx_allocations"] - fallback_allocations, 0
        )
        record["fragmentx_system_fallback_share_derived"] = (
            fallback_allocations / record["fragmentx_allocations"]
            if record["fragmentx_allocations"] else 0.0
        )
        record["fragmentx_minimum_owned_allocations"] = args.minimum_fragmentx_allocations
        record["fragmentx_coverage_floor_met"] = (
            record["fragmentx_owned_allocations"] >= args.minimum_fragmentx_allocations
        )
        record["fragmentx_coverage_claim"] = (
            "declared FragmentX-owned allocation floor met; full API coverage is not proven"
            if record["fragmentx_coverage_floor_met"] else
            "FragmentX-owned allocation floor failed; do not interpret this as a FragmentX comparison"
        )
        if not record["fragmentx_coverage_floor_met"]:
            output_file.write_text(json.dumps(record, indent=2) + "\n")
            print(
                f"{args.backend} served {record['fragmentx_owned_allocations']} allocations "
                f"through FragmentX and fell back {fallback_allocations} times, "
                f"below the declared minimum {args.minimum_fragmentx_allocations}; "
                "sample rejected for incomplete or unproven allocator coverage",
                file=sys.stderr,
            )
            return 3
        if args.backend == "fragmentx-policy" and not record.get("fragmentx_policy_routed_allocations", 0):
            output_file.write_text(json.dumps(record, indent=2) + "\n")
            return 3
    output_file.write_text(json.dumps(record, indent=2) + "\n")
    if pack_path is not None and not record.get("pack_validated", False):
        return 2
    return run.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", choices=("sqlite", "git-pack"), required=True)
    parser.add_argument("--executable", type=pathlib.Path, required=True)
    parser.add_argument("--input", type=pathlib.Path, required=True,
                        help="SQL script for SQLite or fixed object-ID list for Git")
    parser.add_argument("--repository", type=pathlib.Path,
                        help="Git repository used by git-pack")
    parser.add_argument("--git-threads", type=int, default=4)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--backends", default="system")
    parser.add_argument("--allocator-library", action="append", default=[],
                        help="backend=/absolute/path/to/allocator shared library")
    parser.add_argument("--fragmentx-policy", type=pathlib.Path,
                        help="policy JSON used by the fragmentx-policy backend")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--minimum-fragmentx-owned-allocations",
                        "--minimum-fragmentx-allocations",
                        dest="minimum_fragmentx_allocations", type=int,
                        help="required workload-specific lower bound of allocations served by FragmentX; system-fallback allocations are excluded, and passing it does not prove every API was intercepted")
    parser.add_argument("--worker-output", help=argparse.SUPPRESS)
    parser.add_argument("--backend", help=argparse.SUPPRESS)
    parser.add_argument("--allocator-path", help=argparse.SUPPRESS)
    parser.add_argument("--repetition", type=int, default=0, help=argparse.SUPPRESS)
    parser.add_argument("--work-units", type=int, default=0, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.minimum_fragmentx_allocations is not None and args.minimum_fragmentx_allocations <= 0:
        parser.error("--minimum-fragmentx-owned-allocations must be positive")
    if args.worker_output:
        if args.backend in ("fragmentx-default", "fragmentx-policy") and \
                args.minimum_fragmentx_allocations is None:
            parser.error("FragmentX worker runs require --minimum-fragmentx-owned-allocations")
    else:
        requested_backends = args.backends.split(",")
        includes_fragmentx = any(name in ("fragmentx-default", "fragmentx-policy")
                                 for name in requested_backends)
        if includes_fragmentx and args.minimum_fragmentx_allocations is None:
            parser.error("FragmentX comparisons require a workload-specific --minimum-fragmentx-owned-allocations floor")
        if not includes_fragmentx and args.minimum_fragmentx_allocations is not None:
            parser.error("--minimum-fragmentx-owned-allocations requires a FragmentX backend")
    args.executable = args.executable.resolve()
    args.input = args.input.resolve()
    if args.repository:
        args.repository = args.repository.resolve()
    if not args.executable.is_file() or not args.input.is_file():
        parser.error("executable and input must exist")
    if args.app == "git-pack" and not args.repository:
        parser.error("--repository is required for git-pack")
    if args.repetitions < 5:
        parser.error("at least five independent process repetitions are required")
    if "fragmentx-policy" in args.backends.split(","):
        if args.fragmentx_policy is None or not args.fragmentx_policy.is_file():
            parser.error("fragmentx-policy backend requires --fragmentx-policy <policy.json>")
        args.fragmentx_policy = args.fragmentx_policy.resolve()
    if args.worker_output:
        return worker(args)

    libs = {}
    for assignment in args.allocator_library:
        name, separator, value = assignment.partition("=")
        path = pathlib.Path(value).resolve()
        if not separator or name in ("", "system") or not path.is_file():
            parser.error(f"invalid allocator mapping: {assignment}")
        libs[name] = path
    backends = args.backends.split(",")
    if any(name != "system" and
           ("fragmentx" if name in ("fragmentx-default", "fragmentx-policy") else name) not in libs
           for name in backends):
        parser.error("each non-system backend needs a matching --allocator-library mapping")
    unknown = set(backends) - {"system", "fragmentx-default", "fragmentx-policy"} - set(libs)
    if unknown:
        parser.error(f"unknown backend(s): {', '.join(sorted(unknown))}")

    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    source_root = pathlib.Path(__file__).resolve().parents[1]
    fragmentx_library = libs.get("fragmentx")
    fragmentx_build_dir = fragmentx_library.parents[2] if fragmentx_library else None
    fragmentx_cache = fragmentx_build_dir / "CMakeCache.txt" if fragmentx_build_dir else None
    compiler_path = cache_value(fragmentx_cache, "CMAKE_CXX_COMPILER") if fragmentx_cache else None
    try:
        compiler_line = subprocess.check_output(
            [compiler_path, "--version"], text=True, stderr=subprocess.STDOUT
        ).splitlines()[0] if compiler_path else None
    except (OSError, subprocess.CalledProcessError, IndexError):
        compiler_line = None
    compiler_version_match = re.search(r"\b(\d+\.\d+(?:\.\d+)?)\b", compiler_line or "")
    compiler_id = "GNU" if compiler_line and re.search(r"gcc|g\+\+|GNU", compiler_line, re.I) else \
                  "Clang" if compiler_line and re.search(r"clang", compiler_line, re.I) else None
    metadata = {
        "timestamp": dt.datetime.now().astimezone().isoformat(),
        "host": platform.platform(), "machine": platform.machine(),
        "cpu_model": cpu_model(), "logical_cpus": os.cpu_count(),
        "libc": platform.libc_ver(), "container_detected": pathlib.Path("/.dockerenv").exists(),
        "python": sys.version,
        "source_revision": subprocess.check_output(["git", "rev-parse", "HEAD"],
                                                    cwd=source_root, text=True).strip(),
        "source_dirty": bool(subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=source_root, text=True).strip()),
        "runner_sha256": sha256(pathlib.Path(__file__).resolve()),
        "runner_argv": sys.argv,
        "app": args.app, "application_version": version(args.executable, args.app),
        "application_path": str(args.executable), "application_sha256": sha256(args.executable),
        "input_path": str(args.input), "input_sha256": sha256(args.input),
        "input_bytes": args.input.stat().st_size,
        "work_units": (20000 + 6666 + 1818) if args.app == "sqlite" else
                      sum(1 for line in args.input.open("rb") if line.strip()),
        "work_unit_definition": "SQLite inserted + updated + deleted rows (derived from fixed SQL input)" if args.app == "sqlite" else
                                "object-ID lines in fixed git-rev-list input (derived)",
        "repository": str(args.repository) if args.repository else None,
        "git_threads": args.git_threads if args.app == "git-pack" else None,
        "backends": backends, "repetitions": args.repetitions,
        "minimum_fragmentx_owned_allocations": args.minimum_fragmentx_allocations,
        "coverage_validation_scope": (
            "declared minimum of FragmentX-owned allocations (total attempts minus reported system fallbacks); does not establish full allocator API coverage"
            if args.minimum_fragmentx_allocations is not None else None
        ),
        "allocator_libraries": {name: {"path": str(path), "sha256": sha256(path)}
                                for name, path in libs.items()},
        "fragmentx_build": ({
            "build_dir": str(fragmentx_build_dir),
            "build_type": cache_value(fragmentx_cache, "CMAKE_BUILD_TYPE"),
            "compiler": compiler_path,
            "compiler_id": compiler_id,
            "compiler_version": compiler_version_match.group(1) if compiler_version_match else None,
            "compiler_banner": compiler_line,
            "cxx_standard": cache_value(fragmentx_cache, "CMAKE_CXX_STANDARD"),
            "cxx_flags": cache_value(fragmentx_cache, "CMAKE_CXX_FLAGS"),
            "release_flags": cache_value(fragmentx_cache, "CMAKE_CXX_FLAGS_RELEASE"),
        } if fragmentx_cache else None),
        "time_scope": "one application process; includes its file I/O and process startup",
        "rss_scope": "child process peak RSS from getrusage; measured separately per fresh worker",
        "allocator_scope": "system malloc, named LD_PRELOAD/DYLD_INSERT_LIBRARIES allocators, or FragmentX native allocator replacement; FragmentX runs require runtime and policy-routing counters",
        "fragmentx_policy": str(args.fragmentx_policy) if args.fragmentx_policy else None,
        "fragmentx_policy_sha256": sha256(args.fragmentx_policy) if args.fragmentx_policy else None,
    }
    (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    rows = []
    for repetition in range(1, args.repetitions + 1):
        order = backends[(repetition - 1) % len(backends):] + backends[:(repetition - 1) % len(backends)]
        for backend in order:
            stem = f"{args.app}-r{repetition}-{backend}"
            result_path = output / f"{stem}.json"
            worker_args = [sys.executable, str(pathlib.Path(__file__).resolve()),
                           "--app", args.app, "--executable", str(args.executable),
                           "--input", str(args.input), "--output-dir", str(output),
                           "--worker-output", str(result_path), "--backend", backend,
                           "--repetition", str(repetition),
                           "--work-units", str(metadata["work_units"])]
            if args.minimum_fragmentx_allocations is not None:
                worker_args += ["--minimum-fragmentx-owned-allocations",
                                str(args.minimum_fragmentx_allocations)]
            if backend != "system":
                library_key = "fragmentx" if backend in ("fragmentx-default", "fragmentx-policy") else backend
                worker_args += ["--allocator-path", str(libs[library_key])]
            if args.fragmentx_policy:
                worker_args += ["--fragmentx-policy", str(args.fragmentx_policy)]
            if args.repository:
                worker_args += ["--repository", str(args.repository)]
            if args.app == "git-pack":
                worker_args += ["--git-threads", str(args.git_threads)]
            clean_env = os.environ.copy()
            clean_env.pop("LD_PRELOAD", None)
            clean_env.pop("DYLD_INSERT_LIBRARIES", None)
            clean_env.pop("FRAGMENTX_POLICY", None)
            clean_env.pop("FRAGMENTX_SUMMARY", None)
            status = subprocess.run(worker_args, env=clean_env, check=False).returncode
            if status != 0:
                raise SystemExit(f"{backend} {args.app} repetition {repetition} failed with status {status}")
            rows.append(json.loads(result_path.read_text()))
    (output / "results.json").write_text(json.dumps(rows, indent=2) + "\n")
    consistency = {}
    for repetition in range(1, args.repetitions + 1):
        group = [row for row in rows if row["repetition"] == repetition]
        consistency[str(repetition)] = {
            "stdout_bytes_identical": len({row["stdout_bytes_measured"] for row in group}) == 1,
            "stdout_hashes_identical": len({row["stdout_sha256"] for row in group}) == 1,
        }
        if args.app == "sqlite":
            consistency[str(repetition)]["database_bytes_identical"] = len(
                {row.get("database_bytes_measured") for row in group}) == 1
            consistency[str(repetition)]["database_hashes_identical"] = len(
                {row.get("database_sha256") for row in group}) == 1
    (output / "output-consistency.json").write_text(json.dumps(consistency, indent=2) + "\n")
    if args.app == "sqlite" and any(
            not result["stdout_hashes_identical"] or not result["database_hashes_identical"]
            for result in consistency.values()):
        raise SystemExit("SQLite output/database differs across allocator backends; raw results retained")
    print(f"raw application results: {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
