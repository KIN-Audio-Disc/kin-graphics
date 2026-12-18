# kdp — KDP protocol engine

LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=36; retired=33; rect=0x13.

`ops/ops.json` is the sole authority for `wire.version = 8` (header byte 8).
The generated table has **36 rows** (35 wire opcodes plus the ABI-only
`log_i32` import) and **33 retired rows**. `active=36` counts every table row;
`active=35` in `kdp/include/kdp_version.h` counts wire opcodes only and excludes
that ABI-only import. Both numbers are correct for what they count:
`kdp/tests/check_identity.py` is the authority and requires 36 rows in
`ops/ops.json` plus this live identity line. Library version 0.1.0 comes from
`kdp/include/kdp_version.h`; the dependency pin is a commit SHA. The two axes
are independent.

KDP is a **protocol engine**, not a second renderer: `kdp/` owns the op table
and the frame codec, gyrfalcon owns every pixel verb. Wire v8 re-means
`transform` (0x43) for `text` only — an identity, a translation or an
orientation-preserving similarity maps Q16 glyph anchors/origins and composes
the BAM16 angle; shear/mirror/non-uniform/singular are named refusals. No
opcode is added or renumbered and no payload layout changes. All 33 ids are
reserved in `wire.retired` and refused by name in both walks, including 0xFF
`log_i32` (a wasm-only sentinel) in both append paths; see
[docs/OPCODE_SWEEP.md](docs/OPCODE_SWEEP.md) and generated `GFX_RETIRED_OPS`.
Active `rect` is 0x13 with a 9-byte payload; `rect_v6` (0x0D, retired in 7)
joins `fill_rect_v6` at the same reserved number. The one text op 0xD0 has a
16-byte fixed payload: u16 em_q8 (true Q8 Sepia size), u16 angle_bam16, u8
font/align/n, i16 tracking_q8/word_q8 and u8 flags; n is 1..239. The pinned
12-byte Sepia shadow record is the state op 0xD5. Owner waivers: no wrap/bidi/
complex shaping, invalid or unmapped UTF-8 is dropped, band weight <=16, no
inner/knockout shadow. Gradients 0x09/0x0A and capped thick lines are native
engine paths. One generated `GFX_DOMAIN_*` table owns all style/text/gradient/
image domains; generated `ops_abi.h` names rgb444=4.

Version history lives in the compact table in
[docs/KDP_V0.0.1_ADR.md](../docs/KDP_V0.0.1_ADR.md), not here.

## Authority and mirrors

`ops/ops.json` is THE op table: opcode, fields, blob rule, `range`, wasm/ABI
surface, and `wire.retired` (the 33 reserved legacy ids).
`tools/genops/genops.py` regenerates ten artefacts into `ops/generated/`. The
generator also emits the extension dialect's u8 length macros
(`GFX_OP_<OP>_EXT_LENGTH`) and `GFX_RETIRED_OPS` from the same authority, so no
producer hand-writes a KDP length and no decoder guesses a retired number.

```sh
python3 kdp/tools/genops/genops.py                         # regenerate authority
python3 kdp/tools/genops/genops.py --check                 # check authority
python3 kdp/tools/genops/genops.py --mirror ../gyrfalcon --check   # check both
```

The generated view of the table also feeds the opcode sweep:
`ops/generated/ops_table.inc`, `ops/generated/ops_layout.inc` and
`ops/generated/ops_wire.h` are the source for `tools/opsweep/opsweep.py` and
for the compiled row list in `tests/test_op_sweep.c`. See
[docs/OPCODE_SWEEP.md](docs/OPCODE_SWEEP.md).

`gyrfalcon/ops/ops.json` and `gyrfalcon/ops/generated/**` are byte-identical
**compatibility mirrors** written by the same generator with `--mirror`.
`gyrfalcon/tools/genops/genops.py` forwards to this generator and checks both
trees; it contains no table of its own. Both `--check` paths print
`genops: 10 artefact(s) match ops/ops.json`. A wire change must regenerate both
trees in the same change; a mirror left at the old version makes
`genops-authority` and `cross-engine-byte-identity` fail.

## Atomic proof

`python3 kdp/tools/proof/proof.py` proves the whole surface as ONE
content-addressed claim, so an unchanged tree is `PROVEN` instead of re-running
the three checks. It wraps the existing guards; it does not replace them or
change a gate. See [docs/PROOF.md](docs/PROOF.md).

## Framing

The six-byte header is version **8** (from `ops/ops.json`; header byte 8).
v7 and older frames are historical and refused as `KDP_FRAME_BAD_VERSION`,
never re-read under the new opcode meanings. `flags` bit 0 selects the walk:

- bit clear — today's CLOSED fixed walk. Core payload sizes come from the
  generated table, and an unknown opcode is MALFORMED. All committed
  flag-clear vectors are byte-identical.
- bit set — 0xC0+ ops carry a generated u8 payload length. A known extension's
  length must equal the table's payload bytes or the whole frame is **refused
  by name**; an unknown extension is skipped and named. Core ops stay fixed,
  so a flagged frame may mix the two walks.

CRC-16/CCITT-FALSE (init `0xFFFF`, known answer `0x29B1` for `123456789`)
covers every payload byte, including generated length bytes; a flag-clear
frame leaves the six header bytes outside the CRC, while a flagged frame also
covers the header because the flag selects the walk. A flag-blind older
decoder refuses a flagged frame by name instead of guessing a walk;
`kdp_frame_flag_blind` is that refusal, not a decoder.

`include/kdp_frame.h` / `src/frame.c` are freestanding: no allocation, no libc,
no renderer. Decoding hands ops to a callback; rasterisation stays in
gyrfalcon.

## Gates

```sh
cd "$(git rev-parse --show-toplevel)/kdp" && cmake --preset host-debug && cmake --build --preset host-debug && ctest --preset host-tests
cd "$(git rev-parse --show-toplevel)/kdp" && python3 tools/opsweep/opsweep.py --check
cd "$(git rev-parse --show-toplevel)" && cmake --preset host-debug && ctest --preset host-tests
```

`host-tests` is kdp's local alias of the `host-debug` test preset; the golden
check also runs on its own with the second command above. The third command is
the repository-root gate across all engines.

| CTest row | Claim |
|---|---|
| `frame-dialect` | committed core vectors unchanged; CRC known answer; generated extension lengths; table mismatch and unvalidatable refusals; unknown-op skip; named flag-blind refusal |
| `cross-engine-byte-identity` | kdp emit → gyrfalcon `gfx_exec_frame_res`: flagged core-only frame and flagged frame with known/unknown extensions, compared with the same pictures emitted directly: work buffer, `gfx_stats`, touched pixels, packed pixels and both frame hashes |
| `library-purity` | static archive has no external symbol, heap, clock or random source |
| `genops-authority` | both the authority and the gyrfalcon mirror match the table, including `wire.version` and the retired rows |
| `op-sweep-byte-identity` | every generated `GFX_OP_ROW` is emitted through both dialect walks, compared with the golden bytes and decoded back; the nine extension-length rows and the two TLV rows assert their named differences |
| `retired-opcode-refusal` | all 33 reserved ids are refused by name in both walks by writer and decoder; no active row reuses their numbers; `state_core` is 0xCD |
| `identity-negative-control` | literal library 0.1.0 in `kdp_version.h`, literal wire 8 in `ops.json`/generated header, and the live identity marker in each live doc fail on drift; the two axes are never derived from each other |
| `op-sweep-golden-check` | `opsweep.py --check` re-derives `tests/fixtures/op-sweep.golden.txt` from the generated table and fails on drift |

The first cross-engine frame is flagged but core-only; the second carries a
known extension and an unknown one. Both are executed by the same gyrfalcon
rasteriser, so the length-prefixed walk is proved end to end without a second
decoder or pixel source.

Library version `0.1.0` (`include/kdp_version.h`) with wire 8 is the release
identity; the pin is a gated commit SHA. No tag, pin, push or release is part
of this change — `kdp-v0.1.0` is the tag name to authorize later.
