#!/usr/bin/env python3
"""Create paired log-ratio summaries for matching isolated benchmark runs."""

from __future__ import annotations

import argparse
import csv
import json
import math
import pathlib
import statistics


T95 = {1: 12.706, 2: 4.303, 3: 3.182, 4: 2.776, 5: 2.571,
       6: 2.447, 7: 2.365, 8: 2.306, 9: 2.262, 10: 2.228}


def load_runs(root: pathlib.Path) -> dict[tuple, dict]:
    rows = {}
    for path in root.glob("*.json"):
        try:
            row = json.loads(path.read_text())
        except (OSError, json.JSONDecodeError):
            continue
        if "backend" not in row or "scenario" not in row:
            continue
        key = (row["scenario"], int(row["threads"]), int(row["repetition"]),
               row["backend"])
        rows[key] = row
    return rows


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=pathlib.Path, required=True)
    parser.add_argument("--after", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    before, after = load_runs(args.before), load_runs(args.after)
    metrics = ("throughput_ops_s", "duration_ns", "alloc_p50_ns", "alloc_p95_ns",
               "alloc_p99_ns", "free_p50_ns", "free_p95_ns", "free_p99_ns",
               "peak_rss_bytes_measured", "fragmentx_metadata_bytes_reported")
    output = []
    for workload in sorted({k[0] for k in before} & {k[0] for k in after}):
        for threads in sorted({k[1] for k in before if k[0] == workload} &
                              {k[1] for k in after if k[0] == workload}):
            backends = sorted({k[3] for k in before if k[:2] == (workload, threads)} &
                              {k[3] for k in after if k[:2] == (workload, threads)})
            for backend in backends:
                matched = sorted(k for k in before if k[:2] == (workload, threads)
                                 and k[3] == backend and k in after)
                for metric in metrics:
                    pairs = [(before[k].get(metric), after[k].get(metric)) for k in matched]
                    pairs = [(float(a), float(b)) for a, b in pairs
                             if isinstance(a, (int, float)) and isinstance(b, (int, float))
                             and a > 0 and b > 0]
                    if len(pairs) < 2:
                        continue
                    diffs = [math.log(b / a) for a, b in pairs]
                    mean = statistics.mean(diffs)
                    se = statistics.stdev(diffs) / math.sqrt(len(diffs))
                    t = T95.get(len(diffs) - 1, 1.96)
                    lo, hi = mean - t * se, mean + t * se
                    output.append({
                        "scenario": workload, "threads": threads, "backend": backend,
                        "metric": metric, "paired_runs": len(pairs),
                        "before_median": statistics.median(a for a, _ in pairs),
                        "after_median": statistics.median(b for _, b in pairs),
                        "after_vs_before_pct": 100 * (math.exp(mean) - 1),
                        "ci95_low_pct": 100 * (math.exp(lo) - 1),
                        "ci95_high_pct": 100 * (math.exp(hi) - 1),
                    })
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(output[0]) if output else [])
        writer.writeheader()
        writer.writerows(output)
    print(f"wrote {len(output)} paired comparisons to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
