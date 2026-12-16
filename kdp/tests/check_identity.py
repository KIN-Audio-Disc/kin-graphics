#!/usr/bin/env python3
"""Negative control for KDP's two-axis identity (CTest `identity-negative-control`).

This is deliberately NOT a macro-to-macro comparison. Every number below is a
literal reviewed at pin time. A stale kdp_version.h, a stale ops.json wire
byte, a generated-header drift, or a stale LIVE identity line in a live doc
fails this gate. The library version and the wire version are checked as
separate literals: neither is derived from the other, and neither is used as
the dependency pin (the commit SHA is).
"""
import json
import re
import sys
from pathlib import Path

LIVE = ("LIVE KDP IDENTITY: wire.version=8; library=0.1.0; "
        "active=36; retired=33; rect=0x13.")
LIBRARY = "0.1.0"
DOCS = [
    "docs/VERSIONING.md",
    "docs/OPS_STREAM.md",
    "docs/KDP_V0.0.1_ADR.md",
    "kdp/README.md",
    "kdp/docs/OPCODE_SWEEP.md",
]
# Old prose is allowed only inside an explicitly marked historical region.
STALE = [
    re.compile(r"wire\.version\s*=\s*[567]\b"),
    re.compile(r"The six-byte header is version \*\*[5-7]\*\*"),
    re.compile(r"wire byte currently 5"),
    re.compile(r"engine version stays 0\.0\.1"),
    re.compile(r"Version `0\.0\.1` is the engine identity"),
]

failures = []


def fail(message):
    failures.append(message)


def check(condition, message):
    if not condition:
        fail(message)


def read(root, rel):
    path = root / rel
    if not path.is_file():
        fail(f"missing identity source: {rel}")
        return ""
    return path.read_text(encoding="utf-8")


def live_lines(text):
    historical = False
    out = []
    for line in text.splitlines():
        if "historical" in line and "begin" in line:
            historical = True
            continue
        if "historical" in line and "end" in line:
            historical = False
            continue
        if not historical:
            out.append(line)
    return out


def main():
    root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else \
        Path(__file__).resolve().parents[2]

    header = read(root, "kdp/include/kdp_version.h")
    for part, want in (("MAJOR", "0U"), ("MINOR", "1U"), ("PATCH", "0U")):
        check(re.search(rf"#define KDP_VERSION_{part}\s+{re.escape(want)}\b",
                        header) is not None,
              f"kdp_version.h: KDP_VERSION_{part} must be literally {want}")
    check(re.search(r'#define KDP_VERSION_STRING\s+"0\.1\.0"', header)
          is not None,
          "kdp_version.h: KDP_VERSION_STRING must be literally 0.1.0")
    check(not re.search(r"wire byte currently 5", header),
          "kdp_version.h still says the wire byte is 5")

    table_text = read(root, "kdp/ops/ops.json")
    # ops.json is THE op authority and its free-text notes name the engine
    # identity too. Any three-part version in it is a library-version claim, so
    # it is held to the same literal: a note left behind by a bump is drift.
    for claim in sorted(set(re.findall(r"\b\d+\.\d+\.\d+\b", table_text))):
        check(claim == LIBRARY,
              f"kdp/ops/ops.json: version claim {claim} must be literally "
              f"{LIBRARY}")
    ops = json.loads(table_text or "{}")
    check(ops.get("wire", {}).get("version") == 8,
          "kdp/ops/ops.json wire.version must be literally 8")
    check(len(ops.get("ops", [])) == 36,
          "kdp/ops/ops.json must have 36 rows")
    check(len(ops.get("wire", {}).get("retired", [])) == 33,
          "kdp/ops/ops.json must have 33 retired rows")
    check(re.search(r"#define GFX_WIRE_VERSION\s+8U\b",
                    read(root, "kdp/ops/generated/ops_wire.h")) is not None,
          "generated ops_wire.h must carry literal wire version 8U")

    golden = read(root, "kdp/tests/fixtures/op-sweep.golden.txt")
    check(re.search(r"^wire 8$", golden, re.M) is not None,
          "op-sweep golden must carry literal wire 8")
    check(re.search(r"^count 36$", golden, re.M) is not None,
          "op-sweep golden must carry literal count 36")

    for rel in DOCS:
        text = read(root, rel)
        if not text:
            continue
        check(text.count(LIVE) == 1,
              f"{rel}: exactly one live literal identity line is required")
        for line in live_lines(text):
            for pattern in STALE:
                if pattern.search(line):
                    fail(f"{rel}: stale live number: {line.strip()}")

    if failures:
        for message in failures:
            print(f"identity-negative-control FAIL: {message}")
        print(f"FAILURES: {len(failures)}")
        return 1
    print("OK identity-negative-control: wire 8 / library 0.1.0, independent")
    return 0


if __name__ == "__main__":
    sys.exit(main())
