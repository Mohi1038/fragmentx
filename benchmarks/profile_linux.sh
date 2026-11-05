#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <benchmark-executable> [output-prefix] [benchmark-filter]" >&2
  exit 2
fi

executable=$1
prefix=${2:-fragmentx-profile}
filter=${3:-'benchmark_(fragmentx|system)_.*'}
if ! command -v perf >/dev/null 2>&1; then
  echo "Linux profiling requires 'perf' (install the linux-tools/perf package)." >&2
  exit 127
fi

"$executable" "--benchmark_filter=$filter" --benchmark_min_time=3s \
  --benchmark_repetitions=1 \
  --benchmark_out="${prefix}-baseline.json" --benchmark_out_format=json
perf record -F 999 -g --call-graph dwarf -o "${prefix}.perf.data" -- \
  "$executable" "--benchmark_filter=$filter" --benchmark_min_time=10s \
  --benchmark_repetitions=1
perf report --stdio -i "${prefix}.perf.data" > "${prefix}-report.txt"
echo "Wrote ${prefix}-baseline.json, ${prefix}.perf.data, and ${prefix}-report.txt"
