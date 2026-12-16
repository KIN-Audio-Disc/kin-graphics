# Sepia runtime — the shipped MSDF sampler

`0.1.0` is the first implementation version. There was no previous runtime to
break, so a fresh `0.1.0` is a new API, not a bump of the baker's version. The
authority is `include/sepia/sepia_version.h`; CMake reads it into
`project(sepia VERSION ...)` and `KIN-AGENTS/tools/verify-versions.mjs` derives
its registry row from the same header.

## The boundary

Sepia owns:

- the metric ABI (`sepia_glyph_t` 16 B, `sepia_kern_t` 6 B, `sepia_font_t`
  offsets), the 14 B run and 12 B shadow records;
- slot lookup by `atlas_index` and refusal of an atlas that cannot address
  every cell the face names (or is smaller than one baked em);
- the integer box/rotation/sample math, coverage row production, and the
  glyph, one-tap shadow and bounded text-outline band passes.

Sepia takes caller-owned values only: an RGB888 atlas pointer, a row buffer, a
panel extent, a Q16 BAM16 sine/cosine callback and a coverage-row sink. It does
not know leafOS core state, palettes, canvas/compositing, KDP bytes, file I/O,
allocation, floats or libm. `sepia-library-purity` inspects the linked archive;
`-Werror=float-conversion` and `-ffreestanding` make the same claim at compile
time.

The consumer keeps: layout (`leafos/src/text.c`), token/colour resolution, the
`coverage_blit` sink, shadow paint alpha, atlas/metrics binding state and the
wire intent. There is no second sampler or metric struct in the consumer:
`lk_text_metrics.h` forwards to `sepia_metrics.h`, and leafOS's run/shadow
types are aliases of Sepia's.

## API

```c
int  sepia_atlas_validate(const sepia_font_t *, const uint8_t *rgb, int w, int h);
const sepia_glyph_t *sepia_glyph_by_slot(const sepia_font_t *, uint16_t slot);
int  sepia_draw_run(const sepia_ctx_t *, const sepia_font_t *, const sepia_run_t *,
                    const sepia_shadow_t *, uint8_t *row,
                    sepia_row_fn emit, void *user);
int  sepia_draw_run_stroked(const sepia_ctx_t *, const sepia_font_t *,
                            const sepia_run_t *, const sepia_shadow_t *,
                            uint8_t stroke_weight_px, uint8_t *row,
                            sepia_row_fn emit, void *user);
```

`sepia_draw_run` returns `SEPIA_DREW_SHADOW`/`SEPIA_DREW_GLYPH` bits. It emits
shadow rows first (`SEPIA_PASS_SHADOW`), then glyph rows
(`SEPIA_PASS_GLYPH`); the sink sees the row's x/y/width and chooses its own
paint. `NULL` rgb is an unbind verb for validation; `NULL` face with a non-NULL
image is valid raw sampling. Unknown slots, no-ink flags, a zero scale, a cell
outside the atlas and a box outside the panel are refusals that emit nothing.

`sepia_draw_run_stroked` adds ONE bounded band from the SAME field. The width
is a TOTAL screen width in whole pixels, centred on d=0; `SEPIA_PASS_STROKE`
rows precede the glyph so the fill covers the band's inner half, and the sink
selects the separate text-stroke ink. It is the same bilinear/median sample,
the same optical bias and the same Q16 row walk; only the distance-to-coverage
rule changes: `dist_q8 = d * ramp_q8 / 128`, then
`cov = clamp(128 + w*128 - |dist_q8|, 0, 255)`. Coverage is 128 at each
requested edge, solid more than half a pixel inside it, and empty half a pixel
outside — a one-pixel ramp on either side. Weight 0 is an exact identity
(`sepia_draw_run` is that call), and a weight over `SEPIA_STROKE_WEIGHT_MAX` is
a named refusal before any row: no clipped imitation of a wider stroke.

## Integer contract (unchanged from GLYPH_RUN §2.5)

- `scale_q16 = (em_px << 16) / bake_px`; pen
  `(x << 16) + (frac_x << 8)`, so the Q8 sub-pixel fraction reaches the
  sampler instead of being rounded at the run boundary.
- Ink box from bearings; four corners rotated about the pen with the supplied
  BAM16 sincos; AABB floored/ceiled to pixels, grown by 1 px (plus shadow
  slack), clipped to the panel. Angle 0 is the exact identity
  (`sin=0, cos=65536`) — the table's `cos(0)` would move an upright line.
- Per pixel-centre, inverse rotate, reject outside the cell, map to texels;
  bilinear weights sum to 256, `median3` keeps MSDF corners sharp, then
  `d = median - 128 + bias + grow`,
  `cov = clamp(128 + d * ramp_q8 / 256, 0, 255)`.
- Optical weight is `(bake-em)*8192/bake`, clamped to 4096 Q8, exactly zero at
  `em >= bake`; `SEPIA_RUN_NO_OPTICAL` disables it.
- Shadow offset, grow and blur share that one sampler: pen shift in panel
  space, threshold shift in distance units, ramp divided by `(256+blur_q8)`.
  All-zero fields are exact identities, so zero shadow is byte-identical to no
  shadow pass.

## Proof

`ctest --preset host-debug` runs ten rows: ABI layout (including a
fontbake-shaped generated header compiled beside the canonical types), glyph
lookup refusal, atlas extent refusal, exact coverage for a synthetic face,
quarter-turn rotation, Q8 sub-pixel phase, zero-field shadow equivalence,
the bounded stroke band (derived from the atlas bytes, with the weight-0 and
over-cap refusals), deterministic frame bytes with a pinned FNV-1a, and the
link-level purity check. The consumer's own gate
(`leafos/scripts/gate.sh --clean-first`) then proves those bytes still reach
the same work buffer and wire ops.
