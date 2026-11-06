#!/usr/bin/env python3
"""Report raw .fxtrace event, thread, and capture-summary counts.

This checks framing and reports record totals; semantic ownership/realloc
validation is delegated to `fragmentx benchmark`, which rejects invalid traces.
Payload sizes and offsets mirror the packed public structs in trace.hpp.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import struct
import sys

HEADER = struct.Struct("<8sHBB4sQQQ8s")
RECORD = struct.Struct("<BH")
EXPECTED = {1: {68, 60}, 2: {32}, 3: {88}, 4: None, 5: None,
            6: None, 7: {56}, 8: {16}, 255: {0}}
THREAD_OFFSET = {1: 48, 2: 24, 3: 64, 7: 40}


def inspect(path: pathlib.Path) -> dict:
    counts = {"alloc": 0, "free": 0, "realloc": 0, "failure": 0,
              "site_table": 0, "stats": 0, "marker": 0}
    threads: set[int] = set()
    event_ids: set[int] = set()
    duplicate_event_ids = 0
    summary = None
    with path.open("rb") as stream:
        header = stream.read(HEADER.size)
        if len(header) != HEADER.size:
            raise ValueError("truncated trace header")
        magic, version, pointer_size, os_code, flags, *_ = HEADER.unpack(header)
        if magic != b"FXTRACE\0":
            raise ValueError("bad trace magic")
        saw_end = False
        while True:
            record_header = stream.read(RECORD.size)
            if len(record_header) != RECORD.size:
                raise ValueError("missing or truncated end record")
            record_type, length = RECORD.unpack(record_header)
            if record_type not in EXPECTED:
                raise ValueError(f"unknown record type {record_type}")
            accepted = EXPECTED[record_type]
            if accepted is not None and length not in accepted:
                raise ValueError(f"invalid payload size {length} for record {record_type}")
            payload = stream.read(length)
            if len(payload) != length:
                raise ValueError("truncated record payload")
            if record_type == 255:
                saw_end = True
                if stream.read(1):
                    raise ValueError("trailing bytes after end record")
                break
            name = {1: "alloc", 2: "free", 3: "realloc", 4: "site_table",
                    5: "stats", 6: "marker", 7: "failure"}.get(record_type)
            if name:
                counts[name] += 1
            if record_type in THREAD_OFFSET:
                event_id = struct.unpack_from("<Q", payload, 0)[0]
                if event_id in event_ids:
                    duplicate_event_ids += 1
                event_ids.add(event_id)
                thread_id = struct.unpack_from("<Q", payload, THREAD_OFFSET[record_type])[0]
                threads.add(thread_id)
            if record_type == 8:
                if summary is not None or length != 16:
                    raise ValueError("duplicate or malformed capture summary")
                summary = dict(zip(("dropped_events", "write_failures"),
                                   struct.unpack("<QQ", payload)))
    if not saw_end:
        raise ValueError("missing end sentinel")
    if (version & 0xff) >= 2 and summary is None:
        raise ValueError("missing v1.2 capture summary")
    return {
        "trace": str(path), "trace_bytes": path.stat().st_size,
        "format_version": f"{version >> 8}.{version & 0xff}",
        "pointer_size_bytes": pointer_size, "platform_code": os_code,
        "header_flags": list(flags), "record_counts": counts,
        "memory_event_records": sum(counts[k] for k in ("alloc", "free", "realloc", "failure")),
        "distinct_thread_ids": len(threads),
        "process_ids": sorted({value >> 32 for value in threads}),
        "duplicate_event_ids": duplicate_event_ids,
        "capture_summary": summary,
        "framing_valid": True,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=pathlib.Path)
    parser.add_argument("--output", type=pathlib.Path)
    args = parser.parse_args()
    try:
        result = inspect(args.trace)
    except (OSError, ValueError, struct.error) as exc:
        print(f"invalid trace framing: {exc}", file=sys.stderr)
        return 1
    output = json.dumps(result, indent=2) + "\n"
    if args.output:
        args.output.write_text(output)
    else:
        print(output, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
