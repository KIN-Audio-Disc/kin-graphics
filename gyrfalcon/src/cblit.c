/* cblit.c — paletted blit through a TEXEL paint: bpp bit planes MSB-first,
 * source stride = (w*bpp + 7)/8, `trans_idx` skipped when `trans_on` is set,
 * every other index composites pal[index] source-over. Non-TEXEL draws nil.
 *
 * Also two source blits that are NOT paletted: `c_image` (opaque packed
 * RGB222 bytes in, one `c_plot` per source pixel) and `c_blit_a8` (8-bit
 * coverage in, composited in a paint's colour). RGB222 is the panel's
 * *destination* packing (rgb222.c is its only frame writer) and here it is a
 * *source* format too — the same 6-bit code, read through the same expander
 * (`lk_rgba_from222`), at alpha 255 so source-over is a replace. Coverage is
 * the third source kind and the only one that carries no colour at all: it
 * modulates a paint's alpha, which is what lets a mask (text, SDF, matte)
 * composite BETWEEN other draws. Nothing in this file writes `fb`: the frame
 * writer still owns that plane, and every verb here is one more caller of the
 * one work writer (c_plot), so clip, the round aperture, the dirty-line bits,
 * the dirty bbox and `touched_pixels` behave exactly as they do for a c_rect
 * of the same area. */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

void c_blit(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *bits,
            lk_cpaint p) {
  int entries;
  int64_t src_stride;
  int64_t sx0, sx1, sy0, sy1;
  if (c == 0)
    return;
  c_op_begin(c);
  if (p.kind != LK_CTEXEL || bits == 0 || p.pal == 0)
    return;
  if (p.bpp != 1u && p.bpp != 2u && p.bpp != 4u)
    return;
  if (w <= 0 || h <= 0)
    return;
  entries = 1 << p.bpp;
  /* 64-bit: `w * bpp + 7` leaves `int` for a wide source even though the
   * visible columns below never do. */
  src_stride = ((int64_t)w * (int64_t)p.bpp + 7) / 8;
  /* Source columns/rows that land inside the canvas box, in 64 bits: `x + xx`
   * is signed-overflow UB for an origin near INT_MAX/INT_MIN (`long` is 32-bit
   * on the ILP32 target). Pixels outside the box are rejected by c_plot's
   * first gate before `work` is touched, so reading no source byte for them
   * changes no output — and it keeps `x + xx` / `y + yy` inside `int`. */
  sx0 = x >= 0 ? 0 : -(int64_t)x;
  sy0 = y >= 0 ? 0 : -(int64_t)y;
  sx1 = (int64_t)x + (int64_t)w <= (int64_t)c->w ? (int64_t)w
                                                : (int64_t)c->w - (int64_t)x;
  sy1 = (int64_t)y + (int64_t)h <= (int64_t)c->h ? (int64_t)h
                                                : (int64_t)c->h - (int64_t)y;
  if (sx0 < 0)
    sx0 = 0;
  if (sy0 < 0)
    sy0 = 0;
  if (sx1 > (int64_t)w)
    sx1 = (int64_t)w;
  if (sy1 > (int64_t)h)
    sy1 = (int64_t)h;
  if (sx0 > (int64_t)w)
    sx0 = (int64_t)w;
  if (sy0 > (int64_t)h)
    sy0 = (int64_t)h;
  if (sx1 < sx0)
    sx1 = sx0;
  if (sy1 < sy0)
    sy1 = sy0;
  for (int yy = (int)sy0; yy < (int)sy1; yy++) {
    for (int xx = (int)sx0; xx < (int)sx1; xx++) {
      /* Pixel index for 1/2/4-bpp MSB-first packing. */
      int bitpos = xx * (int)p.bpp;
      int idx;
      uint8_t byte =
          bits[(size_t)yy * (size_t)src_stride + (size_t)(bitpos >> 3)];
      int shift = 8 - (bitpos & 7) - (int)p.bpp;
      idx = ((int)byte >> shift) & (entries - 1);
      if (p.trans_on != 0u && idx == (int)p.trans_idx)
        continue;
      c_plot(c, x + xx, y + yy, p.pal[idx]);
    }
  }
}

/* Opaque true-colour image blit. `src` is `w * h` bytes of packed RGB222
 * (`00rrggbb`, one byte per pixel) walked with `src_stride` bytes per row, so
 * a sub-rectangle of a larger buffer blits without a copy.
 *
 * Two masks matter and only one of them is ours:
 *   - bits 5..0 are the colour code. Bits 7..6 are RESERVED and must be
 *     ignored, exactly as c_quantize_frame_lut treats them; `lk_rgba_from222`
 *     already masks each channel to two bits, and the explicit `& 0x3f` below
 *     says so where the byte is read rather than leaving a reader to prove it
 *     from another file. Bits 7..6 therefore cannot reach `work` at all.
 *   - alpha is not in the byte: this verb is opaque by contract, so every
 *     source pixel composites at alpha 255 and the destination is REPLACED.
 *     The round-panel mask is baked into the bytes by the producer (the
 *     server-side pipeline), not applied here — c_image draws the sub-rect it
 *     is given and lets c_plot's aperture gate reject anything outside the
 *     disc, which is why a producer that bakes the same mask round-trips
 *     byte-exactly through c_quantize_frame.
 *
 * Guards: NULL canvas, NULL src, w <= 0, h <= 0, src_stride < w (a stride
 * narrower than the row it claims cannot address it), and an empty canvas all
 * draw nothing. The 64-bit intersection below is c_blit's, for the same
 * reason: `x + xx` is signed-overflow UB for an origin near INT_MAX on the
 * ILP32 target, so the source pixels that land inside the canvas box are
 * computed in 64 bits and every loop counter is provably inside `int`. */
void c_image(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *src,
             int src_stride) {
  int64_t sx0, sx1, sy0, sy1;
  if (c == 0)
    return;
  c_op_begin(c);
  if (src == 0 || w <= 0 || h <= 0 || src_stride < w)
    return;
  if (c->work == 0 || c->w <= 0 || c->h <= 0)
    return;
  sx0 = x >= 0 ? 0 : -(int64_t)x;
  sy0 = y >= 0 ? 0 : -(int64_t)y;
  sx1 = (int64_t)x + (int64_t)w <= (int64_t)c->w ? (int64_t)w
                                                : (int64_t)c->w - (int64_t)x;
  sy1 = (int64_t)y + (int64_t)h <= (int64_t)c->h ? (int64_t)h
                                                : (int64_t)c->h - (int64_t)y;
  if (sx0 < 0)
    sx0 = 0;
  if (sy0 < 0)
    sy0 = 0;
  if (sx1 > (int64_t)w)
    sx1 = (int64_t)w;
  if (sy1 > (int64_t)h)
    sy1 = (int64_t)h;
  if (sx0 > (int64_t)w)
    sx0 = (int64_t)w;
  if (sy0 > (int64_t)h)
    sy0 = (int64_t)h;
  if (sx1 < sx0)
    sx1 = sx0;
  if (sy1 < sy0)
    sy1 = sy0;
  /* `src_stride` is a positive int (>= w > 0 above); the 64-bit row product
   * is what keeps `yy * src_stride` off the overflow path for a tall image. */
  for (int yy = (int)sy0; yy < (int)sy1; yy++) {
    const uint8_t *row = src + (size_t)yy * (size_t)src_stride;
    for (int xx = (int)sx0; xx < (int)sx1; xx++) {
      /* Opaque: alpha 255 makes the composite a replace. The 6-bit mask is
       * the frame contract's own mask (bits 7..6 reserved). */
      c_plot(c, x + xx, y + yy,
             lk_rgba_from222((uint8_t)(row[xx] & 0x3Fu), 255u));
    }
  }
}

/* 8-bit coverage in a paint colour: the source kind that is not a colour
 * format. `cov` is one byte per pixel (0 = absent, 255 = the paint, fully),
 * `stride` bytes per row so a sub-rect of a wider mask needs no copy.
 *
 * Alpha: `a = (paint.a * cov + 127) / 255` — round-half-up over 255, the
 * engine's one rounding rule (`c_composite`'s source-over channels and the
 * exact quantiser both use `+127` before `/255`). Two consequences the gate
 * pins: cov == 255 leaves the paint's alpha untouched (so an all-255 mask is
 * a byte-identical `c_rect` of the same area), and a semi-transparent paint is
 * modulated rather than overridden. The product peaks at 255*255 + 127, well
 * inside uint32_t, so no widening is needed for the multiply itself.
 *
 * cov == 0 skips the pixel outright — no c_plot call, hence no write, no dirty
 * bit, no bbox union, no touched count. That is the *source-skip* convention
 * (`c_blit`'s `trans_idx`, `c_text`'s unset cells when `opaque == 0`), not
 * LK_CPATTERN's visit-and-composite-transparent-black: a pattern gap is a
 * paint decision about a pixel that IS being drawn, an absent source pixel is
 * not a draw at all. A paint whose alpha is 0 (or whose modulated alpha rounds
 * to 0) still goes through c_plot and so counts as touched without writing,
 * exactly like a c_rect of an alpha-0 paint.
 *
 * Paints resolve per pixel through `c_paint_at` with the DESTINATION
 * coordinates, so a GRADIENT sits where it sits for c_rect and a PATTERN's
 * residue is phase-locked to the panel. TEXEL draws nothing (it owns no colour
 * without a bit source); rejecting it up front is what `rect_fill_raw` does,
 * and it keeps "a verb that cannot paint marks nothing dirty" true.
 *
 * Guards mirror c_image's: NULL canvas, NULL `cov`, w/h <= 0, `stride < w`,
 * empty canvas. The box intersection is 64-bit for the same reason (an origin
 * near INT_MAX must not make `x + xx` signed-overflow UB on the ILP32 target,
 * where `long` is 32-bit as well). */
void c_blit_a8(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *cov,
               int stride, lk_cpaint p) {
  int64_t sx0, sx1, sy0, sy1;
  if (c == 0)
    return;
  c_op_begin(c);
  if (cov == 0 || w <= 0 || h <= 0 || stride < w)
    return;
  if (p.kind == LK_CTEXEL)
    return;
  if (c->work == 0 || c->w <= 0 || c->h <= 0)
    return;
  sx0 = x >= 0 ? 0 : -(int64_t)x;
  sy0 = y >= 0 ? 0 : -(int64_t)y;
  sx1 = (int64_t)x + (int64_t)w <= (int64_t)c->w ? (int64_t)w
                                                : (int64_t)c->w - (int64_t)x;
  sy1 = (int64_t)y + (int64_t)h <= (int64_t)c->h ? (int64_t)h
                                                : (int64_t)c->h - (int64_t)y;
  if (sx0 < 0)
    sx0 = 0;
  if (sy0 < 0)
    sy0 = 0;
  if (sx1 > (int64_t)w)
    sx1 = (int64_t)w;
  if (sy1 > (int64_t)h)
    sy1 = (int64_t)h;
  if (sx0 > (int64_t)w)
    sx0 = (int64_t)w;
  if (sy0 > (int64_t)h)
    sy0 = (int64_t)h;
  if (sx1 < sx0)
    sx1 = sx0;
  if (sy1 < sy0)
    sy1 = sy0;
  /* `stride >= w > 0` is guaranteed above, so the row product cannot wrap;
   * the 64-bit cast keeps it off the overflow path for a tall mask. */
  for (int yy = (int)sy0; yy < (int)sy1; yy++) {
    const uint8_t *row = cov + (size_t)yy * (size_t)stride;
    for (int xx = (int)sx0; xx < (int)sx1; xx++) {
      uint32_t k = row[xx];
      lk_rgba s;
      if (k == 0u)
        continue; /* absent source pixel: not a draw (source-skip rule) */
      s = c_paint_at(p, x + xx, y + yy);
      s.a = (uint8_t)(((uint32_t)s.a * k + 127u) / 255u);
      c_plot(c, x + xx, y + yy, s);
    }
  }
}
