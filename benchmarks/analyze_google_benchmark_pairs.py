#!/usr/bin/env python3
"""Summarize paired fresh-process Google Benchmark JSON result directories."""

from __future__ import annotations

import argparse
import csv
import glob
import json
import math
import pathlib
import statistics

T95_DF4 = 2.776


def read_runs(path: pathlib.Path) -> list[dict[str, dict]]:
    runs = []
    for filename in sorted(glob.glob(str(path / "run-*.json"))):
        data = json.loads(pathlib.Path(filename).read_text())
        runs.append({item["name"]: item for item in data["benchmarks"]
                     if item.get("run_type") != "aggregate"})
    return runs


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=pathlib.Path, required=True)
    parser.add_argument("--after", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    before, after = read_runs(args.before), read_runs(args.after)
    metrics = ("real_time", "cpu_time", "items_per_second", "metadata_bytes",
               "metadata_bytes_per_live_entry", "default_capacity_metadata_bytes",
               "default_capacity_table_slots", "default_capacity_shards",
               "successful_probe_p95", "successful_probe_max", "table_slots",
               "live_entries", "tombstones")
    rows = []
    for index, (b_run, a_run) in enumerate(zip(before, after), start=1):
        for name in sorted(b_run.keys() & a_run.keys()):
            b, a = b_run[name], a_run[name]
            for metric in metrics:
                bv = b.get(metric, b.get("counters", {}).get(metric))
                av = a.get(metric, a.get("counters", {}).get(metric))
                if not isinstance(bv, (int, float)) or not isinstance(av, (int, float)):
                    continue
                rows.append((index, name, metric, float(bv), float(av)))
    grouped: dict[tuple[str, str], list[tuple[float, float]]] = {}
    for _, name, metric, b, a in rows:
        if b > 0 and a > 0:
            grouped.setdefault((name, metric), []).append((b, a))
    output = []
    for (name, metric), pairs in sorted(grouped.items()):
        logs = [math.log(a / b) for b, a in pairs]
        mean = statistics.mean(logs)
        se = statistics.stdev(logs) / math.sqrt(len(logs)) if len(logs) > 1 else 0.0
        crit = T95_DF4 if len(logs) == 5 else 1.96
        output.append({
            "benchmark": name, "metric": metric, "paired_processes": len(logs),
            "before_median": statistics.median(b for b, _ in pairs),
            "after_median": statistics.median(a for _, a in pairs),
            "after_vs_before_pct": 100 * (math.exp(mean) - 1),
            "ci95_low_pct": 100 * (math.exp(mean - crit * se) - 1),
            "ci95_high_pct": 100 * (math.exp(mean + crit * se) - 1),
        })
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(output[0]) if output else [])
        writer.writeheader()
        writer.writerows(output)
    print(f"wrote {len(output)} paired component summaries to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
