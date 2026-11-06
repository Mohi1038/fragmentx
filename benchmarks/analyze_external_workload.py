#!/usr/bin/env python3
"""Compute paired log-ratio summaries against the system allocator."""
from __future__ import annotations

import argparse
import csv
import json
import math
import pathlib
import statistics

T95 = {1: 12.706, 2: 4.303, 3: 3.182, 4: 2.776, 5: 2.571,
       6: 2.447, 7: 2.365, 8: 2.306, 9: 2.262, 10: 2.228}
METRICS = ("elapsed_ns_measured", "work_units_per_second_derived",
           "child_user_cpu_ns_measured", "child_system_cpu_ns_measured",
           "peak_rss_bytes_measured", "stdout_bytes_measured")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result_dir", type=pathlib.Path)
    parser.add_argument("--output", type=pathlib.Path)
    args = parser.parse_args()
    data = json.loads((args.result_dir / "results.json").read_text())
    system = {row["repetition"]: row for row in data if row["backend"] == "system"}
    output = []
    for backend in sorted({row["backend"] for row in data} - {"system"}):
        candidate = {row["repetition"]: row for row in data if row["backend"] == backend}
        pairs = [(system[n], candidate[n]) for n in sorted(system.keys() & candidate.keys())]
        for metric in METRICS:
            values = [(float(a[metric]), float(b[metric])) for a, b in pairs
                      if float(a[metric]) > 0 and float(b[metric]) > 0]
            if len(values) < 2:
                continue
            diffs = [math.log(after / before) for before, after in values]
            mean = statistics.mean(diffs)
            se = statistics.stdev(diffs) / math.sqrt(len(diffs))
            t = T95.get(len(diffs) - 1, 1.96)
            output.append({
                "backend": backend, "metric": metric, "paired_runs": len(diffs),
                "system_median": statistics.median(a for a, _ in values),
                "candidate_median": statistics.median(b for _, b in values),
                "candidate_vs_system_ratio": math.exp(mean),
                "ratio_ci95_low": math.exp(mean - t * se),
                "ratio_ci95_high": math.exp(mean + t * se),
            })
    path = args.output or args.result_dir / "paired-analysis.csv"
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(output[0]) if output else [])
        writer.writeheader()
        writer.writerows(output)
    print(f"wrote {len(output)} paired comparisons to {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
