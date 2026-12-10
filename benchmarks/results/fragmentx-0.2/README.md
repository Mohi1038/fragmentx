# FragmentX 0.2 empirical checkpoint

This directory preserves a small reproducible Linux process-capture smoke run
and its no-improvement optimizer output before the 0.3 fidelity work.

- `linux-echo.fxtrace` is the captured trace for `/bin/echo fragmentx-0.2-checkpoint`.
- `linux-echo-policy.json.report.json` contains the repeated system allocator
  baseline and all four candidate results. No candidate was selected.
- `environment.json` records the build and runtime environment available from
  the validation container.

This is a smoke workload, not a representative allocator benchmark. Its
latencies are one machine/container observation and are not a performance
claim. The trace has not been normalized; pointer addresses are process-local.

The checkout was dirty when recorded. `source_commit` identifies its HEAD, not
all source content used by the build. `workspace_patch_separation` is therefore
`unresolved`; this artifact does not replace the requested clean 0.2 source
commit.
