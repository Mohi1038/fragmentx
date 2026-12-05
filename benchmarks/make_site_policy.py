#!/usr/bin/env python3
"""Create a simple site-routing policy from the most frequent trace sites.

This is a reproducibility helper, not an optimizer. It assigns selected sites
to one general-purpose arena and makes no claim about performance benefit.
"""
from __future__ import annotations

import argparse
import collections
import json
import pathlib
import struct

HEADER_SIZE = 48
FLAG_STABLE_SITE_HASHES = 0x02
RECORD_ALLOC = 0x01
RECORD_REALLOC = 0x03
RECORD_END = 0xFF


def read_sites(path: pathlib.Path) -> collections.Counter[int]:
    data = path.read_bytes()
    if len(data) < HEADER_SIZE or data[:8] != b"FXTRACE\0":
        raise ValueError("not a valid FragmentX trace header")
    if not data[12] & FLAG_STABLE_SITE_HASHES:
        raise ValueError("trace does not mark its site hashes as ASLR-stable")
    counts: collections.Counter[int] = collections.Counter()
    offset = HEADER_SIZE
    while offset < len(data):
        if len(data) - offset < 3:
            raise ValueError("truncated record header")
        record_type, length = struct.unpack_from("<BH", data, offset)
        offset += 3
        end = offset + length
        if end > len(data):
            raise ValueError("truncated record payload")
        if record_type == RECORD_ALLOC and length >= 48:
            site = struct.unpack_from("<Q", data, offset + 40)[0]
            if site:
                counts[site] += 1
        elif record_type == RECORD_REALLOC and length >= 64:
            site = struct.unpack_from("<Q", data, offset + 56)[0]
            if site:
                counts[site] += 1
        offset = end
        if record_type == RECORD_END:
            if offset != len(data):
                raise ValueError("trailing bytes after end-of-trace record")
            break
    if not counts:
        raise ValueError("trace contains no site-tagged allocation records")
    return counts


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--top-sites", type=int, default=1)
    parser.add_argument("--arena-bytes", type=int, default=128 * 1024 * 1024)
    args = parser.parse_args()
    if args.top_sites < 1 or args.arena_bytes < 4096:
        parser.error("--top-sites must be positive and --arena-bytes at least 4096")
    try:
        sites = read_sites(args.trace)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    selected = sites.most_common(args.top_sites)
    policy = {
        "version": "1.0",
        "name": "observed-top-site-routing",
        "description": "Diagnostic policy generated from the most frequent stable trace sites; not a performance optimization claim.",
        "strategy": "ObservedSiteRoutingBaseline",
        "cost_value": 0,
        "estimated_improvement": 0,
        "confidence": 1,
        "arenas": [{
            "id": 7,
            "type": "GeneralPurpose",
            "label": "observed-hot-sites",
            "initial_size": args.arena_bytes,
            "object_size": 0,
            "size_classes": [],
            "rationale": "Sites selected by allocation and realloc event frequency in the input trace.",
        }],
        "assignments": [
            {"site_hash": site, "arena_id": 7, "confidence": 1}
            for site, _count in selected
        ],
        "size_class_overrides": [],
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(policy, indent=2) + "\n")
    for site, count in selected:
        print(f"site={site:#018x} events={count}")
    print(f"selected {len(selected)} of {len(sites)} sites; wrote {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
