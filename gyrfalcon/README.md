## Wire v8 — native text, gradients and lines

The gyrfalcon archive compiles Sepia's two runtime TUs from this lane: the
native text verb reads a wire-bound MSDF face (FONT_FACE HAS_MSDF plus a
committed 24-byte-headered MSDF resource with sorted kerns) and uses Sepia's
one Q8/Q16 coverage authority for face, stroke band and shadow from the
text_shadow state op 0xD5. There is no host-side rasteriser, no bitmap
fallback and no `text_run`. `u16 em_q8` is the exact Sepia run field; size 1
is no longer a special case. Gradients 0x09/0x0A interpolate stops in integer
and composite once through c_plot; line and point share one bounded
distance-to-segment cap raster with weights 1..32 from the generated domain
table. Clip pushes at capacity are named refusals; frames unwind state before
clip. Oversized geometry stays the drawing author's responsibility: engine
bounds are silent and KDP states no size validation. Owner waivers: one
baseline/no wrap, no bidi/complex shaping, dropped unmapped/malformed UTF-8,
stroke weight <=16 style-owned, no inner/knockout shadow. Wire v8 also lets a
similarity `transform` move text: Q16 anchors/origins take the affine map, the
BAM16 angles compose, and uniform scale sets the em and distances; shear,
mirror, non-uniform and singular maps are named refusals. The older notes below
are historical; generated `ops/generated/OPS.md` is the live table. Wire v8 and
its frozen fields — including the ABI dither field and pin sizes — stay until an
owner-gated wire change; they do not create a second runtime quantizer. Output
policy is `site/docs/QUANTIZATION_AUTHORITY.md`.

# gyrfalcon — the colour rasteriser

Gyrfalcon renders the V1 round panel: the Sharp LS012B7DD06, 240×240, 64 colours
(RGB 2-2-2) on a 6-bit parallel bus. It is both the native rasteriser for that
panel and the executor behind ops-out: the same op bytes are the mirror wire.
The 1-bit mono rasteriser that once shared this tree has been retired.

Freestanding, integer-only, allocation-free: no float, no heap, no RNG, no
clock. A frame is a pure function of its draw calls, so identical inputs produce
byte-identical output on every host.

## The colour API (`include/gyrfalcon_color.h`)

Composite-then-quantise. Every draw composites integer source in the canvas'
blend mode — source-over unless `c_blend_mode()` says otherwise — into a
caller-owned RGB888 working buffer (`work`), the only render surface;
`c_quantize_to()` converts that to one of three packed formats through the one
gyrfalcon quantizer policy: RGB565 panel presentation and the derived RGB222
projection share a generated blue-noise threshold tile, with exact levels
snapping. RGB565 is not a second render surface and dithering is not RGB222-only
or an optional polish — `site/docs/QUANTIZATION_AUTHORITY.md` is the live
authority and Bayer 4×4 is retired as policy. Nothing else writes a packed
buffer, and pixels outside the round aperture are written as 0. The engine owns
no memory: the caller supplies the working buffer and the destination.

- compositing mode (`c_blend_mode()`): canvas **state**, one field read by the
  one composite, so every verb honours it and there is no second pixel path.
  `LK_BLEND_SRC_OVER` is the default; the separable set is MULTIPLY, SCREEN,
  DARKEN, LIGHTEN, DIFFERENCE, EXCLUSION, HARD_LIGHT, OVERLAY, COLOR_DODGE,
  COLOR_BURN and SOFT_LIGHT, plus LIGHTER (additive), COPY (replace) and
  DESTINATION_OUT (erase). Channels blend in sRGB, non-premultiplied, per W3C
  Compositing and Blending 9.1 — never linearised, because the design language
  was authored against browser behaviour — with `+127` before every division by
  255. The numbers are the KDP `blend_mode` wire enum, frozen at 0/1/2 and
  appended since; 0 SRC and 2 SRC_IN are RESERVED (they need a destination
  alpha the buffer does not store) and are refused loudly, never drawn as
  source-over.

- packings (`lk_color_pack_t`): **RGB222** (1 B/px, 57,600 B/frame — the ABI /
  golden projection), **RGB565** (2 B/px, 115,200 B — panel presentation and
  the frozen KDP wire), **RGBA8888** (4 B/px, 230,400 B — copy path). Size a
  frame with `lk_color_pack_bytes()`, write it with the existing
  `c_quantize_to(c, pack, dst, dst_stride, dither)` call; that parameter and the
  packed-byte ABI field stay frozen until an owner-gated wire change and do not
  select a second quantizer. Both packed low-colour formats use the one policy
  in `site/docs/QUANTIZATION_AUTHORITY.md`; RGBA8888 stays a straight copy.
- `c_init(c, work, fb, w, h)` still takes the RGB222 buffer the golden runner
  uses, but `fb` is **optional**: pass `NULL` and pack into your own buffer. The
  invariant is *`work` is the only source of pixels; `fb` is one destination.*
- **output-side palette LUT (the CLUT stage):**
  `c_quantize_frame_lut(c, lut)` packs the frame with the exact (non-dithered)
  RGB222 arithmetic and applies a caller-owned **64-entry** table per pixel:

  ```c
  v  = the byte this pixel packs to;
  fb = (lut[v & 0x3f] & 0x3f) | (v & 0xc0);
  ```

  Entry `i` is the RGB222 byte code `i` becomes. The index mask bounds the read
  to the 64 entries the caller owns, the **table's own result** is masked to
  `0x3f` (an entry cannot inject colour bits the panel does not have), and the
  input byte's `v & 0xc0` is ORed straight back. This is what makes palette
  swaps, tints, fades and palette cycling possible **without redrawing a single
  op**: the draws, `work`, the dirty record and the cost model are untouched,
  and a swap is a 64-byte table write. The table is read once per pixel and
  **not retained** — pass it again next frame — and `lut == NULL` is exactly
  `c_quantize_frame`. **Cost:** one dependent table load per aperture pixel plus
  one read of the destination byte. A caller who does not need a palette should
  keep calling `c_quantize_frame`; the plain writer carries no branch, no table
  and no spare pass for this feature, and the 13 committed goldens are the proof
  that its code path did not move. Identity (`lut[i] == i`) is byte-identical to
  `c_quantize_frame` and is asserted for every scene in `tests/test_color.c`.
  Dither and the LUT stage are alternative writers by design: a dithered code
  is not one palette entry, so the CLUT stage packs with the exact arithmetic
  and has no `dither` argument. That describes the current writer; the policy
  that supersedes the exact-only path is
  `site/docs/QUANTIZATION_AUTHORITY.md`. The 64-entry table and reserved-bit
  masking remain as documented here.
- **bits 7..6 of the packed byte are RESERVED and unused.** `00rrggbb` uses six
  bits; the top two are reserved, always zero, and nothing in this engine writes
  them. They were held for a temporal-dither phase and that is **rejected** on
  power grounds: a per-pixel temporal phase dirties every dithered pixel every
  frame, so the panel would be rewritten continuously instead of flushed by
  dirty lines — bus bandwidth and power this device cannot spare. The CLUT stage
  passes the bits through untouched (see above) rather than deciding their
  meaning; a future use must be written into the frame contract in
  `include/gyrfalcon_color.h` first.
- paint vocabulary: `lk_cpaint` — SOLID, GRADIENT, PATTERN (integer stipple),
  TEXEL (paletted blit). Every verb that samples a paint honours all three it
  can resolve; TEXEL belongs to `c_blit`.
- `c_image(c, x, y, w, h, src, src_stride)` — **opaque true-colour blit.**
  `src` is `w × h` bytes of **packed RGB222** (`00rrggbb`, one byte per pixel),
  walked with `src_stride` bytes per row so a sub-rect of a larger buffer blits
  without a copy. It is the only verb that draws full-palette content: the paint
  vocabulary tops out at TEXEL's **16** entries (`bpp ≤ 4`), so photographic or
  cover-art material — all 64 colours — was unreachable at any size. Two clauses
  are load-bearing: **bits 7..6 of each source byte are RESERVED and ignored**
  (the same rule `c_quantize_frame_lut` applies; `lk_rgba_from222` masks per
  channel anyway), and **there is no alpha — the mask is baked by the producer**,
  so every source pixel composites at alpha 255, i.e. it **replaces** the
  destination. Every pixel goes through `c_plot`, so the clip stack, the round
  aperture, the dirty-line mask, the dirty bbox and `touched_pixels` behave
  exactly as for a `c_rect` of the same area; `src_stride < w` is rejected and a
  degenerate call draws nothing. A producer that circle-masks and dithers to
  RGB222 round-trips **byte-exactly**: blit 1:1 at the origin, then
  `c_quantize_frame(c, 0)`, and the packed frame equals the source buffer — the
  identity the `blit-and-text` gate pins.
- `c_blit_a8(c, x, y, w, h, cov, stride, paint)` — **8-bit coverage blit, a
  *source kind* and not a font API.** `cov` is one byte per pixel of pure
  coverage (`0` = nothing here, `255` = the paint's colour, fully), walked with
  `stride` bytes per row so a sub-rect of a wider mask blits without a copy; the
  colour comes from a `lk_cpaint`. Coverage is what every antialiasing producer
  already has — an MSDF/SDF glyph sampled on the CPU, a soft shape mask, a matte
  — and nothing here knows about fonts: text is one producer of a mask, not a
  mode of the verb. The point is **z-order**: a glyph drawn this way is an
  ordinary draw at its call site, so it composites between other elements
  instead of over a finished frame. Alpha is `(paint.a * cov + 127) / 255` —
  the same round-half-up-over-255 `c_composite` applies to every channel — so coverage *modulates* the paint's alpha, and an all-255 mask is
  byte-identical to a `c_rect` of the same area with the same paint (gated).
  `cov == 0` **skips** the pixel: no write, no dirty bit, no `touched_pixels`
  (the `c_blit` `trans_idx` / `c_text` non-opaque convention, not
  LK_CPATTERN's visit-and-composite-transparent-black). SOLID, GRADIENT and
  PATTERN resolve per pixel through `c_paint_at`; TEXEL draws nothing, exactly
  as for every verb but `c_blit`.
- draws: `c_clear`, `c_rect`, `c_rect_outline`, `c_disc`, `c_line`, `c_ring`,
  `c_arc`, `c_point`/`c_get` (raw pixel), `c_blit`, `c_image`, `c_blit_a8`,
  `c_text`, `c_cd_disc`.
  Radius/circle geometry follows `c_disc`'s integer lattice rule (see the
  conventions block in `include/gyrfalcon_color.h`).
- state: `c_init` (never touches the buffers), `c_clip_push`/`c_clip_pop`,
  `c_dirty_reset`, `c_stats_get`, and `c_dirty_lines`/`c_dirty_rect` so a
  consumer can flush only the lines that changed.
- shared surface (`include/gyrfalcon.h`): `lk_rect`, `LK_TURN` (BAM16 angles),
  the `gfx_stats` frame-cost record, `lk_bam_sincos`, `gfx_hash_frame`.

`lk_bam_sincos` samples a committed 256-entry Q1.15 sine table; the CD face's
grating/coat math is fixed-point end to end.

## Non-goal: no curve model

Gyrfalcon deliberately has no curve or path model — no Bézier, no path builder,
no flattening. Curve work belongs to the font engine (`../sepia/`), which bakes
glyphs to bitmaps on the host, so the on-device contract never has to carry
floating-point curve maths.

## Gate

```
cmake --preset host-debug && cmake --build build/host-debug && ctest --preset host-debug
```

The host gate registers one CTest entry per documented claim (see
`gyrfalcon/CMakeLists.txt` and `../docs/TEST_SUITES.md`). `colour-goldens` renders every scene in
`tests/scenes_color.c` twice, compares the RGB222 frames byte-for-byte
(determinism), and checks the committed FNV-1a hashes plus the clip-stack,
`c_init` and CD-parity gates. The other five exist because a hash mismatch
says "something moved" but not *which documented property broke* — each is
named after the claim it proves, and its failure message quotes the doc
section:

| entry | proves |
|---|---|
| `colour-goldens` | determinism + the 13 committed hashes (3 packings) + the palette-LUT identity equivalence (11 scenes), 64-code coverage, both masks |
| `geometry-conventions` | disc lattice counts, ring ink-set, ring-vs-disc per radius, gap-free 8-adjacency at every radius, arc endpoint/wrap/negative start |
| `blit-and-text` | 1/2/**4**-bpp MSB-first paletted blit, `trans_idx`, all 96 glyphs position-exact; `c_image`'s RGB222 round-trip identity, reserved bits, stride independence, clip/`c_rect` equality and dirty accounting; `c_blit_a8`'s full-coverage `c_rect` equivalence (6 paints), the `cov == 0` source skip, the `(paint.a*cov+127)/255` ramp, stride, clipping and degenerate inputs |
| `shared-surface-seams` | `lk_bam_sincos` quadrants/table/scale, the Q1.15 sine table, `gfx_hash_frame` against published FNV-1a vectors, clip-index clamp, dirty-record arithmetic |
| `library-purity` | the freestanding claim as a property: no heap/RNG/clock/libm/stdio symbol reaches the library, and no floating-point type appears in it |
| `compositing-and-packings` | source-over across all 256 alphas, per-mode pixel truth for every `LK_BLEND_*` (both writers), the blend identities and extremes, the mode as canvas state, COPY/DESTINATION_OUT, the documented `170 vs 123` blend, the single-writer rule, dither inert outside RGB222 |
| `ops-stream` | writer+executor is byte-identical to calling the same engine verbs directly (including a `blend_mode` frame); rejection cases paint no pixel; the classification is compared to the layout table in both directions; clip is frame-scoped; the committed byte vectors that pin today's v8 emitter bytes; CRC-16 known-answer and the RGB565 wire round-trip |
| `retired-opcode-refusal` | all seven reserved v3/v4 ids are named from the generated table, refused in both dialect walks with KDP's reason and paint no pixel; no active op reuses their numbers and `state_core` is `GFX_OP_STATE_CORE` |

Gate-row wording below names the assertions the current gates make; the
RGB222-only dither phrase in `compositing-and-packings` is historical and is
superseded by `site/docs/QUANTIZATION_AUTHORITY.md`. Re-baselining packed
goldens is owner-gated and does not change code symbols or tests here.

Tests share the `CHECK` harness in `tests/gate.h` — deliberately not
`assert`, so no preset can compile the checks away. `kin-emu --scene NAME
[--ansi] [--out f.png]` dumps a frame for eyeballing. Presets live in
`CMakePresets.json` (`host-release`, and `GYRFALCON_WASM=ON` with
`cmake/wasm32-toolchain.cmake` for the object-only module build).

`gyrfalcon-bench` (host-release, **not** a CTest entry) prints the hot-path
table — clear, solid/gradient rect, disc, a full-frame `c_image`, the 240x240
and 16x16 `c_blit_a8` rows with their `c_image`/`c_rect` references, text, both
quantise depths and a full `home` frame — so a regression is visible in review;
wall clock never fails a gate.

## `ops/` — the op table, and the op stream

`ops/ops.json` is a byte-identical mirror of `kdp/ops/ops.json`, the op-table
**authority** (wire v8: 33 retired ids are reserved forever, including the
seven v3/v4 retirements, and `state_core` is 0xCD / `GFX_OP_STATE_CORE`; see
`ops/ops.json:5`). Regenerate both trees from `kin-engines/kdp`
with `python3 tools/genops/genops.py --mirror ../gyrfalcon`; `--check`
regenerates in memory and fails if any committed artefact differs. Never edit
a generated file by hand.

The table has two consumers inside this library, and they are the second half
of the engine's public surface (`include/gyrfalcon_ops.h`):

* **the emitter** — `ops/generated/ops_emit.c`, one `gfx_emit_<op>` per wire op,
  generated from the table so the bytes cannot drift from the spec, operating on
  a caller-owned arena with atomic appends. There is no emitter for `END_FRAME`:
  its CRC covers everything before it, so `gfx_op_end` is the only thing that can
  write a valid one;
* **the executor** — `src/ops_exec.c`, which decodes a frame, validates it
  (payload sizes in a first pass, then the CRC), and drives the ordinary colour
  API. Its field offsets come from generated `GFX_OP_<OP>_<FIELD>_OFF` macros,
  and clip is frame-scoped: anything a frame leaves open is unwound at
  `END_FRAME`. **ops-out**: a producer emits ops, one native rasteriser produces
  the pixels, and the same bytes are the mirror wire.

The generator enforces two things the previous hand-written codec could not:
`op.engine` must name a symbol a public header actually declares (the phantom
`gfx_prim_*` names that killed the 2026-10-21 codec now fail the build), and any
op carrying a blob must declare how its length is derived. The wire, the
supported-op set and the reasoning are written up in
[`../docs/OPS_STREAM.md`](../docs/OPS_STREAM.md); the cross-repo byte vectors are
`ops/vectors/kdp_v6_scene.hex` and `ops/vectors/kdp_v6_core.hex`. Those filenames
name the v6-era vectors; they pin today's v8 emitter bytes, not v6 frames
(`ops/ops.json:5` refuses v6 and older frames before any op is read).
