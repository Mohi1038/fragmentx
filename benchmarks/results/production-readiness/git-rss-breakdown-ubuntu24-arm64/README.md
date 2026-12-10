# Git RSS and arena-region breakdown

This is one Linux arm64 process sample designed to explain the RSS difference;
it is not a timing comparison or a replacement for the five-run workload
benchmark.

## Environment and provenance

- Ubuntu 24.04 arm64 container (Docker Desktop on Apple Silicon), glibc 2.39.
- Source revision `29d7a0981b51ff915fd165bd48ee53fd82b8cd67`, clean at sampling.
- FragmentX preload SHA-256: `0b5b24f028ec0c251890962605c02d3013df9833091d27daaddcaf426ded6f3c`.
- Sampler SHA-256: `273dfd33daa30ef6ee66111e39594754df72e72089ca1a4938f53f4c232d48dd`.
- Git command: `/usr/bin/git -C /src pack-objects --stdout --threads=1`.
- Input object list SHA-256: `97418f95deb9f74cbb01df544ec8522dec07bcb33a7095b1f98d79fcdb3bc0dc`.
- The sampler polled `/proc/<pid>/smaps_rollup` and captured full `smaps` at
  the highest observed RSS, every 5 ms. Peak values below are sampled peaks;
  this polling can miss shorter-lived peaks.

## Measurement

| Backend | Sampled peak RSS | PSS | Private dirty |
|---|---:|---:|---:|
| system malloc | 41,700 KiB (40.72 MiB) | 40,555 KiB | 30,144 KiB |
| FragmentX default | 114,728 KiB (112.04 MiB) | 113,698 KiB | 101,828 KiB |
| Difference | 73,028 KiB (71.32 MiB) | — | — |

The FragmentX peak `smaps` snapshot contains one 98,304 KiB (96 MiB) anonymous
read/write mapping. At the sampled peak, 65,536 KiB (64 MiB) of that mapping
was resident and private dirty. The runtime summary reports **96 MiB active
region capacity** and a **64 MiB summed bump cursor**. The default configuration
creates a 64 MiB general arena and a 32 MiB long-lived arena. Therefore, the
64 MiB resident part of the region mapping accounts for about 90% of the
observed 71.32 MiB RSS gap in this sample. The remaining difference is in
other process mappings and allocator/runtime overhead.

At process exit, FragmentX reported 2,385,311 live requested bytes, 2,386,651
live reserved bytes, and 1,048,640 bytes of metadata. It also reported 54,631
fallback allocations out of 80,489 attempts (67.9%). The 64 MiB cursor is a
monotonic high-water measure: frees do not rewind it. The 96 MiB capacity is
mapped address space, not physical memory; only the sampled `smaps` values
measure resident pages here.

The evidence identifies region high-water retention as the dominant RSS cause
for this Git run. It does not by itself establish why the general arena cursor
reached its full 64 MiB, how much of the mapped region is reusable by a later
allocation, or whether changing region size would improve total workload
behavior. Any tuning must rerun the five-backend workload comparison and
preserve correctness.

## Reproduction

From the repository root inside the same Linux environment, after building the
Release allocator:

```sh
python3 benchmarks/sample_process_memory.py \
  --output /tmp/git-system.json \
  --smaps-output /tmp/git-system.smaps \
  --stdin benchmarks/results/production-readiness/inputs/git-pack-objects-18600085.txt \
  --stdout /dev/null --source-root "$PWD" -- \
  /usr/bin/git -C "$PWD" pack-objects --stdout --threads=1

python3 benchmarks/sample_process_memory.py \
  --output /tmp/git-fragmentx.json \
  --smaps-output /tmp/git-fragmentx.smaps \
  --stdin benchmarks/results/production-readiness/inputs/git-pack-objects-18600085.txt \
  --stdout /dev/null --source-root "$PWD" \
  --env LD_PRELOAD=/absolute/path/to/libfragmentx_malloc.so.0.11.0 \
  --env FRAGMENTX_SUMMARY=1 -- \
  /usr/bin/git -C "$PWD" pack-objects --stdout --threads=1
```

Raw JSON includes the source state, input hash, preload-library hash, command,
sampled mapping breakdown, and runtime summary. Full peak `smaps` snapshots are
retained as `system.smaps` and `fragmentx.smaps` in this directory.
