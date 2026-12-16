# The font artefact

> **Status: contract + implementation.** `sepia` is specified here and
> implemented by `sepia/tools/fontbake/` (1.1.0). The metrics table and the raw
> atlas plane are consumed by `leafos`'s sampler (`src/text_raster.c`,
> `docs/GLYPH_RUN.md` §2.5); the PNG and the subset still have no in-tree
> consumer.

This is the interface between the font compiler and everything that draws text.
One artefact set, four consumers:

| consumer | takes | never does |
|---|---|---|
| `leafos` (layout) | the **metrics + kerning table** | parse a font, rasterise |
| web backend (MSDF) | the **atlas.png + descriptor** | parse a font, compute metrics |
| device / wasm sampler | **atlas.rgb + the same metrics table** | decode a PNG, parse a font |
| device backend (hardware VG) | the **subset TTF** | parse metrics at runtime |

The rule that shapes all of it: **sepia is the only place a font file is ever
parsed.** Layout must be byte-identical on both backends, so the numbers it
consumes are compiled, not derived at runtime.

## 1. Input

A TTF (quadratic) or OTF/CFF (cubic) face plus a codepoint set. Both outline
formats flatten to the same atlas, so a face's format is not part of the
contract — only its licence is (§7).

## 2. Outputs

### 2.1 `sepia_metrics.h` — generated C, consumed by layout

All values are **font units** (integers, i16) unless named `_px`. Font units are
the only resolution-independent representation; layout converts with the em size
at draw time, in Q16 fixed point, so the same string lays out identically in
wasm and on device.

```c
/* One entry per baked codepoint, sorted ascending by `codepoint`.
 * 16 bytes, alignment 2, NO padding, NO pointer — and that is an ABI, not a
 * style: every field is a 2-byte-aligned integer, so a consumer that guesses
 * the order still compiles and silently reads a different table. */
typedef struct {
  uint16_t codepoint;   /* Unicode scalar                        */
  int16_t  adv_fu;      /* advance width, font units             */
  int16_t  bear_x_fu;   /* ink left edge from the pen, y-down X  */
  int16_t  bear_y_fu;   /* ink TOP edge, font units DOWN from the
                         * baseline (negative = ascender)         */
  uint8_t  atlas_x;     /* MSDF cell top-left column, baked px   */
  uint8_t  atlas_y;     /* MSDF cell top-left row, baked px      */
  uint8_t  w_px;        /* cell width, baked px                  */
  uint8_t  h_px;        /* cell height, baked px                 */
  uint16_t atlas_index; /* position in the atlas glyph array     */
  uint8_t  flags;       /* bit0 = has ink; 0 = no coverage       */
  uint8_t  reserved;    /* must be 0                             */
} sepia_glyph_t;

typedef struct {
  uint16_t left_cp, right_cp; /* sorted by (left_cp, right_cp) */
  int16_t  kern_fu;           /* SIGNED advance adjustment     */
} sepia_kern_t;

typedef struct {
  const sepia_glyph_t *glyphs;
  const sepia_kern_t  *kerns;
  uint32_t glyph_count;
  uint32_t kern_count;
  int32_t  upm;          /* e.g. 1000 or 2048                  */
  int32_t  ascender_fu;  /* above the baseline, positive       */
  int32_t  descender_fu; /* below the baseline, negative       */
  int32_t  linegap_fu;
  int32_t  pxrange_q8;   /* MSDF distance range, pixels x 256  */
  uint8_t  bake_px;      /* MSDF em size in the atlas, pixels  */
  uint8_t  reserved[3];  /* must be 0                          */
} sepia_font_t;
```

The emitted file `_Static_assert`s those sizes and every offset as literals, so
the file cannot drift from this document, and the consumer asserts the same
numbers in its own mirror (`leafos/include/leafos/lk_text_metrics.h` +
`docs/GLYPH_RUN.md`). Two headers, one layout, no `#include` either way: a
consumer that supplies the types defines `SEPIA_METRICS_NO_TYPES` before
including the generated header, which then emits only its data.

**The cell rect is not optional.** `atlas_index` names a slot in the atlas
descriptor's glyph array; only `atlas_x/atlas_y/w_px/h_px` say where the pixels
are. A packed atlas is not uniform, so a consumer without the origin cannot
sample a glyph at all — that was the defect that added these fields.

`atlas_x/atlas_y` are `u8` because a baked atlas is small (232x232 for the
reference face). **The emitter refuses** — never clamps, never wraps — a cell
whose corner would leave `0..255`, and a cell corner is rounded half up to a
whole pixel (the packer emits half-pixel edges; up to half a baked pixel of
origin offset is accepted, a wrap is not). A wider atlas is a format change.

`bear_y_fu` is **y-down from the baseline**, i.e. the top edge of the ink: an
ascender-height glyph has a NEGATIVE value (`A` is -715 at upm 1000). Nothing
between the compiler and the panel flips Y.

`nkern == 0` is legal (a face with no kern data). Lookup is binary search on the
sorted pair key; a miss means 0.

### 2.2 `atlas.png` + `atlas.json` — consumed by GPU rasterisers

`msdf-atlas-gen -type msdf -size 32 -pxrange 4`. The JSON is the authoritative
descriptor; the PNG is data (8-bit RGB, **no alpha channel**, origin top-left).

```json
{ "atlas": { "type": "msdf", "size": 32, "distanceRange": 4,
             "width": 512, "height": 512, "yOrigin": "top" },
  "metrics": { "emSize": 1, "lineHeight": 1.2, "ascender": 0.75, "descender": -0.25 },
  "glyphs": [ { "unicode": 65, "advance": 0.62,
                "planeBounds": {"left":0.01,"bottom":0,"right":0.61,"top":0.7},
                "atlasBounds": {"left":128,"bottom":200,"right":384,"top":440} } ] }
```

`distanceRange` **must** reach the shader as a constant. The screen-space range is
`distanceRange * scale`, computed from the known scale — never from derivatives.

### 2.2.1 `atlas.rgb` — the same pixels, for consumers with no PNG decoder

`atlas.rgb` is the raw plane: 8-bit RGB, row-major, top-down, **no header**, and
exactly `width * height * 3` bytes (161,472 B for the current 232x232 bake). It
is decoded from the very PNG above, in this program, once — so the web artefact
and the on-device/wasm artefact cannot drift.

Why it exists: neither the device nor the wasm module has zlib or a PNG decoder,
and the renderer must not grow one. The sampler binds these bytes as a pointer
and reads texel `(atlas_x + u, atlas_y + v)` for `u < w_px, v < h_px`.

`manifest.json` records its size, its sha256 and the first 16 bytes as hex (a
cheap anchor a human or a test can eyeball without decoding anything). The PNG
stays: it is the web artefact.

**Budget note, unresolved:** 161,472 B of flash for one face at one size is a
real number, not a rounding error. Nothing here decides it is affordable; that
question needs the flash map (`LEAFOS` budgets) and is out of scope for this
document.

Cell origins are `u8`, so an atlas wider than 255 px has no representation: the
bake refuses rather than wrapping. That is the trade — 16 bytes per glyph, no
padding, no widening — and the refusal is the safety valve that keeps it honest.

### 2.3 `subset.ttf` — consumed by the device's hardware VG engine

The same codepoint set, subsetted, kern table retained. This is a **redistribution
of the font file** and is governed by the face's licence, not by this document.

## 3. Units and rounding

- Metrics are integers in font units. No floats in `sepia_metrics.h`.
- Layout converts to Q16 pixels with a **64-bit intermediate**. The obvious
  formula `fu * (em_px << 16) / upm` **overflows int32** for ordinary glyphs: the
  em dash of the reference face is `adv_fu = 1081`, and at `em_px = 32`,
  `1081 * 32 * 65536 = 2.267e9 > INT32_MAX`. So:

  ```c
  int64_t num = (int64_t)fu * (int64_t)em_px * 65536;
  int32_t px_q16 = (int32_t)(num / (int64_t)upm);   /* truncating toward zero */
  ```

- **Truncation toward zero, never round-half.** Two backends must agree
  bit-for-bit, so the rule is chosen for determinism rather than for symmetry.
- `units_per_em == 0` is rejected at bind (no division by zero), and binding
  refuses rather than clamps when the metrics would be unrepresentable.
- Atlas cell sizes are baked pixels; the shader derives quad size from
  `planeBounds` and the requested scale, so no cell maths happens in layout.
- The CPU sampler converts with the same discipline and no float at all:
  `scale_q16 = (em_px << 16) / bake_px`,
  `screen_px_range_q8 = pxrange_q8 * em_px / bake_px`, and
  `ink_x_q16 = trunc(bear_x_fu * em_px * 65536 / upm)`. `bake_px` and
  `pxrange_q8` are in the face record precisely so the sampler never invents
  them.

## 4. Determinism

Two runs of the compiler on the same input produce byte-identical
`sepia_metrics.h` and `atlas.png`. Glyph order is sorted by codepoint, never by
hash-map iteration. The atlas bin-packing is `msdf-atlas-gen`'s, so its version is
recorded in the descriptor (`"generator"`), and a version change is a rebake, not
a silent drift.

## 5. Gates

| gate | fails when |
|---|---|
| `sepia-metrics-sorted` | any codepoint appears twice or out of order |
| `sepia-kern-sorted` | pair keys are not strictly ascending |
| `sepia-em-sane` | `units_per_em` is 0, or ascent <= descent |
| `sepia-atlas-covers-glyphs` | any `atlas_index` is missing from the descriptor |
| `sepia-pxrange-in-descriptor` | `pxrange` differs between the C header and the JSON |
| `sepia-reproducible` | two compiler runs differ by one byte |
| `sepia-licence-recorded` | the artefact is emitted without a licence id and attribution string |
| `sepia-codepoints-requested` | the emitted glyph set does not equal the requested codepoint set — a silently dropped or substituted glyph is a font-coverage bug discovered at runtime otherwise |

Supplementary gates (implemented, not part of the contract):

| gate | fails when |
|---|---|
| `sepia-header-compiles-c11` | the header does not compile as C11, or a consumer reads 16 B glyph / 6 B kern records with the wrong offsets |
| `sepia-atlas-png-rgb8` | the PNG is not 8-bit RGB with no alpha, or its size disagrees with the descriptor |
| `sepia-atlas-rgb-plane` | `atlas.rgb` is not `w*h*3` bytes, its manifest hash/anchor disagrees, or it differs by one byte from a Pillow decode of `atlas.png` |
| (in `gate_atlas_covers_glyphs`) | a cell origin disagrees with the descriptor's `atlasBounds`, or a cell runs outside the atlas |

## 6. What this artefact is not

- Not a runtime font parser. Nothing here reads a TTF at runtime.
- Not a rasteriser. Coverage, distance fields and glyph bitmaps are produced here;
  pixels are produced by the backend.
- Not scaled at draw time by resampling. MSDF is sampled analytically; the device
  evaluates real curves. Neither upscales a bitmap.

## 7. Licence

Every artefact records `licence_id` and `attribution` strings. A face whose
licence does not permit embedded redistribution cannot produce `subset.ttf` and
must be refused at bake time rather than discovered at ship time.
