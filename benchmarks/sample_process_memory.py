#!/usr/bin/env python3
"""Sample one process's Linux /proc memory and save the peak smaps snapshot."""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import pathlib
import platform
import re
import subprocess
import sys
import tempfile
import time


ROLLUP_FIELDS = {"Rss", "Pss", "Private_Dirty", "Anonymous", "Swap"}
MAP_HEADER = re.compile(r"^[0-9a-f]+-[0-9a-f]+\s+")


def parse_kib_fields(text: str) -> dict[str, int]:
    values: dict[str, int] = {}
    for line in text.splitlines():
        key, separator, remainder = line.partition(":")
        if separator and key in ROLLUP_FIELDS:
            fields = remainder.split()
            if fields:
                values[key] = int(fields[0])
    return values


def parse_mappings(text: str) -> list[dict[str, object]]:
    mappings: list[dict[str, object]] = []
    current: dict[str, object] | None = None
    for line in text.splitlines():
        if MAP_HEADER.match(line):
            if current is not None:
                mappings.append(current)
            parts = line.split(None, 5)
            start, end = parts[0].split("-", 1)
            current = {
                "size_kib": (int(end, 16) - int(start, 16)) // 1024,
                "permissions": parts[1],
                "name": parts[5] if len(parts) > 5 else "[anonymous]",
                "rss_kib": 0,
                "private_dirty_kib": 0,
            }
        elif current is not None:
            key, separator, remainder = line.partition(":")
            if separator and key in {"Rss", "Private_Dirty"}:
                fields = remainder.split()
                if fields:
                    output_key = "rss_kib" if key == "Rss" else "private_dirty_kib"
                    current[output_key] = int(fields[0])
    if current is not None:
        mappings.append(current)
    return mappings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--smaps-output", type=pathlib.Path, required=True)
    parser.add_argument("--stdin", type=pathlib.Path)
    parser.add_argument("--stdout", type=pathlib.Path)
    parser.add_argument("--source-root", type=pathlib.Path)
    parser.add_argument("--sample-interval-ms", type=float, default=5.0)
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()

    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        parser.error("provide a command after --")
    if args.sample_interval_ms <= 0:
        parser.error("--sample-interval-ms must be positive")

    child_env = os.environ.copy()
    for item in args.env:
        key, separator, value = item.partition("=")
        if not separator or not key:
            parser.error(f"invalid --env value: {item!r}")
        child_env[key] = value

    input_sha256 = None
    input_bytes = None
    if args.stdin:
        digest = hashlib.sha256()
        input_bytes = 0
        with args.stdin.open("rb") as input_file:
            for chunk in iter(lambda: input_file.read(1024 * 1024), b""):
                digest.update(chunk)
                input_bytes += len(chunk)
        input_sha256 = digest.hexdigest()

    source_revision = None
    source_dirty = None
    if args.source_root:
        revision = subprocess.run(
            ["git", "-C", str(args.source_root), "rev-parse", "HEAD"],
            check=True, capture_output=True, text=True,
        )
        dirty = subprocess.run(
            ["git", "-C", str(args.source_root), "status", "--porcelain"],
            check=True, capture_output=True, text=True,
        )
        source_revision = revision.stdout.strip()
        source_dirty = bool(dirty.stdout.strip())

    preload_hashes = {}
    for item in child_env.get("LD_PRELOAD", "").split(":"):
        if item and pathlib.Path(item).is_file():
            digest = hashlib.sha256(pathlib.Path(item).read_bytes()).hexdigest()
            preload_hashes[item] = digest

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.smaps_output.parent.mkdir(parents=True, exist_ok=True)
    stdin_file = args.stdin.open("rb") if args.stdin else subprocess.DEVNULL
    stdout_file = args.stdout.open("wb") if args.stdout else subprocess.DEVNULL
    try:
        with tempfile.TemporaryFile(mode="w+b") as stderr_file:
            started_at_utc = datetime.datetime.now(datetime.timezone.utc).isoformat()
            start_ns = time.monotonic_ns()
            child = subprocess.Popen(
                command,
                stdin=stdin_file,
                stdout=stdout_file,
                stderr=stderr_file,
                env=child_env,
            )
            peak_rollup: dict[str, int] = {}
            peak_smaps = ""
            sample_count = 0
            interval = args.sample_interval_ms / 1000.0
            while child.poll() is None:
                proc = pathlib.Path(f"/proc/{child.pid}")
                try:
                    rollup_text = (proc / "smaps_rollup").read_text()
                    rollup = parse_kib_fields(rollup_text)
                    sample_count += 1
                    if rollup.get("Rss", 0) > peak_rollup.get("Rss", -1):
                        peak_rollup = rollup
                        peak_smaps = (proc / "smaps").read_text()
                except FileNotFoundError:
                    pass
                time.sleep(interval)
            return_code = child.wait()
            stderr_file.seek(0)
            stderr_text = stderr_file.read().decode(errors="replace")
    finally:
        if args.stdin:
            stdin_file.close()
        if args.stdout:
            stdout_file.close()

    args.smaps_output.write_text(peak_smaps)
    mappings = parse_mappings(peak_smaps)
    result = {
        "started_at_utc": started_at_utc,
        "command": command,
        "input_path": str(args.stdin) if args.stdin else None,
        "input_bytes": input_bytes,
        "input_sha256": input_sha256,
        "source_revision": source_revision,
        "source_dirty": source_dirty,
        "preload_library_sha256": preload_hashes,
        "environment_overrides": args.env,
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": sys.version,
        "sample_interval_ms": args.sample_interval_ms,
        "sample_count": sample_count,
        "elapsed_ns_measured": time.monotonic_ns() - start_ns,
        "peak_smaps_rollup_kib_measured": peak_rollup,
        "largest_mappings_at_peak_measured": sorted(
            mappings,
            key=lambda mapping: int(mapping["rss_kib"]),
            reverse=True,
        )[:20],
        "return_code": return_code,
        "stderr": stderr_text,
        "peak_smaps_path": str(args.smaps_output),
    }
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({
        "return_code": return_code,
        "sample_count": sample_count,
        "peak_smaps_rollup_kib_measured": peak_rollup,
        "largest_mappings_at_peak_measured": result[
            "largest_mappings_at_peak_measured"
        ][:3],
    }, indent=2))
    return return_code


if __name__ == "__main__":
    raise SystemExit(main())
