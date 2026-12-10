# 16 MiB Git run rejected at the original coverage floor

This directory preserves the first 16 MiB candidate attempt using the same
25,000 FragmentX-owned allocation floor as the 64 MiB Git baseline. The runner
recorded the first default-mode process (23,426 owned allocations and 57,063
system-fallback allocations) and exited with status 3 before the five-backend
run could complete. It is not a benchmark comparison and has no paired
analysis. The complete five-run candidate dataset was collected separately
with a 20,000 sanity floor in
[`git-pack-region16-experiment/`](../git-pack-region16-experiment/).

Keeping this rejection makes the change in declared coverage floor explicit;
it must not be mistaken for a passing result at 25,000.
