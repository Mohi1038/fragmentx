# FragmentX milestone source provenance

## Recoverable history

The committed history currently ends at `03d0950` (`Fix Linux policy library
linking`), preceded by `813a095` (`Add cross-platform CI and allocator
validation`). The committed source identifies itself as 0.1.0. At the start of
the 0.4 work, the working tree already contained the accumulated 0.2/0.3
implementation across tracked modifications and untracked source/tests. Those
changes had no separate milestone commits. The 0.2 and 0.3 benchmark artifacts
were also ignored by Git.

The existing state cannot be split into exact historical 0.2 and 0.3 patches:
both changed `allocator.cpp`, optimizer and CLI code, and Git records only the
combined diff from `03d0950`. A clean 0.2 commit reconstructed from it would
invent provenance. This document does not make that claim.

## Known feature-to-source map

The following is a source ownership map based on current behavior and the
surviving 0.2/0.3 artifact notes. It identifies current code by feature; it is
not a commit-level attribution of each line.

| Feature area | Current implementation paths |
|---|---|
| Empirical replay, candidate evaluation and reports (0.2 onward) | `src/optimizer/trace_replay.cpp`, `src/optimizer/policy_evaluator.cpp`, `src/optimizer/policy_search.cpp`, `src/optimizer/candidate_generator.cpp`, `src/cli/commands.cpp`, `include/fragmentx/optimizer.hpp` |
| Replay/allocator benchmark harness (0.2 onward) | `benchmarks/allocator_benchmarks.cpp`, `benchmarks/run_benchmarks.py`, `benchmarks/README.md`, `benchmarks/CMakeLists.txt` |
| Trace v1.2, realloc/alignment/failure and capture summaries (0.3) | `include/fragmentx/trace.hpp`, `src/capture/trace_reader.cpp`, `src/capture/trace_writer.cpp`, `src/capture/interposition.cpp`, `src/capture/interposition_macos.cpp`, `src/capture/event_recorder.cpp`, `src/capture/allocation_hooks.cpp` |
| Source instrumentation fallback and capture accounting (0.3) | `include/fragmentx/instrumentation.hpp`, `include/fragmentx/capture.hpp`, `src/capture/capture_session.cpp` |
| Safe policy arena replacement and pointer metadata (0.3) | `src/runtime/allocator.cpp`, `src/runtime/arena_manager.cpp`, `src/runtime/arena_manager.hpp`, `src/runtime/metadata_store.cpp`, `src/runtime/metadata_store.hpp`, `src/runtime/allocation_router.cpp` |
| Correctness tests and empirical notes (0.2/0.3) | `tests/unit/test_policy_replay.cpp`, `tests/unit/test_metadata_store.cpp`, `tests/unit/test_capture_session.cpp`, `tests/unit/test_trace_writer.cpp`, `tests/unit/test_allocator.cpp`, `docs/empirical-optimization.md` |

## Preserved accumulated baseline

The full accumulated pre-0.4 tree is preserved as Git snapshot
`fragmentx-0.3-accumulated` (commit message explicitly says milestone
boundaries are mixed). The source state, 0.2/0.3 trace/report artifacts and
their environment notes are included. This gives future work a clean parent
commit without rewriting history or manufacturing a 0.2 boundary. The exact
0.2-to-0.3 transition remains unrecoverable; future milestone changes must be
committed separately from this snapshot.
