#!/usr/bin/env python3
"""Summarize fresh-process paired system/FragmentX replay measurements."""
from __future__ import annotations

import argparse
import json
import math
import pathlib
import statistics

T95 = {1: 12.706, 2: 4.303, 3: 3.182, 4: 2.776, 5: 2.571,
       6: 2.447, 7: 2.365, 8: 2.306, 9: 2.262, 10: 2.228}


def summarize(values: list[float]) -> dict:
    logs = [math.log(value) for value in values]
    mean = statistics.mean(logs)
    se = statistics.stdev(logs) / math.sqrt(len(logs)) if len(logs) > 1 else 0.0
    t = T95.get(len(logs) - 1, 1.96)
    return {"geometric_mean_ratio": math.exp(mean),
            "ratio_ci95_low": math.exp(mean - t * se),
            "ratio_ci95_high": math.exp(mean + t * se)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result_dir", type=pathlib.Path)
    args = parser.parse_args()
    rows = json.loads((args.result_dir / "results.json").read_text())
    output = {
        "fresh_processes": len(rows),
        "trace_multithreaded": rows[0]["trace_multithreaded"],
        "replayed_concurrently": False,
        "latency_ratio_fragmentx_over_system": summarize([
            row["fragmentx_vs_system_latency_ratio_derived"] for row in rows]),
        "fragmentx_latency_ns_per_op_median": statistics.median(
            row["fragmentx_latency_ns_per_op_measured"] for row in rows),
        "system_latency_ns_per_op_median": statistics.median(
            row["system_latency_ns_per_op_measured"] for row in rows),
        "fragmentx_internal_fragmentation_pct_median": statistics.median(
            row["fragmentx_internal_fragmentation_pct_derived"] for row in rows),
        "system_internal_fragmentation_pct_median": statistics.median(
            row["system_internal_fragmentation_pct_derived_or_allocator_reported"] for row in rows),
        "fragmentx_reserved_region_slack_bytes_median": statistics.median(
            row["fragmentx_reserved_region_slack_bytes_measured_as_virtual_reservation"] for row in rows),
        "scope": "trace replay only; not application runtime, RSS, or concurrent schedule validation",
    }
    path = args.result_dir / "paired-analysis.json"
    path.write_text(json.dumps(output, indent=2) + "\n")
    print(path.read_text(), end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
