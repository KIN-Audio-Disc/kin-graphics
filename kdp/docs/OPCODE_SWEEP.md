# The opcode sweep — both dialects, one byte golden

LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=36; retired=33; rect=0x13.

The sweep answers one question mechanically: **does every opcode declared by
the table produce the same bytes in the flag-clear and flag-set walks, and are
the places where they must differ named?** It is not a prose list of opcodes.

## Authority — no third catalogue

`ops/ops.json` is THE table; `tools/genops/genops.py` renders it. Both sides of
the sweep read the **generated, pinned view** of that one table:

- `ops/generated/ops_table.inc` — every `GFX_OP_ROW`, its field schema and its
  record schema;
- `ops/generated/ops_layout.inc` — blob kind, fixed bytes, length offset;
- `ops/generated/ops_wire.h` — wire version, header size, dialect flag, blob
  kind constants, and the `GFX_RETIRED_OPS` rows for the 33 reserved ids.

`tools/opsweep/opsweep.py --emit` derives the payload for each row from those
field schemas (asymmetric signed/unsigned values, table-derived blob counts, a
TLV record built from the generated record fields) and writes
`tests/fixtures/op-sweep.golden.txt`: one line per `GFX_OP_ROW`, with the
payload, the flag-clear frame and the flag-set frame. No vector in that file is
hand-written, and the generator copies no opcode list of its own.

`tests/test_op_sweep.c` **compiles** `ops_table.inc` and `ops_layout.inc`, so it
walks exactly the same rows. It looks up the golden by position and name, emits
each payload through `kdp_frame_append` with `flags=0` and `flags=1`, closes
with `kdp_frame_end`, compares every frame byte, then decodes it with
`kdp_frame_decode` and compares the delivered opcode and payload bytes again.
A row missing from either side, a renamed/reordered op, a changed opcode, an
extra golden row, or a byte mismatch is a failure.

`op-sweep-golden-check` runs `opsweep.py --check`, which regenerates the golden
in memory and fails if the committed bytes drifted from the generated table.
The wire version is read from `ops_wire.h`; the live v8 value is therefore part
of the golden, not a comment: every `core_frame_hex` and `ext_frame_hex`
starts with header byte `08`. The library version is not in these bytes: it
lives only in `kdp_version.h`. Regenerate deliberately with `opsweep.py --emit`.

## Sweep result — wire version 8, 36 rows

| expectation | rows | what is asserted |
|---|---:|---|
| `fixed-dialects` | 24 | Core-range opcodes keep identical op bytes in both walks; only the flagged header flag and its CRC-protected header change. |
| `ext-length` | 7 | `input_desc` 0xC0, `input_state` 0xC1, `text` 0xD0, `point` 0xD2, `coverage_blit` 0xD3, `image` 0xD4 and `text_shadow` 0xD5 gain exactly one generated u8 length byte in the flagged walk. The length equals the golden payload size; all other op bytes are identical; the decoder hands back the same payload in both dialects. |
| `flagged-only` | 3 | `state_core` 0xCD, `state_host` 0xCB and `motion_state` 0xCF are TLV records whose extent **is** that length byte. The flag-clear writer refuses them (`KDP_FRAME_BAD_ARG`) and commits nothing; a frame rebuilt from the golden flagged bytes with the length byte removed and its CRC repaired is refused by the decoder as `KDP_FRAME_MALFORMED` / `KDP_EXT_RECORD_WITHOUT_LENGTH`. |
| `framing` | 1 | `end_frame` 0x00 is written only by `kdp_frame_end`; both dialects produce a 9-byte bare frame and the decoder reports zero content ops. |
| `no-wire` | 1 | `log_i32` is a wasm import with no opcode (the table's 0xFF sentinel): no payload, no frame, and the writer refuses the sentinel. |

Total: 36 rows = 35 wire opcodes and one ABI-only import. 32 rows are emitted
in both dialects; the three TLV rows are the named, tested exception.
`motion_state` is additive at fresh 0xCF: 0xCE is retired `stroke_style` and
stays reserved forever, and no wire version bump is involved. Its core-owned
id 48 u16 `motion_cursor_reset_generation` and its paired id 49 i32
`motion_cursor_reset_target_q16` are swept in the generated TLV field table and
golden payload; `motion-state-record` pins both ids and their 2-byte and 4-byte
widths and proves an older reader skips each by the generated width. Active
`rect` is `0x13` (9-byte payload), not the retired `0x0D`. Every flagged frame
is also refused by `kdp_frame_flag_blind` with
`KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME`, and every flag-clear frame is accepted
by it.

## 33 retired ids — reserved, not unallocated

The golden contains ONLY active wire-v8 rows. The retired rows are not in it
and are never decoded as valid ops. Wire v8 reserves their numbers: the
decoder refuses each one in both dialect walks with status
`KDP_FRAME_RETIRED_OPCODE` and reason `KDP_RETIRED_OPCODE`, and the
writer refuses them before committing a byte. An unknown extension is still
skipped by name, but a RETIRED one never takes that path.

| retired id | name | replacement | wire v8 refusal |
|---|---|---|---|
| 0x02, 0x0D | `fill_rect`, `fill_rect_v6` | `rect` | `KDP_FRAME_RETIRED_OPCODE` / `KDP_RETIRED_OPCODE` (0x0D is the in-place-amended `rect` row) |
| 0x03, 0x0E | `round_rect`, `round_rect_v6` | `rect` | `KDP_FRAME_RETIRED_OPCODE` / `KDP_RETIRED_OPCODE` |
| 0x04, 0x0F | `circle`, `circle_v6` | `ellipse` | `KDP_FRAME_RETIRED_OPCODE` / `KDP_RETIRED_OPCODE` |
| 0xD1 | `rect_outline_v6` | `rect` | `KDP_FRAME_RETIRED_OPCODE` / `KDP_RETIRED_OPCODE` |
| 0x42, 0x47, 0x48, 0x49, 0x4A, 0x50, 0x53, 0xC4, 0xCE, 0xCC | the v6 style/op retirements | `style`, `text`, `line`, `rect` | named refusal, never reissued |
| 0x06, 0x07, 0x51, 0x52, 0xC2, 0xC3, 0xC9 | the v3/v4 legacy rows | as in `wire.retired` | named refusal, never reissued |

The ids, names and replacements come from `wire.retired` in `ops/ops.json`
through `GFX_RETIRED_OPS`; no active row reissues a retired id. The separate
`retired-opcode-refusal` CTest row checks all 33 against the active
`GFX_OP_ROW` list.

## Gates

```sh
cd "$(git rev-parse --show-toplevel)/kdp" && cmake --preset host-debug && cmake --build --preset host-debug && ctest --preset host-tests
cd "$(git rev-parse --show-toplevel)/kdp" && python3 tools/opsweep/opsweep.py --check
cd "$(git rev-parse --show-toplevel)" && cmake --preset host-debug && ctest --preset host-tests
```

`host-tests` is a local alias of kdp's `host-debug` test preset (the same nine
CTest rows, including the retired-id row and `motion-state-record`). The golden check is also runnable on
its own with the second command; the repository-root gate is the third.

Regenerate deliberately with `python3 tools/opsweep/opsweep.py --emit`; a clean
`--check` afterwards is what makes the regeneration reviewable. A wire change
also requires `python3 kdp/tools/genops/genops.py --mirror ../gyrfalcon` so the
compatibility mirror and the cross-engine gate stay green.

The `identity-negative-control` CTest row separately pins the library header
and these live numbers without deriving wire from library or vice versa.
