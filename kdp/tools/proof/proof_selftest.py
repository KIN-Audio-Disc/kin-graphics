#!/usr/bin/env python3
"""Unit checks for proof.py. No repo gate, no guards, no writes outside tmp."""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import proof as P  # noqa: E402


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        (root / "kdp/ops").mkdir(parents=True)
        (root / "kdp/ops/ops.json").write_text(
            json.dumps({"wire": {"version": 8}}), encoding="utf-8")

        check(P.wire_version(root) == 8, "wire version read from ops.json")
        check(P.claim_name(root) == "kdp.v8.identity",
              "claim name must follow the table, not a literal")

        v8 = P.collect(root)
        key8 = P.compute_key("kdp.v8.identity", v8, None)
        check(key8 == P.compute_key("kdp.v8.identity", v8, None),
              "same bytes must give the same key")

        (root / "kdp/ops/ops.json").write_text(
            json.dumps({"wire": {"version": 9}}), encoding="utf-8")
        v9 = P.collect(root)
        check(P.claim_name(root) == "kdp.v9.identity", "v9 must rename the claim")
        key9 = P.compute_key("kdp.v9.identity", v9, None)
        check(key9 != key8, "a wire bump must invalidate the proof")
        check(P.compute_key("kdp.v8.identity", v9, "abc123") !=
              P.compute_key("kdp.v8.identity", v9, None),
              "the sibling pin must be part of the key")

        (root / "kdp/ops/ops.json").write_text(
            json.dumps({"wire": {"version": 8}}), encoding="utf-8")
        check(P.compute_key("kdp.v8.identity", P.collect(root), None) == key8,
              "restoring the bytes must restore the key")

        path = P.proof_file(root, "kdp.v8.identity")
        check(not P.read_cached(path, key8), "cold cache is not proof")
        calls = []

        def persist(results):
            P.write_cache(path, "kdp.v8.identity", key8, v8, None, results)

        def runner(_root):
            calls.append(1)
            return [("fake", 0, "ok")]

        check(P.prove(root, key8, path, runner, claim="kdp.v8.identity",
                      on_success=persist) == 0, "first prove succeeds")
        check(len(calls) == 1, "cold run calls the guards once")
        check(P.read_cached(path, key8), "green run writes a proof")
        check(P.prove(root, key8, path, runner, claim="kdp.v8.identity",
                      on_success=persist) == 0, "second prove succeeds")
        check(len(calls) == 1, "PROVEN must not re-run the guards")

        check(P.prove(root, key8, path, runner, force=True,
                      claim="kdp.v8.identity", on_success=persist) == 0,
              "forced prove succeeds")
        check(len(calls) == 2, "--force re-runs the guards")

        bad_path = P.proof_file(root, "kdp.v9.identity")
        check(P.prove(root, key9, bad_path, lambda _r: [("fake", 1, "boom")],
                      claim="kdp.v9.identity") == 1, "failing guard fails")
        check(not bad_path.exists(), "a failing guard writes no proof")

        path.write_text("{not json", encoding="utf-8")
        check(not P.read_cached(path, key8), "corrupt cache is not proof")
        check(P.prove(root, key8, path, runner, claim="kdp.v8.identity",
                      on_success=persist) == 0, "corrupt cache recovers loudly")
        check(len(calls) == 3, "corrupt cache re-runs the guards")

        check({"kdp/ops/ops.json", "kdp/tools/genops/genops.py",
               "kdp/tools/opsweep/opsweep.py",
               "kdp/tests/check_identity.py"}.issubset(set(P.FILES)),
              "all three guards' inputs are in the key")
        check({"kdp/ops/generated", "gyrfalcon/ops/generated"}.issubset(
            set(P.DIRS)), "both generated trees are enumerated")

    print("proof selftest: OK (10 checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
