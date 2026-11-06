#!/usr/bin/env python3
"""Run validated FragmentX/system trace replays in fresh processes."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import pathlib
import platform
import re
import subprocess
import sys
import time

SYSTEM = re.compile(r"System allocator: ([0-9.eE+-]+) ns/op, ([0-9.eE+-]+) ops/s, peak live ([0-9]+) B, internal fragmentation ([0-9.eE+-]+)%")
FRAGMENTX = re.compile(r"FragmentX:\s+([0-9.eE+-]+) ns/op, ([0-9.eE+-]+) ops/s, peak live ([0-9]+) B, internal fragmentation ([0-9.eE+-]+)%")
SLACK = re.compile(r"FragmentX reserved-region slack bytes: ([0-9]+)")
MULTI = re.compile(r"Source trace multithreaded: (yes|no)")


def sha256(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fragmentx", type=pathlib.Path, required=True)
    parser.add_argument("--trace", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--runs-per-process", type=int, default=5)
    args = parser.parse_args()
    binary, trace = args.fragmentx.resolve(), args.trace.resolve()
    if not binary.is_file() or not trace.is_file():
        parser.error("FragmentX executable and trace must exist")
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    metadata = {
        "timestamp": dt.datetime.now().astimezone().isoformat(),
        "platform": platform.platform(), "machine": platform.machine(),
        "logical_cpus": os.cpu_count(), "python": sys.version,
        "source_revision": revision,
        "source_dirty": bool(subprocess.check_output(["git", "status", "--porcelain"], text=True).strip()),
        "fragmentx_executable": str(binary), "fragmentx_sha256": sha256(binary),
        "trace": str(trace), "trace_sha256": sha256(trace),
        "fresh_process_repetitions": args.repetitions,
        "replay_runs_per_process": args.runs_per_process,
        "scope": "serial ordered trace replay; not application execution or schedule reproduction",
    }
    (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    rows = []
    for repetition in range(1, args.repetitions + 1):
        command = [str(binary), "benchmark", str(trace), "--runs", str(args.runs_per_process)]
        start = time.perf_counter_ns()
        run = subprocess.run(command, text=True, capture_output=True, check=False)
        duration = time.perf_counter_ns() - start
        stem = f"replay-r{repetition}"
        (output / f"{stem}.stdout").write_text(run.stdout)
        (output / f"{stem}.stderr").write_text(run.stderr)
        if run.returncode != 0:
            raise SystemExit(f"trace replay validation failed on repetition {repetition}: {run.stderr}")
        system, fragmentx = SYSTEM.search(run.stdout), FRAGMENTX.search(run.stdout)
        slack, multi = SLACK.search(run.stdout), MULTI.search(run.stdout)
        if not all((system, fragmentx, slack, multi)):
            raise SystemExit(f"could not parse complete replay result on repetition {repetition}")
        def values(match: re.Match[str]) -> tuple[float, float, int, float]:
            return float(match[1]), float(match[2]), int(match[3]), float(match[4])
        s_latency, s_throughput, s_live, s_frag = values(system)
        f_latency, f_throughput, f_live, f_frag = values(fragmentx)
        rows.append({
            "repetition": repetition, "command": command, "exit_code": run.returncode,
            "process_duration_ns_measured": duration,
            "trace_multithreaded": multi[1] == "yes",
            "replayed_concurrently": False,
            "system_latency_ns_per_op_measured": s_latency,
            "system_throughput_ops_s_derived": s_throughput,
            "system_peak_live_requested_bytes_measured": s_live,
            "system_internal_fragmentation_pct_derived_or_allocator_reported": s_frag,
            "fragmentx_latency_ns_per_op_measured": f_latency,
            "fragmentx_throughput_ops_s_derived": f_throughput,
            "fragmentx_peak_live_requested_bytes_measured": f_live,
            "fragmentx_internal_fragmentation_pct_derived": f_frag,
            "fragmentx_reserved_region_slack_bytes_measured_as_virtual_reservation": int(slack[1]),
            "fragmentx_vs_system_latency_ratio_derived": f_latency / s_latency,
        })
    (output / "results.json").write_text(json.dumps(rows, indent=2) + "\n")
    print(f"raw replay results: {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
