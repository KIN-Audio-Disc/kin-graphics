# kin-graphics

**kin-graphics is the drawing toolkit behind KIN's small screens.** It turns display
instructions, fonts and effects into pixels — on a device, and in tests on a laptop
where the same bytes must come out every time.

It is for anyone who wants to understand how a tiny UI gets drawn: a designer curious
about pixels, or an engineer who needs a renderer that behaves identically on every
host.

## What you can do with it

- **Send display commands with KDP.** The protocol engine holds the grammar, executor,
  generated op surface and golden bytes. Its wire version is **8**, with 36 active and
  33 retired ops and rectangle op `0x13`; the library version is independently **0.1.0**
  ([VERSIONING](docs/VERSIONING.md)).
- **Rasterise text.** [sepia](sepia/README.md) turns fonts into translation units and
  bakes font artefacts for the device.
- **Draw integer graphics.** [gyrfalcon](gyrfalcon/README.md) composes from those units;
  committed golden hashes are its contract, so a pixel change is visible as a hash
  change. [morpho](morpho/README.md) adds integer effects against gyrfalcon, and
  `shared/wire_prefix.inc` is the shared flagged-length/TLV prefix walk.
- **Prove the whole family locally.** The root commands configure and test all four
  engines; no board, screen or proprietary toolchain is needed.

## How it fits the KIN family

[branchOS](../branchOS) owns the device and draws with these engines;
[leafOS](../leafOS) pins the renderer as a commit and consumes KDP through a transport.
Datasets and sounds live in [kin-audio](../kin-audio), input in
[kin-motion](../kin-motion), connectivity in [kin-wireless](../kin-wireless), and
low-level logging in [kin-system](../kin-system).

## Quick start

Requires CMake 3.24 or newer and Ninja. From the repository root:

```sh
cmake --preset host-debug
cmake --build --preset host-debug
ctest --preset host-tests --output-on-failure --no-tests=error
```

## Proof

Those three commands are the gate, also run on push and pull requests by
[.github/workflows/gates.yml](.github/workflows/gates.yml). This is **not** a
superbuild: each engine (`kdp`, `gyrfalcon`, `sepia`, `morpho`) keeps its own CMake
root, presets and build tree; the root drives the same per-engine triple and runs each
engine's own CTest suite. `--no-tests=error` means a suite that runs zero tests fails
instead of quietly passing. The engine list has one authority (`KIN_ALL_ENGINES` in
[CMakeLists.txt](CMakeLists.txt)); a stale cached list fails configuration rather than
greening a gate that missed an engine.

## Version and ownership authority

Four libraries live in one repository but ship separately: a repository revision is not
one releasable thing. Consumers pin a **commit SHA**, not a tag. KDP's library version
in `kdp/include/kdp_version.h` is independent of `wire.version` in `kdp/ops/ops.json`;
[docs/VERSIONING.md](docs/VERSIONING.md) owns the rules and
`kdp/tests/check_identity.py` rejects a stale header or live-doc number. Generated op
surfaces are derived from the op table, not hand-edited.

## Repository map

- `kdp/` — protocol grammar, executor, op table and generated surface; the
  byte-level contract lives in `kdp/ops/ops.json`.
- `gyrfalcon/` — integer renderer; its golden hashes are checked against the
  committed expectations.
- `sepia/` — font/text rasterisation and artefact baking.
- `morpho/` — integer effects that build against gyrfalcon.
- `shared/wire_prefix.inc` — the flagged-length/TLV prefix walk shared by the
  engines.
- `docs/OPS_STREAM.md` and `docs/KDP_V0.0.1_ADR.md` — the op-stream notes and
  the historical wire-walk record.

## Provenance

Migrated verbatim from `kin-engines` at commit
`34a44cdd51ae10f39dd3c4fbb1e5a448641e6a25` (`34a44cdd`). Consumer pins in leafOS,
branchOS and the website are updated separately by their owners; this repository does
not change them.

## Licence

AGPL-3.0 for original code — see [LICENSE](LICENSE) and [NOTICE](NOTICE). Third-party
and separately licensed components keep their own terms; AGPL-3.0 does not relicense
them.
