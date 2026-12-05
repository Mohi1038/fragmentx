# Deliberately rejected macOS SQLite allocator run

The current external-workload runner was given a declared minimum of 1,000
FragmentX allocations for the 20,000-row SQLite workload. System malloc
completed repetition 1. FragmentX reported 151 allocations, so the runner
preserved its raw result and stopped with status 3 before producing a paired
analysis. This is the expected result and demonstrates that a partial
interposition run is rejected by the coverage floor.

The floor is an application-specific sanity check, not proof of full allocator
API coverage. The accompanying profile under
`../sqlite-macos-arm64/profile/` shows why this target fails the declared
floor: SQLite calls allocator-zone APIs that the current FragmentX replacement
does not cover.
