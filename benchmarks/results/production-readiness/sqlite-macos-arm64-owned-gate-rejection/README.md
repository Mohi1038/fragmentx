# macOS SQLite FragmentX-owned allocation gate rejection

The current runner requires a lower bound on allocations actually served by
FragmentX, computed as total allocator requests minus system-fallback
allocations. The native Homebrew SQLite workload reported 151 FragmentX-owned
allocations and zero fallbacks. With a declared floor of 1,000, the runner
preserved the first system and FragmentX process records and stopped with
status 3 before paired analysis. This is the expected result.

This count floor still cannot detect every unobserved allocation API. The
profile in `../sqlite-macos-arm64/profile/` shows SQLite's direct allocator
zone traffic bypassing the current shim, so this workload is not a valid
FragmentX allocator performance comparison.
