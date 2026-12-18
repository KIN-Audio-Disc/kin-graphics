# Atomic KDP proof — `kdp.vN.identity`

This document records a caching layer over checks that already exist. It is not
a new authority, not a new gate tier and not a new permission. The authority for
the wire remains `kdp/ops/ops.json`; the three guards remain the ones registered
in `kdp/CMakeLists.txt`.

## The claim

> The committed KDP wire surface is byte-derivable from `kdp/ops/ops.json`.

One claim, one key, one cache record. The claim name is derived from the table's
`wire.version` (`kdp.v8.identity` today), so a v9/v10 bump needs no edit here.

## The key

`sha256` of a canonical JSON object holding:

- `claim_format` (bump this if the key's meaning changes);
- `claim` (derived from `ops.json`);
- every input path and the SHA-256 of its bytes;
- an optional `--pinned-commit` for the sibling pin, or `null`.

Inputs include `ops.json`, all three guard scripts, the op-sweep golden, the
version headers, the doc LIVE identity lines, the gyrfalcon forwarding
generator and **both** generated trees (enumerated, so a new artefact changes
the key). A generator's identity is its bytes; if it ever declares an explicit
version, add that to the key and bump `claim_format`.

## The cache

`kdp/.proof/kdp.vN.identity.json` — gitignored, local, disposable. It records
the key, the input hashes, the pin and each guard's result.

- A matching, well-formed, green record prints `PROVEN` and the guards are not
  re-run. The skip is **loud** and names the key.
- A missing, corrupt or mismatched record prints `COLD` and runs all three
  guards. A stale record is never proof.
- A failing guard prints `FAILED`, writes no record, and leaves the previous
  proof untouched.
- `--force` re-runs every guard and refreshes the record; `--show` prints the
  key and inputs without running anything.

This is the whole speed claim: nothing is weakened, only repeated proof of
unchanged bytes is skipped. CI starts cold and runs every guard.

## The guards, in order

1. `genops.py --check --mirror gyrfalcon` — authority and byte mirror.
2. `opsweep.py --check` — opcode-sweep golden.
3. `check_identity.py <root>` — independent literals (wire 8, library 0.1.0).

The first failing guard stops the chain, so a red names the nearest cause.

## Use

```sh
python3 kdp/tools/proof/proof.py
python3 kdp/tools/proof/proof.py --pinned-commit <sha>   # bind a sibling pin
python3 kdp/tools/proof/proof.py --force
python3 kdp/tools/proof/proof.py --show
python3 kdp/tools/proof/proof_selftest.py
```

## Deliberately not done

- **No gate registration changed.** The three existing CTest rows stay. The
  proof is a developer-side fast path until the owner decides to make it the
  `PROVEN` transition guard in the release cascade.
- **No owner transition is automatable.** Publishing still needs the UI receipt
  and flashing is still owner-only (`KIN-AGENTS/constraints.json#hardware.flash`).
- **No proof is portable.** The cache is keyed to bytes and, when supplied, to
  a sibling commit. A cloned tree starts cold.
