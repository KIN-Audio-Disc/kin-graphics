/* ccanvas.c — the colour canvas: state, the single work writer, raw pixel
 * access, cost record.
 *
 * Every draw entry point composites integer source in the canvas' blend mode
 * (gyrfalcon_color.h "Compositing mode": source-over by default) into the
 * RGB888 working buffer (rgb222.c's c_quantize_frame is the ONLY writer of the
 * RGB222 `fb`). Per-pixel gate: canvas-box clip, pushed clip rect, round
 * aperture, then composite + dirty-line bit + dirty-rect union + touched_pixels.
 * This module owns both writers:
 *
 *   c_plot       one pixel (lines, rings, text, blits, the CD face)
 *   c_fill_span  one accepted row/column span, gated ONCE per row
 *
 * Both apply the identical predicate and bookkeeping, so a row-specialised
 * fill moves no byte of output and no reported counter: the dirty-line bits
 * and the bbox union are order-independent, and the accepted-pixel count is
 * additive. `gfx_aperture_halfspan` turns the round aperture into one exact
 * interval per row/column (the same floor(sqrt(R^2-d^2)) the predicate uses).
 * Line-only flushing (O13b region addressing is OPEN): only `dirty_lines`
 * feeds the cost model; c_dirty_lines/c_dirty_rect expose it to a partial
 * flusher. Integer only, allocation free, deterministic (D2/D3/D5). */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* The shared clip test trusts GFX_CLIP_MAX; this canvas' stack must match it
 * or an over-deep push would index past the array. */
_Static_assert(LK_COLOR_CLIP_MAX == GFX_CLIP_MAX,
               "clip stack capacity must match GFX_CLIP_MAX");

int lk_color_visible(int x, int y) {
  long dx = (long)x - (long)LK_COLOR_CX;
  long dy = (long)y - (long)LK_COLOR_CY;
  return dx * dx + dy * dy <= (long)LK_COLOR_R2;
}

/* floor(sqrt(R^2 - d^2)) for d = -R..R (index d + R). Generated from the
 * predicate above; tests/test_color.c re-derives every entry arithmetically,
 * so this table cannot drift from lk_color_visible(). Entry at |d| = R is 0,
 * which is exactly the aperture edge (dx = 0 only). */
const uint8_t gfx_aperture_halfspan[2 * LK_COLOR_R + 1] = {
    0,  15, 21, 26, 30, 34, 37, 40, 43, 45, 47, 50, 52, 54, 56, 58,
    59, 61, 63, 64, 66, 67, 69, 70, 72, 73, 74, 75, 77, 78, 79, 80,
    81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 92, 93, 94, 95,
    96, 96, 97, 98, 98, 99, 100, 100, 101, 102, 102, 103, 103, 104, 105, 105,
    106, 106, 107, 107, 108, 108, 109, 109, 109, 110, 110, 111, 111, 112, 112, 112,
    113, 113, 113, 114, 114, 114, 115, 115, 115, 115, 116, 116, 116, 116, 117, 117,
    117, 117, 117, 118, 118, 118, 118, 118, 118, 119, 119, 119, 119, 119, 119, 119,
    119, 119, 119, 119, 119, 119, 119, 119, 120, 119, 119, 119, 119, 119, 119, 119,
    119, 119, 119, 119, 119, 119, 119, 119, 118, 118, 118, 118, 118, 118, 117, 117,
    117, 117, 117, 116, 116, 116, 116, 115, 115, 115, 115, 114, 114, 114, 113, 113,
    113, 112, 112, 112, 111, 111, 110, 110, 109, 109, 109, 108, 108, 107, 107, 106,
    106, 105, 105, 104, 103, 103, 102, 102, 101, 100, 100, 99, 98, 98, 97, 96,
    96, 95, 94, 93, 92, 92, 91, 90, 89, 88, 87, 86, 85, 84, 83, 82,
    81, 80, 79, 78, 77, 75, 74, 73, 72, 70, 69, 67, 66, 64, 63, 61,
    59, 58, 56, 54, 52, 50, 47, 45, 43, 40, 37, 34, 30, 26, 21, 15,
    0,
};

_Static_assert(sizeof(gfx_aperture_halfspan) == 2 * LK_COLOR_R + 1,
               "one half-span per aperture row offset");

void c_op_begin(lk_ccanvas *c) { c->gfx_ops++; }

/* ---- The blend maths (gyrfalcon_color.h "Compositing mode") -------------
 *
 * One integer function per separable blend, sRGB and NON-PREMULTIPLIED (W3C
 * Compositing and Blending 9.1). Blending happens in sRGB, never linearised:
 * the design language was authored against browser behaviour and a linear
 * MULTIPLY/SCREEN disagrees with that reference on most pairs.
 *
 * Rounding is the engine's one rule: +127 before every division by 255, so
 * 255*255 lands on 255 and not 254. The two mode-specific divisors (dodge,
 * burn) add half their own divisor, which is the same round-half-up. No
 * table, no allocation, no float, no libm (D2/D5). */

/* (a * b + 127) / 255 — and MULTIPLY itself. */
static uint32_t c_mul255(uint32_t a, uint32_t b) {
  return (a * b + 127u) / 255u;
}

static uint32_t c_blend_multiply(uint32_t cb, uint32_t cs) {
  return c_mul255(cb, cs);
}

/* 1 - (1-Cb)*(1-Cs), in 0..255 units: an opaque source leaves 255, a black
 * source leaves the backdrop, which is the identity SCREEN is defined by. */
static uint32_t c_blend_screen(uint32_t cb, uint32_t cs) {
  return 255u - c_mul255(255u - cb, 255u - cs);
}

/* HARD_LIGHT: MULTIPLY against a doubled source below the midpoint, SCREEN
 * against a doubled-minus-one source above it. OVERLAY is this with the
 * arguments swapped (c_blend_ch below), which is the whole difference. */
static uint32_t c_blend_hard(uint32_t cb, uint32_t cs) {
  if (cs <= 127u)
    return c_blend_multiply(cb, 2u * cs);
  return c_blend_screen(cb, 2u * cs - 255u);
}

/* floor(sqrt(v)) by the classic bit-subtract walk; v <= 65025 (255*255), so
 * the answer is <= 255. Called only by soft-light's D(Cb) high branch: the
 * reason this engine has no libm (D2) is also why the root is spelled out. */
static uint32_t c_isqrt(uint32_t v) {
  uint32_t res = 0u;
  uint32_t bit = 1u << 14; /* 16384^2 > 65025: the top bit that can fit */
  while (bit != 0u) {
    if (v >= res + bit) {
      v -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return res;
}

/* D(Cb) for SOFT_LIGHT, in 0..255 units: sqrt(Cb) above the 0.25 breakpoint,
 * and the W3C cubic ((16*Cb - 12)*Cb + 4)*Cb below it. The two meet at
 * Cb = 63.75 (0.25), so the piecewise curve has no step: the cubic's
 * numerator over 255^3 is (16v-3060)*v*v + 260100*v, and dividing that by
 * 65025 (= 255^3/255) lands it in 0..255 units like the root branch. The
 * numerator peaks near 8.2e6, so int32_t is exact here. */
static uint32_t c_blend_soft_d(uint32_t cb) {
  if (cb <= 63u) {
    int32_t v = (int32_t)cb;
    int32_t num = ((16 * v - 3060) * v + 260100) * v;
    return (uint32_t)(num / 65025);
  }
  /* ROUND, not floor. c_isqrt is a floor; rounding to nearest is floor(sqrt+0.5),
   * and (r+0.5)^2 = r^2 + r + 0.25, so one comparison settles it. Flooring here
   * made soft-light systematically one unit dark in its upper branch. */
  {
    uint32_t v = 255u * cb;
    uint32_t r = c_isqrt(v);
    if (v > r * r + r)
      r += 1u;
    return r;
  }
}

/* Round-half-away-from-zero division by 255, for the one blend difference
 * that can be negative (soft-light's D(Cb) - Cb is >= 0 in practice, but the
 * rounding must not depend on that). */
static int32_t c_round255(int32_t num) {
  if (num >= 0)
    return (num + 127) / 255;
  return -((-num + 127) / 255);
}

static int32_t c_clamp255(int32_t v) {
  if (v < 0)
    return 0;
  if (v > 255)
    return 255;
  return v;
}

/* One separable blend channel: B(Cb, Cs) for `mode`, both channels 0..255.
 * The composite that consumes it is in c_composite — a blend function never
 * writes a pixel by itself, which is what keeps "compositing is one place"
 * true. SRC_OVER, COPY, DESTINATION_OUT and LIGHTER are compositing operators
 * with their own closed form and are handled there; the default returns the
 * backdrop (a no-op) so an unclassified value can never masquerade as
 * source-over, and c_blend_mode never stores such a value anyway. */
static uint32_t c_blend_ch(int mode, uint32_t cb, uint32_t cs) {
  switch (mode) {
  case LK_BLEND_MULTIPLY:
    return c_blend_multiply(cb, cs);
  case LK_BLEND_SCREEN:
    return c_blend_screen(cb, cs);
  case LK_BLEND_DARKEN:
    return cb < cs ? cb : cs;
  case LK_BLEND_LIGHTEN:
    return cb > cs ? cb : cs;
  case LK_BLEND_DIFFERENCE:
    return cb > cs ? cb - cs : cs - cb;
  case LK_BLEND_EXCLUSION:
    /* Cb + Cs - 2*Cb*Cs/255, ROUNDED ONCE. Rounding the product first and then
     * doubling it (2 * c_mul255(cb,cs)) is a different number — rounding twice
     * costs up to one unit at the extremes, which is exactly where a blend is
     * most visible. The product is taken to 2*cb*cs in 32 bits (max 130,050) so
     * the /255 happens once, at the end. */
    return (uint32_t)c_clamp255((int32_t)cb + (int32_t)cs -
                                (int32_t)((2u * (uint32_t)cb * (uint32_t)cs + 127u) / 255u));
  case LK_BLEND_HARD_LIGHT:
    return c_blend_hard(cb, cs);
  case LK_BLEND_OVERLAY:
    /* OVERLAY is HARD_LIGHT with the operands swapped: the backdrop decides
     * the branch, not the source. */
    return c_blend_hard(cs, cb);
  case LK_BLEND_COLOR_DODGE: {
    uint32_t den, v;
    if (cb == 0u)
      return 0u;
    if (cs == 255u)
      return 255u;
    den = 255u - cs;
    v = (255u * cb + den / 2u) / den;
    return v > 255u ? 255u : v;
  }
  case LK_BLEND_COLOR_BURN: {
    uint32_t v;
    if (cb == 255u)
      return 255u;
    if (cs == 0u)
      return 0u;
    v = (255u * (255u - cb) + cs / 2u) / cs;
    if (v > 255u)
      v = 255u;
    return 255u - v;
  }
  case LK_BLEND_SOFT_LIGHT:
    if (cs <= 127u) {
      /* Cb - (1 - 2*Cs)*Cb*(1 - Cb) */
      uint32_t t = c_mul255(255u - 2u * cs, cb);
      uint32_t out = c_mul255(t, 255u - cb);
      return cb > out ? cb - out : 0u;
    }
    /* Cb + (2*Cs - 1)*(D(Cb) - Cb) */
    {
      int32_t delta = (int32_t)(2u * cs - 255u) *
                      ((int32_t)c_blend_soft_d(cb) - (int32_t)cb);
      return (uint32_t)c_clamp255((int32_t)cb + c_round255(delta));
    }
  default:
    return cb;
  }
}

/* Composite source `s` onto a working pixel in `mode` (LK_BLEND_*).
 *
 * THE compositing step: every accepted pixel of every verb arrives here, and
 * the mode is a parameter rather than a second code path, because a second
 * path is how a mirror and a panel start disagreeing. The working buffer has
 * no alpha plane, so the backdrop is OPAQUE (ab == 255); with that, W3C
 * compositing collapses to
 *
 *   blend mode       Co = (as*B(Cb,Cs) + (255-as)*Cb + 127)/255
 *   source-over      B = Cs (kept as its own fast path below: it is the
 *                    default and the hot path, byte for byte unchanged)
 *   copy             Co = Cs,                     ao = as
 *   destination-out  Co = ((255-as)*Cb + 127)/255, ao = ab*(1-as)
 *   lighter          Co = min(255, (as*Cs + 127)/255 + Cb)
 *
 * ao is never stored. That is exact for every mode that keeps the backdrop's
 * opacity, and for COPY at as < 255 it means the alpha is lost (see
 * gyrfalcon_color.h "Compositing mode"), which is why DESTINATION_OUT — not
 * copy at a low alpha — is the erase. */
static void c_composite(uint8_t *work, lk_rgba s, int mode) {
  uint32_t sa = s.a;
  int ch;

  if (mode == LK_BLEND_SRC_OVER) {
    if (sa == 0u)
      return;
    if (sa >= 255u) {
      work[0] = s.r;
      work[1] = s.g;
      work[2] = s.b;
      return;
    }
    {
      uint32_t inv = 255u - sa;
      work[0] = (uint8_t)(((uint32_t)s.r * sa + (uint32_t)work[0] * inv + 127u) /
                          255u);
      work[1] = (uint8_t)(((uint32_t)s.g * sa + (uint32_t)work[1] * inv + 127u) /
                          255u);
      work[2] = (uint8_t)(((uint32_t)s.b * sa + (uint32_t)work[2] * inv + 127u) /
                          255u);
    }
    return;
  }

  if (mode == LK_BLEND_COPY) {
    /* Co = Cs, ao = as: the backdrop takes no part, at any alpha. But at as = 0
     * the operator's own alpha rule says nothing is drawn — storing the source RGB
     * here made a fully transparent copy make a pixel visible. */
    if (s.a == 0u)
      return;
    work[0] = s.r;
    work[1] = s.g;
    work[2] = s.b;
    return;
  }

  if (mode == LK_BLEND_DESTINATION_OUT) {
    /* Co = (1-as)*Cb: keeps the backdrop where the source is transparent and
     * erases it where the source is opaque (alpha 255 lands on black, the
     * erased pixel in a buffer with no alpha). */
    if (sa == 0u)
      return;
    for (ch = 0; ch < 3; ch++) {
      work[ch] = (uint8_t)(((255u - sa) * (uint32_t)work[ch] + 127u) / 255u);
    }
    return;
  }

  if (mode == LK_BLEND_LIGHTER) {
    /* Additive (p5 ADD): Co = min(1, as*Cs + ab*Cb), ab == 1. */
    if (sa == 0u)
      return;
    for (ch = 0; ch < 3; ch++) {
      uint32_t cs = (ch == 0) ? (uint32_t)s.r
                              : ((ch == 1) ? (uint32_t)s.g : (uint32_t)s.b);
      work[ch] =
          (uint8_t)c_clamp255((int32_t)c_mul255(sa, cs) + (int32_t)work[ch]);
    }
    return;
  }

  /* A separable blend. Alpha 0 leaves the backdrop exactly (Co = ab*Cb), so
   * the whole pixel is a no-op — but it was still accepted and counted. */
  if (sa == 0u)
    return;
  for (ch = 0; ch < 3; ch++) {
    uint32_t cs =
        (ch == 0) ? (uint32_t)s.r : ((ch == 1) ? (uint32_t)s.g : (uint32_t)s.b);
    uint32_t cb = (uint32_t)work[ch];
    uint32_t b = c_blend_ch(mode, cb, cs);
    work[ch] = (uint8_t)((sa * b + (255u - sa) * cb + 127u) / 255u);
  }
}

/* Set the gate-line bit for `y`, counting a line the first time it is set.
 * Was hand-inlined in both c_plot and c_clear; one definition now. */
static void c_dirty_mark(lk_ccanvas *c, int y) {
  if (y < LK_COLOR_DIRTY_WORDS * 32) {
    uint32_t bit = 1u << ((unsigned)y & 31u);
    uint32_t *word = &c->dirty_lines[(unsigned)y >> 5];
    if ((*word & bit) == 0u) {
      *word |= bit;
      c->dirty_line_count++;
    }
  }
}

/* Union (x, y) into the dirty bbox; an empty rect (w == 0) becomes the
 * single-pixel seed. */
static void c_dirty_union(lk_ccanvas *c, int x, int y) {
  if (c->dirty_rect.w == 0) {
    c->dirty_rect.x = x;
    c->dirty_rect.y = y;
    c->dirty_rect.w = 1;
    c->dirty_rect.h = 1;
    return;
  }
  {
    int x0 = c->dirty_rect.x;
    int y0 = c->dirty_rect.y;
    int x1 = x0 + c->dirty_rect.w;
    int y1 = y0 + c->dirty_rect.h;
    if (x < x0)
      x0 = x;
    if (y < y0)
      y0 = y;
    if (x + 1 > x1)
      x1 = x + 1;
    if (y + 1 > y1)
      y1 = y + 1;
    c->dirty_rect.x = x0;
    c->dirty_rect.y = y0;
    c->dirty_rect.w = x1 - x0;
    c->dirty_rect.h = y1 - y0;
  }
}

/* The single work writer (mirrors gfx_plot's bookkeeping): clip, aperture,
 * composite, dirty-line bit, dirty-rect union, touched_pixels. */
void c_plot(lk_ccanvas *c, int x, int y, lk_rgba s) {
  if (!gfxi_clip_test_inline(x, y, c->w, c->h, c->clip, c->clip_depth))
    return;
  if (!lk_color_visible(x, y))
    return;

  c_composite(c_px(c, x, y), s, c->blend);
  c_dirty_mark(c, y);
  c_dirty_union(c, x, y);
  c->touched_pixels++;
}

/* The row/column writer. `x0..x1` (or `y0..y1`, half-open) is the caller's
 * geometric span in `int64_t`, intersected here with the canvas box, the pushed
 * clip and the round aperture — the exact predicate c_plot evaluates per
 * pixel, now evaluated once. Everything after that is the same bookkeeping,
 * applied to the accepted run as a whole: the dirty-line bit, the bbox union
 * (the bbox of a run is the union of its two endpoints) and the
 * accepted-pixel count. `overwrite` is c_clear's no-alpha store; otherwise
 * the canvas' blend mode applies (source-over unless c_blend_mode set
 * something else), where alpha 0 counts as touched without writing, exactly
 * like c_plot. */
static void c_span_fill(lk_ccanvas *c, int y, int64_t x0, int64_t x1, lk_rgba s,
                        int overwrite) {
  int64_t lo, hi, dy, dxm;
  uint32_t a;
  uint8_t *px;
  if (y < 0 || y >= c->h)
    return;
  lo = x0 < 0 ? 0 : x0;
  hi = x1 > (int64_t)c->w ? (int64_t)c->w : x1;
  if (c->clip_depth > 0) {
    int idx = c->clip_depth > LK_COLOR_CLIP_MAX ? LK_COLOR_CLIP_MAX - 1
                                                : c->clip_depth - 1;
    const lk_rect *r = &c->clip[idx];
    if (y < r->y || (int64_t)y >= (int64_t)r->y + (int64_t)r->h)
      return;
    if (lo < (int64_t)r->x)
      lo = (int64_t)r->x;
    if (hi > (int64_t)r->x + (int64_t)r->w)
      hi = (int64_t)r->x + (int64_t)r->w;
  }
  if (lo >= hi)
    return;
  dy = (int64_t)y - (int64_t)LK_COLOR_CY;
  if (dy < -(int64_t)LK_COLOR_R || dy > (int64_t)LK_COLOR_R)
    return;
  dxm = (int64_t)gfx_aperture_halfspan[dy + LK_COLOR_R];
  if (lo < (int64_t)LK_COLOR_CX - dxm)
    lo = (int64_t)LK_COLOR_CX - dxm;
  if (hi > (int64_t)LK_COLOR_CX + dxm + 1)
    hi = (int64_t)LK_COLOR_CX + dxm + 1;
  if (lo >= hi)
    return;

  c_dirty_mark(c, y);
  c_dirty_union(c, (int)lo, y);
  c_dirty_union(c, (int)(hi - 1), y);
  c->touched_pixels += (int)(hi - lo);

  a = s.a;
  if (!overwrite && c->blend != LK_BLEND_SRC_OVER) {
    /* A mode is state, so the "opaque source is a store" shortcut is not
     * available: MULTIPLY by white is not a store, COPY replaces at any
     * alpha and DESTINATION_OUT erases. One composite per accepted pixel,
     * through the same function c_plot uses. */
    px = c_px(c, (int)lo, y);
    for (int x = (int)lo; x < (int)hi; x++) {
      c_composite(px, s, c->blend);
      px += 3;
    }
    return;
  }
  if (!overwrite && a == 0u)
    return;
  px = c_px(c, (int)lo, y);
  if (overwrite || a >= 255u) {
    for (int x = (int)lo; x < (int)hi; x++) {
      px[0] = s.r;
      px[1] = s.g;
      px[2] = s.b;
      px += 3;
    }
  } else {
    for (int x = (int)lo; x < (int)hi; x++) {
      c_composite(px, s, LK_BLEND_SRC_OVER);
      px += 3;
    }
  }
}

void c_fill_span(lk_ccanvas *c, int y, int64_t x0, int64_t x1, lk_rgba s) {
  c_span_fill(c, y, x0, x1, s, 0);
}

/* The vertical twin, for a paint that is constant per column (an axis-0
 * gradient). Same half-open gate and bookkeeping; the dirty-line bits are
 * marked per accepted row, which is the same set the per-pixel plot would
 * mark. */
void c_fill_col(lk_ccanvas *c, int x, int64_t y0, int64_t y1, lk_rgba s) {
  int64_t lo, hi, dx, dym;
  uint32_t a;
  uint8_t *px;
  if (x < 0 || x >= c->w)
    return;
  lo = y0 < 0 ? 0 : y0;
  hi = y1 > (int64_t)c->h ? (int64_t)c->h : y1;
  if (c->clip_depth > 0) {
    int idx = c->clip_depth > LK_COLOR_CLIP_MAX ? LK_COLOR_CLIP_MAX - 1
                                                : c->clip_depth - 1;
    const lk_rect *r = &c->clip[idx];
    if (x < r->x || x >= r->x + r->w)
      return;
    if (lo < (int64_t)r->y)
      lo = (int64_t)r->y;
    if (hi > (int64_t)r->y + (int64_t)r->h)
      hi = (int64_t)r->y + (int64_t)r->h;
  }
  if (lo >= hi)
    return;
  dx = (int64_t)x - (int64_t)LK_COLOR_CX;
  if (dx < -(int64_t)LK_COLOR_R || dx > (int64_t)LK_COLOR_R)
    return;
  dym = (int64_t)gfx_aperture_halfspan[dx + LK_COLOR_R];
  if (lo < (int64_t)LK_COLOR_CY - dym)
    lo = (int64_t)LK_COLOR_CY - dym;
  if (hi > (int64_t)LK_COLOR_CY + dym + 1)
    hi = (int64_t)LK_COLOR_CY + dym + 1;
  if (lo >= hi)
    return;

  for (int y = (int)lo; y < (int)hi; y++)
    c_dirty_mark(c, y);
  c_dirty_union(c, x, (int)lo);
  c_dirty_union(c, x, (int)(hi - 1));
  c->touched_pixels += (int)(hi - lo);

  a = s.a;
  if (c->blend != LK_BLEND_SRC_OVER) {
    /* The column twin of c_span_fill's mode branch: a mode is state, so no
     * "opaque source is a store" shortcut applies. */
    px = c_px(c, x, (int)lo);
    for (int y = (int)lo; y < (int)hi; y++) {
      c_composite(px, s, c->blend);
      px += (size_t)c->stride * 3u;
    }
    return;
  }
  if (a == 0u)
    return;
  px = c_px(c, x, (int)lo);
  if (a >= 255u) {
    for (int y = (int)lo; y < (int)hi; y++) {
      px[0] = s.r;
      px[1] = s.g;
      px[2] = s.b;
      px += (size_t)c->stride * 3u;
    }
  } else {
    for (int y = (int)lo; y < (int)hi; y++) {
      c_composite(px, s, LK_BLEND_SRC_OVER);
      px += (size_t)c->stride * 3u;
    }
  }
}

/* Raw pixel write: the caller hands over a colour, not a paint, so this takes
 * `c_plot` directly — clip, round aperture, the canvas' blend mode and the
 * dirty record apply exactly as for a rect. Alpha 0 accepts the pixel and
 * writes nothing (except in COPY, which replaces at any alpha). */
void c_point(lk_ccanvas *c, int x, int y, lk_rgba s) {
  if (c == 0)
    return;
  c_op_begin(c);
  c_plot(c, x, y, s);
}

/* Raw pixel read, straight out of the working buffer (never `fb`: that is the
 * quantised derivative and only c_quantize_frame writes it). An in-box pixel
 * always reports alpha 255 — the working buffer has no alpha plane, so "not
 * composited yet" is not observable here; both an untouched pixel and a solid
 * one read alpha 255, differing only in RGB. An out-of-box read is transparent
 * black, which keeps callers free of bounds checks. */
lk_rgba c_get(const lk_ccanvas *c, int x, int y) {
  lk_rgba o;
  const uint8_t *px;
  if (c == 0 || c->work == 0 || x < 0 || y < 0 || x >= c->w || y >= c->h) {
    o.r = 0;
    o.g = 0;
    o.b = 0;
    o.a = 0;
    return o;
  }
  px = c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
  o.r = px[0];
  o.g = px[1];
  o.b = px[2];
  o.a = 255;
  return o;
}

/* The ONE authority on which LK_BLEND_* values this build composites. Shared
 * by c_blend_mode (which refuses on it) and by the op executor (which skips a
 * wire mode on it with a named reason), so "the engine has this mode" cannot
 * mean two different things in two translation units.
 *
 * LK_BLEND_SRC and LK_BLEND_SRC_IN are wire values with no implementation:
 * both are Porter-Duff operators that read a destination alpha this buffer
 * does not store, so a build that "implemented" them would be inventing a
 * result. Unknown values are refused by the default. */
int lk_blend_mode_supported(int mode) {
  switch (mode) {
  case LK_BLEND_SRC_OVER:
  case LK_BLEND_MULTIPLY:
  case LK_BLEND_SCREEN:
  case LK_BLEND_DARKEN:
  case LK_BLEND_LIGHTEN:
  case LK_BLEND_DIFFERENCE:
  case LK_BLEND_EXCLUSION:
  case LK_BLEND_HARD_LIGHT:
  case LK_BLEND_OVERLAY:
  case LK_BLEND_COLOR_DODGE:
  case LK_BLEND_COLOR_BURN:
  case LK_BLEND_SOFT_LIGHT:
  case LK_BLEND_LIGHTER:
  case LK_BLEND_COPY:
  case LK_BLEND_DESTINATION_OUT:
    return 1;
  case LK_BLEND_SRC:
  case LK_BLEND_SRC_IN:
  default:
    return 0;
  }
}

/* Canvas state, not a draw: no pixel is written and gfx_ops does not move,
 * which is exactly c_clip_push's shape. A refused mode leaves the canvas on
 * the mode it had — the alternative (falling back to source-over) would let a
 * caller believe it drew a blend it never got. */
void c_blend_mode(lk_ccanvas *c, int mode) {
  if (c == 0)
    return;
  if (!lk_blend_mode_supported(mode))
    return;
  c->blend = mode;
}

void c_init(lk_ccanvas *c, uint8_t *work, uint8_t *fb, int w, int h) {
  if (c == 0)
    return;
  if (w < 0)
    w = 0;
  if (h < 0)
    h = 0;
  if (h > LK_COLOR_DIRTY_WORDS * 32)
    h = LK_COLOR_DIRTY_WORDS * 32;
  c->w = w;
  c->h = h;
  c->stride = w;
  c->work = work;
  c->fb = fb;
  for (int i = 0; i < LK_COLOR_DIRTY_WORDS; i++)
    c->dirty_lines[i] = 0u;
  c->dirty_line_count = 0;
  c->dirty_rect.x = 0;
  c->dirty_rect.y = 0;
  c->dirty_rect.w = 0;
  c->dirty_rect.h = 0;
  c->clip_depth = 0;
  c->shadow.enable = 0U;
  c->shadow.colour = 0U;
  c->shadow.opacity = 0U;
  c->shadow.reserved = 0U;
  c->shadow.angle_bam16 = 0U;
  c->shadow.distance_q8 = 0;
  c->shadow.blur_q8 = 0U;
  c->shadow.grow_q8 = 0;
  c->blend = LK_BLEND_SRC_OVER;
  /* v6 style defaults (ops/ops.json `style`): mask 0x01 = FILL ON, STROKE
   * OFF, TEXT_STROKE OFF; all three inks black with alpha 255; weights 0;
   * cap BUTT, join MITER; and the ONE canvas blend SRC_OVER. The caller's
   * canvas may be zeroed, so every field is written here rather than relying
   * on static zero. These defaults preserve today's pixels byte for byte. */
  c->pen.mask = LK_STYLE_FILL_ON;
  c->pen.fill_r = 0U;
  c->pen.fill_g = 0U;
  c->pen.fill_b = 0U;
  c->pen.fill_a = 255U;
  c->pen.stroke_r = 0U;
  c->pen.stroke_g = 0U;
  c->pen.stroke_b = 0U;
  c->pen.stroke_a = 255U;
  c->pen.text_r = 0U;
  c->pen.text_g = 0U;
  c->pen.text_b = 0U;
  c->pen.text_a = 255U;
  c->pen.stroke_weight = 0U;
  c->pen.text_stroke_weight = 0U;
  c->pen.stroke_cap = (uint8_t)LK_CAP_BUTT;
  c->pen.stroke_join = (uint8_t)LK_JOIN_MITER;
  c->blend = LK_BLEND_SRC_OVER;
  /* The transform starts at the IDENTITY, and that is what makes a frame that
   * never pushes a matrix byte-identical to a frame drawn before the stage
   * existed: the mapping is exact at the identity (gyrfalcon.h). */
  c->xform = lk_xform_identity;
  c->state_depth = 0;
  c->gfx_ops = 0;
  c->touched_pixels = 0;
}

void c_clear(lk_ccanvas *c, lk_rgba col) {
  if (c == 0)
    return;
  c_op_begin(c);
  /* Opaque fill: alpha is ignored (the working buffer has no alpha plane).
   * Aperture-outside pixels are left untouched so a cleared frame still
   * shows the round panel shape after quantise. One accepted span per gate
   * line, the same pixels the per-pixel walk accepted. */
  for (int y = 0; y < c->h; y++)
    c_span_fill(c, y, 0, (int64_t)c->w, col, 1);
  /* Shipped behaviour, kept as-is: a clear OVERWRITES the union with the
   * whole canvas on a cumulative touched_pixels > 0 test (so a clear after
   * any draw reports the full canvas, not the union of both). */
  if (c->touched_pixels > 0) {
    c->dirty_rect.x = 0;
    c->dirty_rect.y = 0;
    c->dirty_rect.w = c->w;
    c->dirty_rect.h = c->h;
  }
}

void c_dirty_reset(lk_ccanvas *c) {
  if (c == 0)
    return;
  for (int i = 0; i < LK_COLOR_DIRTY_WORDS; i++)
    c->dirty_lines[i] = 0u;
  c->dirty_line_count = 0;
  c->dirty_rect.x = 0;
  c->dirty_rect.y = 0;
  c->dirty_rect.w = 0;
  c->dirty_rect.h = 0;
  c->gfx_ops = 0;
  c->touched_pixels = 0;
}

gfx_stats c_stats_get(const lk_ccanvas *c) {
  return gfxi_dirty_stats(c->dirty_lines, LK_COLOR_DIRTY_WORDS, c->stride,
                          c->gfx_ops, c->touched_pixels);
}

/* Partial-flush accessors. `dirty_lines` is the validating bitmap: one bit
 * per gate line index, set the first time a draw accepts a pixel on that
 * line. The count is maintained incrementally (c_dirty_mark) and the golden
 * runner checks it against a popcount of the bitmap for every scene. A
 * consumer that relays only changed lines over the panel bus reads the
 * bitmap; c_dirty_rect is the same record's bounding box (debug/telemetry —
 * the shipped flush is line-only, O13b region addressing stays OPEN). */
int c_dirty_lines(const lk_ccanvas *c) {
  return c == 0 ? 0 : c->dirty_line_count;
}

void c_dirty_rect(const lk_ccanvas *c, lk_rect *out) {
  if (out == 0)
    return;
  if (c == 0) {
    out->x = 0;
    out->y = 0;
    out->w = 0;
    out->h = 0;
    return;
  }
  *out = c->dirty_rect;
}
