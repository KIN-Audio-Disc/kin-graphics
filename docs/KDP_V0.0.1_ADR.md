# ADR — one protocol engine, two compatible walks

LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=36; retired=33; rect=0x13.

Status: **IMPLEMENTED** (accepted 2026-11-19; both walks enforced by `frame-dialect`
and `cross-engine-byte-identity`).

## Live decisions

- **One protocol engine, not a second renderer.** `kdp/` owns the op table and
  the frame codec; gyrfalcon keeps every pixel verb and remains the only
  rasteriser. No artefact here back-references a consumer: consumers pin this
  repository, transport and device concerns stay with them.
- **One table, both walks.** `kdp/ops/ops.json` declares every row's opcode,
  fields, blob rule and range. Its generator emits the fixed-length table, the
  extension length constants, host bindings and vectors. No consumer
  hand-writes a KDP opcode length.
- **Six-byte header.** `version, frame_seq, chunk_index, chunk_count, flags,
  reserved`; `reserved` stays 0. The version byte is read before any op.
- **CRC ranges and the flag-in-CRC rule.** CRC-16/CCITT-FALSE, init `0xFFFF`,
  known answer `0x29B1`, covers every payload byte including generated length
  bytes. A flag-clear frame keeps the payload-only range, so every committed
  core vector is unchanged. A flagged frame also covers the six header bytes
  (`KDP_CRC_OFFSET` / `GFX_CRC_OFFSET`): the flag picks the walk, and a flag
  outside the CRC would let one flipped bit re-parse a CRC-valid frame into a
  different picture. The residual is a CRC-16 collision, not certainty;
  removing the dialect is a separate decision.
- **Closed fixed walk + generated-length extension walk.** Core `0x00–0xBF`
  uses fixed payloads from the table and an unknown opcode is MALFORMED. With
  flags bit 0 set, allocated `0xC0–0xCF` ops carry `opcode, u8 n, payload[n]`,
  with `n` generated per row; a known extension's `n` must equal the table's
  payload bytes or the frame is named-refused. The range is sparse, so an
  UNKNOWN extension is skipped by name (`KDP_UNKNOWN_EXTENSION_SKIPPED`), and
  a frame whose extension bytes cannot be validated is refused. A u8 length
  caps a variable payload at `255 - fixed_bytes`, generated per row as
  `GFX_OP_*_N_MAX`. A flag-blind decoder refuses a flagged frame by name
  rather than guessing a walk.
- **Named refusals, never silent approximation.** Every retired id is refused
  in both walks before a length byte is read: writer `KDP_FRAME_RETIRED_OPCODE`,
  decoder status `KDP_FRAME_RETIRED_OPCODE` / reason `KDP_RETIRED_OPCODE`, with
  zero ops handed to the consumer. A flagged frame never downgrades a retired
  id to an unknown-extension skip. A known extension whose generated length
  disagrees is named-malformed, and an op an executor cannot draw is reported,
  not approximated.
- **No silent re-meaning.** A retired number is never reissued and an existing
  opcode is not re-meaning across wire versions. The one exception is a
  one-time owner waiver (below): wire v8 re-means `0x43` (`transform`) for
  `text` only — identity, translation or orientation-preserving similarity
  maps Q16 glyph anchors/origins and composes the BAM16 angle; shear, mirror,
  non-uniform, singular and other draws are named refusals. No opcode is added,
  renumbered or retired, no payload layout or dialect changes, and the header
  byte separates old meaning from new. This is not precedent for any other
  opcode.

The fixed core preserves every shipped frame and golden; generated extension
lengths stop a newer sketch desynchronising an older mirror; table-checked
lengths keep known ops from being silently mis-decoded; one header flag removes
the need to guess a walk. Cross-engine proof emits a flagged frame with `kdp`,
executes it with gyrfalcon, and compares work buffer, `gfx_stats`, touched
pixels and frame hash against the same picture emitted directly.

## Version changes

One compact history of what changed, in the wire's own authority. Earlier
amendment prose remains in git history and is not repeated in live docs.

| wire | date | what changed |
|---|---|---|
| v3 | 2026-12-01 | `image` (0xCA) gained a `u16 angle` at offset 10; `sprite` (0xC9) retired and its number left unallocated. |
| v5 | 2026-12-04 | Seven legacy ids reserved in `wire.retired`; `state_core` moved 0xC9 → 0xCD; no active opcode, payload, dialect or CRC change. |
| v6 | 2026-12-05 | All ink moved into the 18-byte `style` state row (0x0C); colour-bearing draws got fresh geometry-only opcodes; retired ids named-refused in both walks. |
| v7 | 2026-12-06 | Active `rect` moved from retired 0x0D to 0x13 (9-byte payload); one `text` row 0xD0 with true Q8 `em_q8`, `angle_bam16` and the pinned 12-byte Sepia shadow at state op 0xD5; native MSDF faces, gradients 0x09/0x0A and thick capped lines; one generated `GFX_DOMAIN_*` table. Clip capacity is a named refusal; frame unwind is state then clip. |
| v8 | 2026-12-06 | One-time waiver: `transform` 0x43 re-meaned for `text` only; library 0.1.0 released; no opcode, payload layout or dialect change. |

## Owner decisions

All framing decisions resolved 2026-11-19:

1. **Dialect marker:** bit 0 of the header `flags` byte selects the extension
   walk; it is a frame marker, not a version.
2. **First pin:** names the kin-engines commit that introduces `kdp/`. Moving
   every consumer off the compatibility shim is a separate cascade, not a
   precondition. Today a dependency pin is a gated commit SHA, never a branch
   or a tag.
3. **Mixing:** a flagged frame MAY mix fixed-walk core ops and length-prefixed
   extensions. The flag selects the extension walk, not the whole frame.
4. **Waiver:** the `transform`/`text` re-meaning is one-time, carries no
   precedent, and is separated from the old meaning by the header byte.
