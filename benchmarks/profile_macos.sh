#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <benchmark-executable> [output-prefix] [benchmark-filter]" >&2
  exit 2
fi

executable=$1
prefix=${2:-fragmentx-profile}
filter=${3:-'benchmark_(fragmentx|system)_.*'}
duration=${FRAGMENTX_PROFILE_SECONDS:-10}

"$executable" "--benchmark_filter=$filter" --benchmark_min_time=3s \
  --benchmark_repetitions=1 --benchmark_out="${prefix}-baseline.json" \
  --benchmark_out_format=json
if xcrun --find xctrace >/dev/null 2>&1; then
  xcrun xctrace record --template 'Time Profiler' --output "${prefix}.trace" \
    --launch -- "$executable" "--benchmark_filter=$filter" \
    --benchmark_min_time="$((duration + 5))s" --benchmark_repetitions=1
  echo "Wrote ${prefix}-baseline.json and ${prefix}.trace"
elif command -v sample >/dev/null 2>&1; then
  "$executable" "--benchmark_filter=$filter" \
    --benchmark_min_time="$((duration + 5))s" --benchmark_repetitions=1 \
    > "${prefix}-profile-run.txt" 2>&1 &
  benchmark_pid=$!
  sample "$benchmark_pid" "$duration" 1 -file "${prefix}.sample.txt"
  wait "$benchmark_pid"
  echo "Wrote ${prefix}-baseline.json, ${prefix}.sample.txt, and ${prefix}-profile-run.txt"
else
  echo "Profiling requires Xcode Instruments (xctrace) or the macOS sample utility." >&2
  exit 127
fi
