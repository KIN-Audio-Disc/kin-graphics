#!/usr/bin/env python3
"""kdp/tools/proof/proof.py — one atomic, content-addressed proof of the KDP wire surface.

CLAIM
    "the committed KDP wire surface is byte-derivable from kdp/ops/ops.json"
    at whatever wire version that file declares (v8 today; v9/v10 later need no
    code change here — the claim name and the key are derived from the table).

WHY
    Three guards already prove this: genops --check (authority + mirror),
    opsweep --check (golden), and check_identity.py (independent literals).
    Running all three on every edit is the slow path; trusting a memory of a
    green run is the unsafe path. This tool records WHICH INPUT BYTES a green
    run proved. Unchanged bytes -> PROVEN, guards not re-run. Any changed byte
    -> COLD, all three guards run again and are named. A skip is loud.

KEY
    sha256 of a canonical JSON object:
      {"claim_format": 1, "claim": "kdp.vN.identity",
       "inputs": {relative path: sha256(file bytes), ...},
       "pinned_commit": <string or null>}
    A generator's identity is its bytes. If a generator ever declares an
    explicit version, put it in this key and bump claim_format.

CACHE
    kdp/.proof/kdp.vN.identity.json -- gitignored, local, disposable. A cache
    that is missing, unreadable, corrupt or for a different key is COLD, never
    proof. CI starts cold and runs every guard; the cache buys local iteration.

USAGE
    python3 kdp/tools/proof/proof.py
    python3 kdp/tools/proof/proof.py --pinned-commit <sha>   # bind a sibling pin
    python3 kdp/tools/proof/proof.py --force                  # re-run and re-key
    python3 kdp/tools/proof/proof.py --show                    # key + inputs only
    python3 kdp/tools/proof/proof_selftest.py                  # unit checks

No gate is modified by this tool. It is a caching layer over checks that
already exist, not a new authority and not a new permission.
"""
import argparse
import glob
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

CLAIM_FORMAT = 1
ROOT = Path(__file__).resolve().parents[3]
CACHE_DIR = ROOT / "kdp" / ".proof"

# Every byte that can change the answer. A file that is absent is hashed as
# "MISSING" so the key still changes and the guard that needs it fails loudly.
FILES = (
    "kdp/ops/ops.json",
    "kdp/tools/genops/genops.py",
    "kdp/tools/opsweep/opsweep.py",
    "kdp/tests/check_identity.py",
    "kdp/tests/fixtures/op-sweep.golden.txt",
    "kdp/include/kdp_version.h",
    "gyrfalcon/tools/genops/genops.py",
    "gyrfalcon/ops/ops.json",
    "docs/VERSIONING.md",
    "docs/OPS_STREAM.md",
    "docs/KDP_V0.0.1_ADR.md",
    "kdp/README.md",
    "kdp/docs/OPCODE_SWEEP.md",
)
# Enumerated, not trusted: a NEW generated artefact must change the key too.
DIRS = ("kdp/ops/generated", "gyrfalcon/ops/generated")

GUARDS = (
    ("genops-authority",
     (sys.executable, "kdp/tools/genops/genops.py", "--check", "--mirror", "gyrfalcon")),
    ("op-sweep-byte-identity",
     (sys.executable, "kdp/tools/opsweep/opsweep.py", "--check")),
    ("identity-negative-control",
     (sys.executable, "kdp/tests/check_identity.py", str(ROOT))),
)


def emit(message):
    print("proof: " + message)


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def input_paths(root):
    """Sorted relative paths of every input, files plus enumerated dirs."""
    paths = list(FILES)
    for directory in DIRS:
        pattern = os.path.join(str(root), directory, "**", "*")
        paths.extend(
            os.path.relpath(p, str(root))
            for p in sorted(glob.glob(pattern, recursive=True))
            if os.path.isfile(p)
        )
    return sorted(set(paths))


def collect(root):
    """Map every input path to a content hash, including absent inputs."""
    inputs = {}
    for rel in input_paths(root):
        path = Path(root) / rel
        try:
            inputs[rel] = sha_bytes(path.read_bytes())
        except OSError:
            inputs[rel] = "MISSING"
    return inputs


def wire_version(root):
    """The claim is named by the authority, never by a literal in this tool."""
    table = (Path(root) / "kdp/ops/ops.json").read_text(encoding="utf-8")
    version = json.loads(table).get("wire", {}).get("version")
    if not isinstance(version, int):
        raise SystemExit("proof: ops.json has no integer wire.version")
    return version


def claim_name(root):
    return "kdp.v%d.identity" % wire_version(root)


def compute_key(claim, inputs, pinned_commit=None):
    payload = {
        "claim_format": CLAIM_FORMAT,
        "claim": claim,
        "inputs": inputs,
        "pinned_commit": pinned_commit,
    }
    canonical = json.dumps(payload, sort_keys=True, separators=(",", ":"))
    return sha_bytes(canonical.encode("utf-8"))


def cache_path(root):
    return Path(root) / "kdp" / ".proof"


def proof_file(root, claim):
    return cache_path(root) / (claim + ".json")


def read_cached(path, key):
    """True only for a well-formed, matching, green proof. Never trusts stale."""
    try:
        record = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return (record.get("claim_format") == CLAIM_FORMAT
            and record.get("key") == key
            and record.get("ok") is True)


def write_cache(path, claim, key, inputs, pinned_commit, results):
    record = {
        "claim_format": CLAIM_FORMAT,
        "claim": claim,
        "key": key,
        "ok": True,
        "pinned_commit": pinned_commit,
        "inputs": inputs,
        "guards": [{"name": name, "rc": rc, "tail": out.strip()[-2000:]}
                   for name, rc, out in results],
    }
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    tmp = str(path) + ".tmp"
    with open(tmp, "w", encoding="utf-8") as handle:
        json.dump(record, handle, sort_keys=True, indent=2)
        handle.write("\n")
    os.replace(tmp, path)


def run_guards(root):
    """Run the three existing checks in order; nothing is skipped silently."""
    results = []
    for name, argv in GUARDS:
        try:
            run = subprocess.run(argv, cwd=str(root), capture_output=True,
                                 text=True, timeout=600)
            rc, out = run.returncode, (run.stdout + run.stderr)
        except (OSError, subprocess.TimeoutExpired) as exc:
            rc, out = 1, "guard could not run: %s\n" % exc
        emit("GUARD %s -> %s" % (name, "PASS" if rc == 0 else "FAIL"))
        if out.strip():
            for line in out.strip().splitlines()[-12:]:
                print("       " + line)
        results.append((name, rc, out))
        if rc != 0:
            break
    return results


def prove(root, key, path, runner, *, force=False, claim=None, on_success=None):
    """Return 0 on PROVEN/PROVED, 1 on a failing guard. Injectable for tests."""
    claim = claim or claim_name(root)
    if not force and read_cached(path, key):
        emit("PROVEN %s key=%s (guards not re-run)" % (claim, key[:16]))
        return 0
    emit("COLD %s key=%s (guards will run)" % (claim, key[:16]))
    results = runner(root)
    if any(rc != 0 for _, rc, _ in results):
        emit("FAILED %s -- no proof written" % claim)
        return 1
    if on_success is not None:
        on_success(results)
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--pinned-commit", metavar="SHA", default=None,
                        help="bind the sibling pin into the proof key")
    parser.add_argument("--force", action="store_true",
                        help="re-run every guard and refresh the cache")
    parser.add_argument("--show", action="store_true",
                        help="print the claim, key and inputs, then exit")
    args = parser.parse_args(argv)

    claim = claim_name(ROOT)
    inputs = collect(ROOT)
    key = compute_key(claim, inputs, args.pinned_commit)
    emit("claim=%s key=%s inputs=%d" % (claim, key, len(inputs)))

    if args.show:
        for rel in input_paths(ROOT):
            print("  %s  %s" % (inputs[rel], rel))
        return 0

    path = proof_file(ROOT, claim)

    def persist(results):
        write_cache(path, claim, key, inputs, args.pinned_commit, results)
        emit("PROVED %s -> %s" % (claim, os.path.relpath(path, ROOT)))

    return prove(ROOT, key, path, run_guards, force=args.force,
                 claim=claim, on_success=persist)


if __name__ == "__main__":
    sys.exit(main())
