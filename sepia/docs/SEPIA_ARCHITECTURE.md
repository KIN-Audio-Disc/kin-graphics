# Sepia — V1 architecture and specification

> **Status: specification (2026-10-25), now with a shipped implementation.** The
> decisions below — output format, determinism, anti-aliasing, font licence — are the
> authority for the host baker and the integer runtime. The runtime's API, arithmetic
> and ownership boundary are stated separately in
> [`SEPIA_RUNTIME.md`](SEPIA_RUNTIME.md); this document remains the design argument.

## 0. How to read this

1–4 are the *why*; 5–12 the *what*, §11 the ABI between baker and device; 13–18 the determinism
contract, licence, inherited knowledge, gates, build order and owner decisions.
**Recommendation** means this document argues for it; **open decision** means §18.

## 1. Why now: the post-mortem of "text" as a bitmap

The colour engine's whole text capability is three things:

| fact | where |
|---|---|
| `extern const uint8_t font_6x8[96][6];` — ASCII 32..127, column-major, bit row = `(byte >> row) & 1` | `gyrfalcon/src/font_6x8.c` |
| `typedef enum { LK_FONT_6X8 = 0 } lk_font_id;` — one enumerator, and the only one | `gyrfalcon/include/gyrfalcon.h` |
| `void c_text(...)` — a 5×7 cell in columns 0..4, column 5 always zero as the gap, fixed 6-px advance, bytes outside 32..127 become `?`, any other `lk_font_id` returns before drawing; 1 bit per pixel, `fg` on a set bit, `bg` when `opaque` | `gyrfalcon/src/ctext.c` |

There is no defect in that code; it does what it says. The problem is what it cannot say. **One
face** — a second face is an engine change, not a data change. **One size** — 6×8 at every call, and
block-scaling a 5×7 bitmap is not a typeface. **One advance** — 6 px, so `i` is as wide as `M`. **No
kerning or Unicode.** **No anti-aliasing** — 1 bit, so stems land on a pixel boundary or not at all:
that is why it reads like a spreadsheet.

The face is not even a design: a public-domain 5×7 bitmap authored here, which is why the engine
has never had to answer the licence question a real typeface forces (§14).

## 2. The name

`sepia` is the genus of the cuttlefish, and sepia is the ink it makes — the ink writing was made of.
Ink → text, the right level for an engine whose output is literally coverage; one taxonomic name per
engine, one metaphor each, and a cephalopod with ink is a new family. Still an **owner decision** (§18.1).

## 3. Scope

**In.** TrueType parsing (`cmap`, `head`, `hhea`, `hmtx`, `maxp`, `loca`, `glyf`, `kern`) and, subject
to §18.5, CFF charstrings; outline extraction; adaptive quadratic and cubic flattening; deterministic
scanline rasterisation with a stated coverage contract; advances and bearings in whole pixels; kerning
from the font's pair data; baking to cells plus tables; emission as a C header.

**Out, permanently** — not "later", but "not this engine":

- **Text shaping** (GSUB/GPOS substitution, ligatures, contextual forms, mark attachment, Arabic
  joining, Indic reordering). A fixed-string UI on a 240×240 panel does not need it: the strings are
  authored by the people who choose the font, and there is no locale-dependent input.
- **Bidirectional text**, **complex scripts**, **runtime font parsing on the device** (§4),
  **variable axes and colour fonts**, **font hinting** — a bytecode interpreter, which baking at a
  fixed size replaces with the baker's own rasteriser.
- **Any curve or path primitive in `gyrfalcon`** — non-goal, §4: its verb set stays closed (`c_init`
  through `c_dirty_*`), and `c_arc` is an integer BAM16 sweep, not a curve.

## 4. The central architectural claim: a host-side baker

The runtime half of that split is now real: `src/` samples the baked atlas and
emits coverage through a caller-supplied sink, while the consumer keeps layout,
palette, canvas and wire intent. See [`SEPIA_RUNTIME.md`](SEPIA_RUNTIME.md).

TrueType outlines are quadratic B-splines; CFF outlines are cubic Beziers. Flattening either
needs subdivision, and subdivision is floating-point work — the integer alternative, recursive
midpoint de Casteljau at a fixed depth, has already chosen its answer before it starts, because a
fixed subdivision count is a smoothness preference dressed as arithmetic.

`gyrfalcon`'s contract forbids that work on device (`AGENTS.md` §2): integer-only, no float, no libm; no
heap; byte-identical golden frames on a 240×240 RGB222 panel; and a composite-then-quantise model where
verbs composite into a caller-owned RGB888 `work` buffer and `c_quantize_frame` packs RGB222 once per
frame. So:

> **sepia is a host-side font baker.** It parses the font, flattens the curves, rasterises, and
> emits a compile-time artefact of `const` tables that the engine blits. The device never parses
> a font, never sees a Bezier, never runs a float, so the curve maths never has to satisfy the
> on-device contract — it never runs there.

It is the existing build-time-generator shape (§15.5), and it makes **Bezier an explicit non-goal for
`gyrfalcon`** — said plainly so nobody proposes `c_path` "because text needs curves". One host-side float
stage with a pinned, capped, integer-decided stop rule (§7, §13); a device draw of one palette build and
one blit per glyph; zero RAM (§15.6). The price: a font file, a build step, fixed sizes.

## 5. Input: what sepia reads

One file, read as bytes, parsed by the baker; the tables read are listed in §3, everything else is
ignored and the banner says so, so nobody believes `GPOS` was applied. The baker rejects rather than
repairs, each failure named: a missing table, an unread `cmap` format, an unsupported charstring
operator, a glyph with no outline, a composite past the recursion cap, upem outside 16..16384.
**Identity is the font's glyph index**, glyph 0 being `.notdef` — sepia never renumbers.

## 6. The pipeline

`read + validate` → `cmap` (codepoint→glyph) → `outlines` (font units) → `transform` (Q16.16 pixels)
→ **`flatten` (float, capped)** → `quantise` (integer pixels) → `rasterise` (4-bit coverage) →
`metrics + kern` → `pack + emit` (one generated C header).

Everything is integer except `flatten`, the only float stage in the product; and because `quantise`
returns integer pixels, the rasteriser is a pure integer scanline converter, so "coverage is integer
once geometry is fixed" (§13) is structural rather than a promise. One run per (face, size) pair.

## 7. Bezier flattening policy

**Adaptive subdivision, an explicit flatness tolerance in pixels, a hard cap.**

- **Tolerance 0.25 px** at 11–32 px sizes (a recommendation). One coverage level at 4 bits is 1/16
  px of area, so 0.25 px is at the edge of what the quantiser can express; 0.5 px shows flat spots on
  bowls at 13 px, 0.1 px multiplies points for no gain. **Quadratic and cubic** both use the midpoint
  rule, depth-first and left-first, so polyline order follows the input, not an allocator.
- **Hard cap: depth 8 per segment**, plus a per-contour point cap. The cap makes a pathological
  outline — enormous control points, a near-cusp — finite *and* reproducible; without it the flatness
  test recurses toward 2⁻³⁰ px. At the cap the segment is accepted as it is and a counter increments,
  so it cannot silently cost quality: §16.3 asserts zero.
- **Subdivide in float, decide in integers** (§13, D-3); **curve-to-line before rasterisation,
  always** — the rasteriser never sees a curve, which keeps it honest.

## 8. Rasterisation and the anti-aliasing contract

**Recommendation: 4-bit coverage, 16 levels.**

- **The panel cannot express 8 bits.** RGB222 is two bits per channel — 0/85/170/255, 64 colours — so
  256-level coverage quantised to 2 bits per channel loses most of what the precision paid for, and 8 bpp
  doubles every cell's flash for levels the panel discards.
- **8 bits does not fit the only existing blit path.** `c_blit` accepts `bpp` of 1, 2 or 4, nothing else
  (`cblit.c`): 4-bit coverage blits today with no engine change (§11.6), 8-bit cannot be blitted at all.
  **1 bit is what we have now**, and it is why text looks like a spreadsheet.
- **16 levels maps exactly onto the palette**: coverage *c* → alpha `c * 17`, exact (`15 * 17 == 255`).

The contract, stated so it can be gated:

1. A cell is the glyph's **ink bounding box** rounded outward, origin at its top-left; a glyph with no
   ink has `w == h == 0`.
2. Coverage is the fraction of the pixel covered under the **nonzero winding rule**, accumulated in
   fixed point over a scanline of the flattened polygon (integer edge stepping, signed areas); a 4×4
   supersample grid is acceptable only if its offsets are gated.
3. Coverage quantises to 0..15 by rounding to nearest; full coverage clamps to 15 (alpha 255), so a
   solid interior is exactly the foreground. **0 coverage means no write at all** — not a write of the
   background — which is what lets text sit over arbitrary content.
4. **No gamma correction, no subpixel (LCD-RGB) rendering** — a LUT the compositor lacks, and 3× the
   cells. **Compositing is the existing source-over** `(s * a + d * (255 - a) + 127) / 255`, quantised to
   RGB222 once at frame end.

## 9. Metrics

Font units → pixels exactly once, with one **round-half-up** rule for advances, bearings and kern
deltas alike, stated in the emitted banner: `px = (font_units * size_px * 256 + upem * 128) / (upem * 256)`.
Two rules (round advances, floor bearings) give line widths no reference can reproduce, and §16.4 is
a sum, so a per-glyph bias accumulates along a string.

Per glyph: `advance` (`uint8_t`, from `hmtx`), `bearing_x` (`int8_t`, left edge of the cell relative to
the pen, negative for `f` or `j`), `bearing_y` (`int8_t`, the cell's **top** relative to the baseline,
positive **down**). Per face: `ascent`, `descent`, `line_gap` from `hhea`, plus the line height. The
`bearing_y` sign removes the flip every text implementation gets wrong once. **No synthetic styles**:
faux-bold smears and re-rasterises, oblique shears — a second baked face is cheaper and honest.

## 10. Kerning

**Source: `kern` table format 0** (horizontal, non-cross-stream); `GPOS` `PairPos` is out of scope
for V1 unless §18.6 says otherwise, and when it lands it feeds the same table. A pair is
`(left, right, delta)`, delta scaled by the §9 rule and clamped to `int8_t`; **zero deltas are
dropped** so the table cannot carry no-ops, and a duplicate pair is a baker error.

**Lookup is a sorted binary search on one `uint64_t` key**, `((uint64_t)left << 16) | right` — numeric,
platform-free, no struct compare, no padding in the key; a few hundred pairs is under ten probes.
**Kerning is per (face, size)** because the delta is already whole pixels (§12).

## 11. The output artefact

The ABI between baker and device.

### 11.1 Coverage store: cells, not a shared rectangle

**One atlas of tightly packed per-glyph cells concatenated into one byte array, with a per-glyph
offset** — not a wide sheet. The reason is `c_blit`, not taste: it derives its source stride from the
`w` argument (`src_stride = (w * bpp + 7) / 8`), so it can only blit a bitmap packed for *its own
width*, and a window into a sheet has a different pitch and would blit garbage. Each cell's rows are
packed for its own width (`ceil(w / 2)` bytes at 4 bpp), cells concatenate in glyph-index order on byte
boundaries, no padding and no gutter, and `cell_off` is a `uint32_t` offset into the atlas.

Bit order: 4 bits per pixel, **MSB-first, high nibble = left pixel**, exactly `c_blit`'s decode; 0 = no
coverage, 15 = full, rows top to bottom. A sheet needs a stride-parameterised coverage verb (§18.10).

### 11.2 Glyph descriptor

```c
typedef struct {
  uint32_t cell_off;  /* byte offset into the face's coverage array      */
  uint8_t  w, h;      /* cell size in px (0,0 when the glyph has no ink) */
  int8_t   bearing_x; /* cell left edge relative to the pen, + = right   */
  int8_t   bearing_y; /* cell TOP relative to the baseline, + = down     */
  uint8_t  advance;   /* px                                              */
} sepia_glyph;        /* 10 bytes, alignment 2 */
```

Ten bytes, field-ordered so the byte-sized pairs pack with no padding, indexed by **glyph index**.

### 11.3 Codepoint → glyph mapping: a sorted range table

```c
typedef struct {
  uint32_t first;       /* first codepoint in the run                    */
  uint32_t last;        /* last codepoint, inclusive                     */
  uint16_t glyph_base;  /* glyph index of `first`; the run is contiguous */
} sepia_range;
```

Maximal contiguous runs, sorted by `first`, non-overlapping; lookup is a binary search then
`glyph_base + (cp - first)`; anything unlisted resolves to glyph 0. **Why not a flat `0x10FFFF`
array:** 1,114,112 entries — 2,228,224 B at `uint16_t`, mostly zero, on a 240×240 device. **Why not a
trie:** it wins only when codepoints scatter across many high planes, and stays the documented upgrade
behind the same function.

### 11.4 Kerning table

`{ uint64_t key; int8_t delta; }` — key as in §10, sorted ascending, binary searched; struct-padded
unless §18.7's blob form is chosen.

### 11.5 The emitted header

One generated header per (face, size), never edited:

```c
/* GENERATED by sepia/tools/bake/bake.py from <font> at <size>px - DO NOT EDIT.
 * Input sha256: <hex>   Licence: <SPDX id>   (sepia/fonts/PROVENANCE.md)
 * Metrics: round-half-up, one rule for every metric; bearing_y is +down. */

typedef struct {
  uint16_t px_size, upem;
  int16_t  ascent, descent, line_gap;
  uint8_t  cov_bits;          /* 4 */
  uint16_t glyph_count, range_count, kern_count;
  uint32_t atlas_bytes;
  const uint8_t     *atlas;   /* concatenated 4-bpp cells, MSB-first    */
  const sepia_glyph *glyphs;  /* by glyph index                         */
  const sepia_range *ranges;  /* sorted by `first`                      */
  const sepia_kern  *kerns;   /* sorted by `key`                        */
} sepia_face;

extern const sepia_face sepia_face_<name>_<size>;
```

Everything is `const`, so the whole artefact — atlas included — is **flash, not RAM** (§15.6), and the
header is self-contained (`<stdint.h>` and nothing else): no dependency, no build coupling, no source
file.

### 11.6 How gyrfalcon draws it — the zero-change path

The artefact is shaped so the existing engine consumes it with **no new verb and no new dependency**,
via `c_blit` and a 16-entry straight-alpha palette:

```c
/* once per (face, colour): 16 entries, 64 B, on the stack */
lk_rgba pal[16];
for (int i = 0; i < 16; i++)
  pal[i] = (lk_rgba){fg.r, fg.g, fg.b, (uint8_t)(i * 17)};
lk_cpaint ink = lk_cpaint_texel(pal, 4, /*trans_on=*/1, /*trans_idx=*/0);
/* per glyph: `pen` is the advance origin, `baseline` the text row */
c_blit(c, pen + g->bearing_x, baseline + g->bearing_y,
       g->w, g->h, face->atlas + g->cell_off, ink);
pen += g->advance;
```

`c_blit` composites `pal[idx]` through `c_plot`, which applies source-over with `pal[idx].a` as alpha:
coverage arrives as **real per-pixel alpha**, not a colour pre-blended against a guessed background, so
text composites correctly over any content and the frame is quantised once at the end. `trans_idx = 0`
skips zero-coverage nibbles entirely, so blank area costs no write and no dirty-line mark.

## 12. Sizes, and the price of baking

**Baking fixes the pixel size.** A 4-bpp cell cannot be scaled — block-scaling is blur, and
resampling on device reintroduces the float this architecture exists to avoid. So the face is baked
once per size, in **pixels**: no DPI, no runtime scale factor. **Recommendation: two sizes in V1**, a body
around **13 px** and a display around **26 px**. At 13 px an average advance is about 6–7 px, so a
240-px line holds some 35 characters — a short sentence or a list row; at 26 px it holds about 18 — a
title, one menu selection. A third size is a third flash cost for a case the content has not
demonstrated (§18.3).

**The cost, as a formula.** For `A` glyphs, one size is `Σ ceil(w_i / 2) * h_i` atlas bytes plus `10 * A`
descriptors. Worked example, assumptions stated: 96 ASCII glyphs at an average 7×10 px ink box is
`ceil(7/2) * 10 = 40` B each — about 3,840 B of coverage and 960 B of descriptors: a few kilobytes of
flash per size, not tens. §16.5 prints the real number.

## 13. Determinism contract

**The artefact must be byte-identical across hosts, compilers, architectures and interpreter versions**
— harder than the device's problem, because the baker runs on a developer machine.

**D-1 — One float stage, one quantisation boundary.** Float is permitted only in flattening, and its
output is quantised to Q16.16, then to integer pixels, before the rasteriser sees it. **Any float that
influences output is confined to one documented stage, and that stage's output is quantised before it
reaches the artefact.**

**D-2 — Only exactly-rounded operations in that stage.** `+ - * /` and `sqrt` in `double`, nothing else:
no `sin`, `cos`, `pow`, `exp`, `atan`, `hypot`, no FMA. Flags: `-ffp-contract=off`, never `-ffast-math`,
never `-march=native`. A probe here caught clang fusing a test's own expression on one architecture and
not another.

**D-3 — Decide in integers, cap, and count the caps.** The stop test compares quantised squared distances
against a squared integer tolerance, so a last-bit `double` difference moves a coordinate one Q16.16 unit
but cannot change the recursion tree, the point count or the point order; depth 8 per segment and a
per-contour point cap are named in the banner, and the cap-hit counter stops a cap costing quality
silently (§16.3).

**D-4 — Everything emitted is in a declared order** — glyphs by index, ranges by `first`, kerning by the
`uint64_t` key, the atlas in glyph order. **No hash-map iteration order may reach the artefact**: sort
explicitly even though Python dicts preserve insertion order, because insertion order is a property of
the code path.

**D-5 — No ambient inputs, and regenerate.** No clock, seed, locale, environment, filesystem order (a
build glob must be sorted) or network; the input is the font's bytes plus the baker's constants. And
`bake.py --check` regenerates and fails if a committed artefact differs, byte for byte: the
`genops.py --check` contract, applied to fonts (§15.5).

## 14. Licensing — a first-class decision, not a footnote

**The look is a typeface, and a typeface is property.** The monochrome-handheld idiom — tall condensed
caps, tight stems, generous round forms — is set in **Chicago**, which is Apple's. It is not free to
redistribute, its name is a trademark, and "it looks like a 1990s handheld" changes nothing about whose
outlines those are.

**What the reference page does, and why it does not help.** The shared reference page (its link now
404s) declares `font-family: ChicagoKare, Krungthep, system-ui;` with **no `@font-face` rule anywhere
on the site** — a page relying on fonts *installed on the viewer's machine*, with a system fallback
behind them. A device has no installed font set and no fallback: if the font is not in the image, the
text does not exist. So this engine must **ship** a font file, or an atlas baked from one, and an
atlas is a derivative of the font — the licence question is identical either way.

**What must be true before any code:** the licence permits **redistribution inside a firmware image**
(commercial product, no per-unit royalty); it permits **modification and subsetting**, because baking is
a derivative and subsetting a modification; its **attribution can be met on a 240×240 device** (notice
in a legal screen or the committed docs, licence text in the tree); and the **font file itself is
committed**, or its bytes pinned by hash and archived. The SIL Open Font License satisfies the first two
but adds a condition — a face with a Reserved Font Name may not be distributed under that name once
modified, and subsetting is commonly treated as modification. The artefact is named by *our* identifier
anyway (§11.5); record the condition, don't assume it.

**"We will use Chicago" is not a decision until the licence is in hand.** It is a preference with a legal
question attached, and it must land **before any code**, because it decides whether the baked artefact may
be committed here at all — an artefact derived from a font we cannot redistribute cannot live in this
repository. The only settled licence in the tree is the existing 5×7 table, public domain by its author's
dedication: it was made here. The gate is `font-provenance` (§16.7); until that font lands, the folder
holds only a README pointing at §18.2.

## 15. Inherited engine knowledge

Each item is a defect or near-miss from this repository, and each applies to a font baker that thinks it
is somebody else's problem.

### 15.1 `long` is 32-bit on the ILP32 target — widen to `int64_t`

A `gyrfalcon` fix widened a rect path's derived coordinates to `long` to stop overflow at extreme
origins, with a header comment claiming off-canvas boxes could no longer wrap. It passed every host gate
— on LP64 `long` is 64 bits — and was wrong on the device, where `long` is 32 bits and the overflow was
exactly as before. **Here:** atlas offsets, `uint64_t` kern keys and `w * h` areas use explicitly sized
types, and every emitted field width is checked against the largest value the baker can emit — a
`uint16_t` offset overflows at 64 KiB.

### 15.2 The same rule on every path, or it is not a rule

The audio library's 16-bit encoder had three defects at once: it truncated instead of rounding (a 0.5
constant became 16383, decoding to 0.499969482 — a −6.1e−05 relative error, forever); it was
**backend-dependent**, SSE rounding while scalar, NEON and MVE truncated, so identical audio became
different bytes per build; and its NEON min/max propagated NaN. The lesson is not "round correctly" but
**one rule on every path**, and the fix demanded 0 LSB parity rather than tolerating 1. **Here:** this engine
has *two possible paths to the same artefact* — quadratic and cubic (§18.5) — and they must agree on
rounding, tolerance, ordering and caps, or one face at one size yields two headers.

### 15.3 A golden hash says "something moved"; a named gate says "what moved"

`gyrfalcon` learned this expensively: one `colour-goldens` test pinned eleven hashes, and a failure said
"something moved" across sixteen frames. The fix was named gates, whose name is the claim it proves.
**Here:** an atlas hash is the cheapest regression detector and will be the first gate written, and it is
useless for the failure that matters most — "the text got *slightly* worse". One nibble moves on 200
glyphs and nothing says whether it was the tolerance, the rounding or the packing.

### 15.4 `-DNDEBUG` deletes assertions; `-UNDEBUG` in every test config

`nautilus/tests/CMakeLists.txt` used bare `assert`, `host-release` compiles with `-DNDEBUG`, and **45
assertions** across three tests were absent from the release lane — which reported `3/3 passed` for
programs with no checks in them. Fixed with `-UNDEBUG` everywhere. **Here:** the consumer gate (§16.6) is
C in the release lane, so use a `CHECK` macro that survives optimisation.

### 15.5 A build-time generator precedes a runtime parser here — and why

`gyrfalcon/tools/genops/genops.py` generates every op-surface artefact from one JSON table, and `--check`
regenerates in memory and fails if a committed artefact differs, so "a table edit that was not propagated
is a red build rather than a silent divergence". The device cannot afford the parser (RAM, flash and —
decisively here — *float*). **Here:** the strongest independent argument for §4 — with its cost, that the
artefact is a build product kept honest by regeneration.

### 15.6 Footprint is additive, and a full-screen coverage buffer is 57,600 B

A size gate that measures static RAM and another that measures buffers can both pass while their sum
exceeds the device; the audio library's combined gate prints both halves on one line against a 256 KiB
budget (59,028 B static + 185,656 B buffers, 17,460 B headroom). **Here, numerically:** a 240×240 one-byte
coverage buffer is **57,600 B** — a quarter of that budget for one screen of text — and that is the shape
a *runtime* rasteriser forces, somewhere to accumulate coverage before compositing. The baked artefact
avoids it entirely: `const`, so flash, and the draw path needs only 64 bytes of palette on the stack. The
**flash** number is what grows with sizes and glyphs and must be printed explicitly, and anyone proposing
an on-device renderer must answer for 57,600 B of scratch plus a float rasteriser plus a parser.

## 16. Gate plan

Nine gates, one entry each, named after the claim it proves, each shown to fail before it is believed:
mutate the baker or the artefact and confirm exactly one gate goes red (§15.4).

| # | gate | the question it answers |
|---|---|---|
| 1 | `bake-reproducible` | is the artefact a function of its input bytes? |
| 2 | `glyph-shape` | did any glyph's *shape* change, and which property? |
| 3 | `flatten-error` | is the flattened geometry within the stated error bound? |
| 4 | `metrics-line-width` | do advances, bearings and kerns add up to real line widths? |
| 5 | `size-budget` | flash spent, and RAM spent, on one line against a stated budget |
| 6 | `no-device-parser` | does the artefact blit with no parser, no float, no allocation? |
| 7 | `font-provenance` | is every input font's licence recorded and pinned? |
| 8 | `cmap-coverage` | does every codepoint we claim resolve, and nothing else? |
| 9 | `kern-lookup` | does binary search agree with a linear scan on every pair? |

What makes them worth having: **1** pins a golden FNV-1a 64 over the atlas bytes as well as the
regeneration check, catching a baker change that left the tables structurally valid. **2** compares
*named* properties against committed references for `o`, `H`, `j`, `/` — never a bare hash. **3** is a
circle from four quadratic arcs, deviation within 0.25 px, plus a pathological curve that must terminate
*with* a non-zero cap count. **6** compiles and blits against `gyrfalcon`, then checks the symbols.

## 17. Implementation order

Smallest first, each step ending in a gate that can fail, each leaving the suite green.

1. **Baker skeleton** — one input path, one output path, a banner, `--check`, an empty face. Gate
   **`bake-reproducible`**.
2. **Metrics only** — `head`, `maxp`, `hhea`, `hmtx`; zero-size cells. Gate **`metrics-line-width`**,
   which can fail on the rounding rule with no outlines at all.
3. **Flattening, then the rasteriser** — contours to Q16.16 polylines with tolerance, cap and counter,
   then integer area accumulation with 4-bit coverage and bbox cropping. Gates **`flatten-error`**,
   **`glyph-shape`**.
4. **Pack and emit** — cells, descriptors, the header, the draw loop as a test helper. Gates
   **`no-device-parser`**, **`size-budget`**; after this the text is better or the architecture is wrong.
5. **cmap** — formats 4 and 12, range table, `.notdef`. Gate **`cmap-coverage`**.
6. **Kerning** — `kern` format 0, scaled, rounded, sorted. Gate **`kern-lookup`**.
7. **Second size** — the §18.3 set; the pipeline is now explicitly per (face, size). Gate
   **`size-budget`**.
8. **Licence and provenance** — `PROVENANCE.md`, the licence text, the gate, and *only then* the first
   real font: a baker can run on a placeholder face, but no artefact is committed before the licence.
9. **CFF (cubic)**, if §18.5 says yes — a Type 2 interpreter plus the §15.2 parity gate.

## 18. Open decisions — owner, before implementation

1. **The name.** `sepia` — the cuttlefish genus and the ink writing was made of. Confirm, or rename now
   (one `git mv`).
2. **The font, and its licence.** Which face, under which licence, with which obligations (§14). Blocks
   step 9 and *any* committed artefact. "Chicago" is a preference, not a decision.
3. **Which pixel sizes, and how many.** Recommendation: two, ~13 px and ~26 px (§12); exact values need
   real strings, because 1 px is a 7 % change in stem weight.
4. **Coverage depth.** Recommendation: 4 bits (§8) — 2 bits per channel on the panel, and `c_blit` takes
   only 1, 2 or 4 bpp; 8 bits needs a new verb *and* twice the flash for levels it discards.
5. **CFF (cubic) in V1, or TrueType (quadratic) only?** Quadratic-only is the smaller step and covers more
   freely licensed faces; CFF adds a Type 2 interpreter and the §15.2 parity obligation.
6. **Kerning in V1, and from which table?** Recommendation: yes, from `kern` format 0. `GPOS` matters
   because many modern faces carry kerning *only* there — which ties this to decision 2.
7. **Emission: a C header, or a binary blob?** Recommendation: the §11.5 header — no build coupling, no
   I/O, no loader, no dependency, diffable as text. A blob wins only if a non-C consumer needs the same
   bytes (decision 8).
8. **Does sepia ever ship a runtime reader API for non-gyrfalcon consumers?** A host mirror could read the
   tables if the layout were specified independently of the C structs. Recommendation: no for V1, with §11
   precise enough to add one later.
9. **Does sepia own any device-side code at all?** Recommended: no — the artefact is data, the draw loop is
   a dozen lines in the caller, the engine has no C library. Confirm: it decides whether this folder needs
   a CMake target.
10. **Cells versus a rectangular atlas.** §11.1 recommends cells because `c_blit` derives its stride from
    its width argument. A sheet needs a stride-parameterised coverage verb — a `gyrfalcon` decision.
11. **Which codepoints are baked?** ASCII only, Latin-1, or the UI's actual string set? The last cannot be
    wrong for a missing glyph, at the cost of the artefact becoming a function of content. Recommendation:
    Latin-1 plus the UI's symbols, from an explicit list.
12. **Does `LK_FONT_6X8` survive?** Removing it is a public API break in `gyrfalcon`; keeping it costs 576
    bytes of flash and buys callers a migration path. A `gyrfalcon` decision sepia forces.
