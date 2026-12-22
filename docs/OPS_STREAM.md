## Wire v8 — native semantics (2026-12-06)

LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=36; retired=33; rect=0x13.

`kdp/ops/ops.json` declares `wire.version = 8`; header byte 8 and both dialect
walks are unchanged. The generated table has **36 rows** (35 wire opcodes plus
one ABI-only `log_i32` import); the library identity is 0.1.0 from
`kdp/include/kdp_version.h`. The commit SHA is the dependency pin, not either
number. v7 and older frames are historical and refused by name
before an op is read. **33 retired rows** (two at `0x0D`: `rect_v6` and
`fill_rect_v6`) are reserved forever and named-refused in both walks; no active
row shadows a retired number. v8 RE-MEANS opcode `0x43` (`transform`) for text:
no opcode is added or renumbered and no payload layout changes.

v7 moved active `rect` from retired `0x0D` to `0x13` with a **9-byte** payload
(`i16 x, i16 y, u16 w, u16 h, u8 radius`); the zero u32 reserved word is gone.
`text` (0xD0) keeps ONE row with a **16-byte** fixed payload (`i16 x,y; u16
angle_bam16; u16 em_q8; u8 font,align,n; i16 tracking_q8,word_q8; u8 flags`),
`n` 1..239. The pinned 12-byte Sepia shadow record moved to the new STATE op
`text_shadow` (0xD5), which lives in `lk_cstate` and is saved by push/pop and
frame unwind. `em_q8` is true Q8 and `angle_bam16` rotates about the aligned
anchor. Flags bit0 trim-left, bit1 no-optical, others named-refused. Mask bit0
enables face, bit2 band independently (0x06 is band only); one coverage code
orders none=0 < shadow=1 < band=2 < face=3 and reaches one c_plot per pixel.
Owner waivers: one baseline with no wrap, no bidi/complex shaping, dropped
unmapped/malformed UTF-8, stroke weight <=16 style-owned, and no inner or
knockout shadow.

Gradients 0x09/0x0A keep their wasm doors and are native: integer projection,
stop bracketing and one c_plot; line uses one bounded distance-to-segment
coverage raster with native caps and weights 1..32. Generated `GFX_DOMAIN_*`
macros are the one authority for these domains. Oversized geometry is a
drawing-author responsibility: KDP adds no bbox/side/size refusal and the
engine's silent bounds stay. Clip pushes at capacity are named refusals; a
frame unwinds state before clip so a legal `clip; push; clip` frame cannot
ratchet `clip_depth` across ticks.

# The op stream — ops-out

Status: **implemented** (`gyrfalcon` 0.6.0) with KDP framing owned by
`kdp/` (library 0.1.0; wire 8). Surface: `gyrfalcon/include/gyrfalcon_ops.h` for execution and
`kdp/include/kdp_frame.h` for writing/decoding frames. Wire authority:
`kdp/ops/ops.json`, rendered to `kdp/ops/generated/**`; `gyrfalcon/ops/**` is a
gated byte-identical compatibility mirror written by the same generator. This
document supersedes the 2026-10-21
"the library implements only the C API" decision at the bottom of `README.md`;
§2 records exactly what changed and why the earlier judgement was still right
about the code it deleted.

## 1. The problem

Getting pixels out of one repository and into a device, a browser, a desktop
window and a test runner has two obvious shapes, and both leak:

1. **Every consumer rasterises.** Then the geometry rules, the coverage rule,
   the radius clamp, the dither and the aperture exist N times, and drift the
   moment one of them is edited (`docs/DISPLAY.md` §8.1 exists because three
   independent circle rules were found in one tree).
2. **One consumer rasterises and ships pixels.** Then the wire is a
   framebuffer: 57,600 bytes per RGB222 frame, and a mirror has to decode a
   picture rather than the intent behind it. It also makes partial updates the
   producer's problem, which is backwards.

There is a third shape, and this is it:

3. **The producer emits drawing ops; the host executes them with the engine.**
   One rasteriser, in native integer C, produces every pixel. The same op bytes
   are the mirror transport. Cost scales with *intent*, not area: a typical UI
   frame is tens of bytes, and the design vocabulary was already the frozen KDP
   v2 opcode space — so the mirror wire and the draw list are one artefact
   rather than two that have to agree.

The price is that a decoder has to exist on the consuming side. §5 explains why
that decoder is deliberately a display list and not a scene graph, and §5 lists
exactly which ops it draws and which it refuses to fake.

**Wire fields vs output policy (2026-12-15):** the frozen wire v8 `dither`
selector, the 57,600-byte RGB222 frame size and the packed ABI field stay until
an owner-gated wire change. They are resource/image input selectors and ABI
bytes, not a second runtime quantizer. Live output policy is
`site/docs/QUANTIZATION_AUTHORITY.md`: one gyrfalcon quantizer from the RGB888
working surface to RGB565 panel presentation and derived RGB222, using the
generated blue-noise tile; the "both dither modes" gate wording below names
the current wire inputs, not two quantizers.

## 2. The decision, and what it supersedes

**2026-10-21 — deleted `ops/ops_codec.c`** (714 lines). The stated reason, quoted
from `README.md`: 15 of its 16 declared engine symbols never existed; keeping a
serialiser for a model the renderer does not have was pure liability.

That judgement was correct about that file, and the replacement keeps the reason
it was correct as a mechanical check rather than a good intention:

| then | now |
|---|---|
| 15 of 16 `engine` symbols were phantom names (`gfx_prim_*`) | `kdp/tools/genops/genops.py` fails the build if an op's `engine` is not declared in a public header; every surviving name resolves (`c_clear`, `c_rect`, `c_disc`, `c_line`, `c_text`, `c_cd_disc`, `c_clip_push`, `c_clip_pop`) |
| the codec was hand-written against the table's prose | payload sizes, field order and emit bodies are **generated** from `ops.json`; `genops.py --check` regenerates and compares every committed artefact |
| nothing consumed the table, so nothing could catch drift | the executor drives the real colour API, and the `ops-stream` gate proves writer+executor is byte-identical to calling those verbs directly |
| no consumer existed to disagree with | the executor classifies **every** opcode, and the gate proves the classification covers the table in both directions |

**2026-11-02 — ops-out.** The op stream becomes the library's second surface,
because the guest/host split puts the producer on one side of a sandbox
boundary and the rasteriser on the other. The producer cannot call `c_rect`
across that boundary; it can append `0x02`. The 2026-10-21 text is therefore
amended in one sentence: *a consumer that reads the wire decodes it in its own
layer* — and that layer now ships here, because otherwise every host writes it
again and they diverge, which is the failure the 2026-10-21 note was written to
avoid.

## 3. The wire

Authority: `kdp/ops/ops.json` → `wire`, rendered into
`kdp/ops/generated/ops_wire.h` and mirrored byte-for-byte into
`gyrfalcon/ops/generated/ops_wire.h`.

```
frame  := header(6)  op*  END_FRAME(opcode + u16 crc16)
header := u8 version=8, u8 frame_seq, u8 chunk_index, u8 chunk_count,
          u8 flags, u8 reserved
op     := u8 opcode, payload fields in table order, blob when the op declares one
```

* **Little-endian everywhere**, written and read byte by byte
  (`gfxi_put_*` / `gfxi_get_*`). No struct is cast at a buffer, so the wire has
  no dependence on host byte order, alignment or padding — a Cortex-M55 guest
  and a browser produce the same bytes.
* **The CRC is CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`, no
  reflection, no final xor) over the payload: everything after the 6-byte header
  up to and excluding the `END_FRAME` opcode. Known answer: `0x29B1` for
  `"123456789"`, asserted by the gate.
* **The flag-clear walk has no per-op length prefix.** An op's payload size
  comes from the generated layout table: `fixed` bytes, plus for a blob either
  `len_field × unit` read out of the op's own payload or a constant. That is
  enough for a decoder to walk a frame without interpreting a single value.
* **The flag-clear walk is closed.** Because length is not self-describing, an
  unknown opcode cannot be skipped; the executor reports `GFX_EXEC_MALFORMED`
  rather than guessing a length and desynchronising the rest of the frame.
  Adding an op is therefore a decoder-visible change — a cost paid
  deliberately at pin time, where the guest module and its host are bound to
  each other by sha256, instead of being discovered at run time.

### 3.1 Two walks, one table

The six-byte header is unchanged; bit 0 of `flags` selects the walk and byte 0
carries `wire.version` (8, from `kdp/ops/ops.json`). Core opcodes `0x00–0xBF`
are fixed-walk in **both** dialects, which is why every committed flag-clear
vector and every golden frame is
untouched. When the bit is set, an extension opcode `0xC0+` is emitted as
`opcode, u8 n, payload[n]`; `n` comes from the generated
`GFX_OP_<OP>_EXT_LENGTH` macro, never from a hand-written literal. A known
extension's `n` must equal the table's payload bytes: `kdp_frame_decode`
refuses a mismatch or an extension too short to table-check by name and hands
nothing to the consumer. An unknown extension is skipped and named
(`KDP_UNKNOWN_EXTENSION_SKIPPED`), so a newer sketch cannot desynchronise an
older mirror. The CRC covers the length bytes AND, for a flagged frame, the
6-byte header: the flag picks the walk, so leaving it outside the CRC would let
one flipped header bit re-parse a frame that already passed its CRC into a
different picture. A flag-clear frame keeps the payload-only range, which is why
no frame ever produced changes a byte. A flag-blind decoder refuses every
flagged frame by name (`KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME`) instead of
guessing a walk. leafOS replay is that flag-blind consumer: a flagged frame is a
counted, named skip before any segment paints.

`text` (`0xD0`) has a 16-byte fixed payload in the flag-clear walk and a
generated u8 length in the flagged walk; its `n` is 1..239. The seven
extension-length rows are `input_desc` (`0xC0`), `input_state` (`0xC1`), `text`
(`0xD0`), `point` (`0xD2`), `coverage_blit` (`0xD3`), `image` (`0xD4`) and
`text_shadow` (`0xD5`). Their ceilings are generated `GFX_OP_*_N_MAX` macros
(`GFX_WIRE_EXT_PAYLOAD_MAX - fixed`), not numbers a writer may restate. See
`docs/KDP_V0.0.1_ADR.md` for the accepted decision and `kdp/README.md` for the
gate rows.

`frame-dialect` pins the committed vectors, the CRC known answer `0x29B1`,
flagged extension vectors, the two named refusals and the unknown-op skip.
`cross-engine-byte-identity` emits a flagged core-only frame, then a second
flagged frame with a known extension, an unknown extension and a core op.
Both execute with gyrfalcon's `gfx_exec_frame_res`; work buffer, `gfx_stats`,
touched pixels, packed pixels and frame hashes match the same pictures emitted
directly. The known extension's u8 length is checked against the generated
table, the unknown extension is skipped and named, and no pixel source moves.
* **Chunking is declared and refused, not silently ignored.** `chunk_index` and
  `chunk_count` are carried by the header and reassembled by NOTHING: both
  decoders refuse a frame that declares a split (`KDP_FRAME_CHUNKED_UNSUPPORTED`
  / `GFX_EXEC_CHUNKED_UNSUPPORTED`) and only the default chunk 0 of 1 is
  expressible. Drawing a fragment would paint a truncated scene that still looks
  like a frame, which is the one failure mode validation order exists to
  prevent. If a transport ever needs slices, reassembly lands with its own test
  or not at all.
* **Validate before drawing.** The executor walks the op list once computing
  payload sizes (touching no pixel), checks the CRC, and only then draws. A
  truncated or corrupt frame leaves the canvas byte-identical, which the gate
  asserts by snapshotting the work buffer — "rejected" and "half drawn" are
  indistinguishable to a caller that only reads a status code.

## 4. The two halves

**Writing** (`gfx_op_writer`, `gfx_emit_*`). The caller supplies the arena; the
writer owns no memory. Emit is atomic: `gfx_op_reserve` moves the committed
length in the same call that hands back the slot, so a failed emit changes
nothing and a frame can never end with half an op in it. `w.dropped` counts
rejects, so a full arena is visible rather than silent. `gfx_op_end` appends
`END_FRAME` + CRC in one 3-byte write — and it is the **only** writer of that
op: there is no `gfx_emit_end_frame`, because the CRC covers everything before
it, so a per-op emitter could only produce a frame the decoder rejects or one
whose CRC the caller cannot compute.

Every payload field offset exists as a generated `GFX_OP_<OP>_<FIELD>_OFF`
macro and the decoder spells those instead of literals. Reordering or inserting
a field in `ops.json` therefore moves the emitter and the decoder together; the
remaining hand-written half is the field's *signedness*, which the identity gate
pins by decoding asymmetric values and comparing against the engine verbs.

**Executing** (`gfx_exec_frame`). Decode, dispatch, report. The result is not a
boolean: it carries `status`, the offending `opcode`/`offset`, `ops_seen`,
`ops_drawn`, `ops_skipped`, the first skipped opcode with its reason,
`clip_unwound`, and the canvas' cost record. A frame that carries an op this
build cannot draw still draws everything it can — and says so.

Clip is **frame-scoped**, enforced by an epilogue: whatever a frame leaves
pushed, the executor unwinds at `END_FRAME`, and `clip_unwound` reports it. The
canvas' clip depth after any frame is exactly the depth it had before it, so a
frame cannot brick the display by opening a clip it never resets — and a host
clip installed before the frame survives it.

## 5. What it draws, and what it refuses to fake

The live catalogue is 36 rows in `kdp/ops/ops.json` - 35 wire opcodes plus the
ABI-only `log_i32` - rendered to `kdp/ops/generated/OPS.md`. That generated
view is the authority for opcode, name, payload and engine verb; this section
keeps no hand-maintained opcode table.

`g_class` in `gyrfalcon/src/ops_exec.c` classifies EVERY active row. Exactly
two are unsupported, both with the reason "input is the host's, and it does not
affect pixels": `input_desc` (0xC0) and `input_state` (0xC1). Every other row
has an engine verb, or is a state/admin op that needs no draw symbol (`style`,
`clip`, `transform`, `push`/`pop`, `text_shadow`, the `state_*` records and the
`res_*` streaming rows). The gradients (`gradient_linear` 0x09,
`gradient_radial` 0x0A) and `text` (0xD0) are native draws, not approximations.

> An op the executor cannot draw is reported, not approximated. A state op can
> be fully supported without naming a single engine draw symbol.

Retired ids are declared in `wire.retired` in `ops.json`, generated as
`GFX_RETIRED_OPS`, and catalogued in `docs/OPCODE_SWEEP.md`. Both walks refuse
them BY NAME before reading a length byte (`KDP_FRAME_RETIRED_OPCODE` in the
writer and decoder, `KDP_RETIRED_OPCODE` / `GFX_EXEC_RETIRED_OPCODE` in the
result): a flagged frame never downgrades one to an unknown-extension skip.
No active row shadows a retired number; no retired number is reproduced here.

### 5.1 The resource store

`res_declare` / `res_chunk` / `res_commit` / `res_evict` stream into a bounded,
allocation-free store owned by the CALLER, not the canvas: `image` (0xD4) and
`text` (0xD0) read the store passed to `gfx_exec_frame_res`; `gfx_exec_frame`
passes none. `gyrfalcon/include/gyrfalcon_res.h` pins the budget at
`GFX_RES_SLOTS` (2) x `GFX_RES_LODS` (2) x `GFX_RES_LOD_BYTES` (196,608) =
786,432 B of payload plus `GFX_RES_BOOKKEEPING_BYTES` (1 KiB) of descriptors,
`GFX_RES_STORE_BYTES` = 787,456 B (769 KiB), asserted with a `_Static_assert`.

- The highest COMMITTED LOD wins; an uncommitted or incomplete LOD never
  paints, and the previous committed LOD stays on screen.
- A resource with no committed LOD is a COUNTED, NAMED skip - no placeholder,
  blank rectangle or cleared frame; already-painted pixels stay.
- A Sepia MSDF face is bound by `font_face` with `GFX_FONT_FLAG_HAS_MSDF`
  (0x08) plus a committed `GFX_RES_KIND_MSDF_FACE` / `GFX_RES_FMT_MSDF`
  resource; `text` then uses the native MSDF path. `GFX_FONT_FLAG_HAS_ATLAS`
  (0x04) and the fallback chain are the other face bindings.
- There is NO DECODER in this layer: jpeg and png payloads can be declared and
  stored, but an `image` that needs one is named-refused.

### 5.2 Transform and other named refusals

Wire v8's one-time waiver re-means `transform` (0x43) for `text` ONLY: the
matrix moves the Q16 anchor and glyph origins and composes the BAM16 angle for
identity, translation and orientation-preserving similarity, with em and
shadow distances taking the uniform scale. Shear, mirror, non-uniform scale,
singular and any other non-similarity are counted, named refusals with no
pixel. No opcode was added or renumbered and no payload layout changed; this
carries no precedent.

Primitives defined by an axis-aligned EXTENT have no vertices to move, so a
non-identity matrix is named-refused where it cannot be applied: `rect`,
`ellipse`, `cd_disc`, `coverage_blit`, `image`, `gradient_linear` and
`gradient_radial`. `ring` and `arc` take a pure translation - their centre is
a vertex and radius/angles are invariant - and refuse a scale or rotation by
name. Vertex-defined draws (`line`, `triangle`, `polygon`, `curve`, `point`)
take the matrix, but a singular map is named-refused per emission: no interior
to fill.

Other named refusals, each counted and leaving the pixels untouched:

- `style` with reserved blend mode 0 (SRC) or 2 (SRC_IN) - the working buffer
  has no destination alpha - or a reserved mask bit / out-of-domain cap/join.
- `clip` push at stack capacity - a named refusal, never a silent truncation.
- A known extension whose generated length disagrees -
  `KDP_FRAME_EXT_LENGTH_MISMATCH`, named-malformed before any op is handed on;
  an UNKNOWN extension is skipped BY NAME (`KDP_UNKNOWN_EXTENSION_SKIPPED`),
  so a newer sketch cannot desynchronise an older mirror.

## 6. What the gates prove

`ops-stream` (`gyrfalcon/tests/test_ops.c`) and the companion
`wire-rgbaops-byte-identity` entry (`gyrfalcon/tests/test_wire_rgbaops.c`) are
two CTest entries; the table below names the claims proved by the ops-stream binary:

| claim | proof |
|---|---|
| writer + executor == direct engine calls | the canonical scene renders into two canvases, compared byte-for-byte on `work`, plus `gfx_ops`, `touched_pixels` and `dirty_lines`; a second scene proves style ink against `c_pen_set_style_v6` the same way (the scene uses test-local v6 emitter aliases, not retired wire ops) |
| a rejected frame paints nothing | eight rejection cases (short, bad version, unknown opcode, truncated payload, blob overrun, trailing bytes, bad CRC, NULL frame), each compared against a snapshot |
| nothing is skipped silently | the classification is enumerated and compared to the generated layout table in **both** directions — a missing row cannot hide behind the "not in the table" fallback; the live wire count is pinned at 35 rows, and a reserved style blend byte is the negative control for "a skip writes nothing" |
| the emitter cannot drift from the wire | the runtime layout row, the generated `GFX_OP_<OP>_PAYLOAD` macro and the row's own size agree for every opcode; `gfx_op_payload_size` is read back for each; the decoder's field offsets are generated macros; a committed 107-byte vector pins a whole frame |
| clip is frame-scoped | an unbalanced frame reports `clip_unwound` and leaves the depth where it found it; a later frame still draws outside it; a host-installed clip survives a balanced frame |
| the CRC and the colour conversions are exact | CRC known-answer `0x29B1`; `from_rgba(to_rgba(v)) == v` for all 65,536 RGB565 words |
| a refusal is its NAME plus ONE clause | every extent op is driven under a non-identity matrix, and each reason must begin with the primitive's name and carry no second clause (no `, so `, no `; `, no definitional preamble) |
| the RGB444 art loop matches the leafOS loops | `sprite-blit-leafos-parity` (`tests/test_sprite_blit.c`) now drives live `image` (0xD4) through `gfx_exec_frame_res` and compares whole work buffers with an independent integer reference across rotations, sizes, mirror/fade, both dither modes and clipped origins; the test name is historical, the opcode is live |
| the generic image matches the leafOS scaled loops | `image-draw-leafos-parity` (`tests/test_image_draw.c`) drives live `image` (0xD4) through `gfx_exec_frame_res` and memcmps the whole work buffer against an independently coded direct reference of `image.c`'s scaled/reversed/faded clip math, over scaled-up/down boxes, `w==1`/`h==1`, both footprint selectors, both dither modes and panel edges; bad format, flags, dither, box and missing LOD are named refusals with no pixel moved |

Live byte identity is pinned by kdp's `op-sweep` golden
(`kdp/tests/fixtures/op-sweep.golden.txt`), re-derived from the generated table
by `python3 kdp/tools/opsweep/opsweep.py --check`. The committed
`gyrfalcon/ops/vectors/kdp_v*.hex` files are historical captures, not a live
conformance requirement; regenerate a vector deliberately with
`./build/host-debug/gyrfalcon-ops-tests --emit` only when a gate names it.

## 7. How a host uses it

```c
/* Producer side: an arena, a frame sequence number, ops. */
static uint8_t arena[512];
gfx_op_writer w;
gfx_op_begin(&w, arena, sizeof arena, frame_seq);
gfx_emit_clear(&w, 0x0841);
gfx_emit_rect(&w, 8, 8, 64, 24, 4);        /* live 0x13: 9-byte payload */
gfx_emit_clip(&w, 0, 0, 120, 120);
gfx_emit_clip_reset(&w);
gfx_op_end(&w);                       /* arena[0..gfx_op_frame_len(&w)) is the frame */

/* Consumer side: validate, then draw with the engine. */
gfx_exec_result r = gfx_exec_frame(&canvas, arena, gfx_op_frame_len(&w));
if (r.status != GFX_EXEC_OK) { /* rejected: nothing was drawn */ }
if (r.ops_skipped != 0) { /* r.first_skipped_opcode / _reason */ }

/* A host that streams resources declares ONE store and passes the same object
 * to every frame, because a LOD committed in frame N is what frame N+5 draws. */
static gfx_res_store res;                    /* 769 KiB, caller-owned (§5.1) */
gfx_res_init(&res);
r = gfx_exec_frame_res(&canvas, &res, arena, gfx_op_frame_len(&w));
```

A producer that wants to know what a host will draw asks `gfx_op_supported()`
before emitting, rather than discovering it as a counted skip.

## 8. Open

* **Text binds one MSDF face from the wire.** `text` (0xD0) is native: the
  executor binds a face declared by `FONT_FACE` (0x84) with `HAS_MSDF` and a
  committed MSDF resource, then samples it through the integer MSDF path in
  `gyrfalcon/src/text_msdf.c` (Sepia's runtime lives in `sepia/`). There is no
  host-side metrics call and no second glyph rasteriser; a font with no bound
  face is a named refusal, not a 6×8 fallback. Em/angle, shadow and transform
  rules are in §5.2 and the generated `OPS.md`.
* **No image decoder; one integer scaler.** `image` (0xD4) draws a committed
  RGB444 LOD into an arbitrary box with the leafOS integer map and explicit
  footprint/dither selectors; a resource must arrive as a committed LOD, and
  no canvas matrix or image-format decoding happens here. The retired 1:1
  `blit` and `sprite` rows are not live wire ops; their engine loops remain as
  direct verbs and parity tests.
* **No retained scene graph.** What outlives a frame is the clip stack and the
  state stack, and both are restored at `END_FRAME` (§4); the resource store is
  the ONE thing a host keeps across frames on purpose, and it is the caller's
  object rather than canvas state (§5.1).
* **Op vocabulary growth is not always a wire version question.** A core
  payload or meaning change needs a header bump (§3), but additive extension
  rows and unknown extensions are carried by the flagged walk (§3.1):
  `motion_state` (0xCF) landed without a bump, and `state_host` (0xCB) grew
  additive transport/queue fields ids 70..84 the same way: no new opcode, no
  wire version bump, and an old reader skips the new ids by their declared
  widths. See `docs/OPCODE_SWEEP.md`.

