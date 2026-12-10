# Intermediate Git runs using an attempt-count floor

These five-run records predate the ownership-aware coverage gate. The runner
compared its declared floor against total allocation attempts, including
requests that fell back to system malloc. In the default run, 54,630 of 80,488
requests fell back; in policy mode, 29,420 of 80,489 fell back. The records are
preserved for methodology history but are superseded by the sibling
`git-pack-ubuntu24-arm64-owned-gated` directory. Do not treat total attempt
counts as proof of FragmentX-owned allocation coverage.
