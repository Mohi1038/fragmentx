# Intermediate SQLite runs using an attempt-count floor

These five-run records predate the ownership-aware coverage gate. The runner
compared its declared floor against total allocation attempts, including
requests that fell back to system malloc. The records are preserved for
methodology history but are superseded by the sibling
`sqlite-ubuntu24-arm64-owned-gated` directory and must not be treated as proof
that all counted allocations were served by FragmentX.
