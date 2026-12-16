/* prims_gradient.c — native wire v7 gradients (0x09 linear, 0x0A radial).
 *
 * ONE stop interpolator and ONE c_plot per accepted pixel. The executor owns
 * the named refusals (count, reserved byte, stop order, degenerate geometry);
 * this file only rasterises a validated list. Every derived value is integer:
 * the projection is 64-bit, t is clamped to 0..255, and RGB channels are
 * interpolated with integer rounding. The canvas' clip, round aperture, one
 * blend and dirty bookkeeping are c_plot's, never a second composite path.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

static lk_rgba stop_rgba(const uint8_t *stop) {
  uint16_t word = (uint16_t)((uint16_t)stop[1] |
                             ((uint16_t)stop[2] << 8));
  return gfx_rgb565_to_rgba(word);
}

/* Bracket by position, then interpolate each 8-bit channel once. Integer
 * rule is (numerator)/255, truncating once, with frac derived from the
 * bracket by truncating division; never a float and never a second
 * quantise. Alpha comes from the style ink resolved by the executor. */
static lk_rgba gradient_at(uint8_t count, const uint8_t *stops, unsigned t,
                           lk_rgba ink) {
  unsigned i;
  unsigned frac;
  lk_rgba lo;
  lk_rgba hi;
  if (t <= stops[0]) {
    lo = stop_rgba(stops);
    lo.a = ink.a;
    return lo;
  }
  if (t >= stops[(size_t)(count - 1U) * GFX_DOMAIN_GRADIENT_STOP_BYTES]) {
    lo = stop_rgba(stops + (size_t)(count - 1U) *
                              GFX_DOMAIN_GRADIENT_STOP_BYTES);
    lo.a = ink.a;
    return lo;
  }
  for (i = 1U; i < count; ++i) {
    const uint8_t *hi_stop = stops + (size_t)i * GFX_DOMAIN_GRADIENT_STOP_BYTES;
    if (t <= hi_stop[0]) {
      const uint8_t *lo_stop = hi_stop - GFX_DOMAIN_GRADIENT_STOP_BYTES;

      lo = stop_rgba(lo_stop);
      hi = stop_rgba(hi_stop);
      frac = (unsigned)(((unsigned)(t - lo_stop[0]) * 255U) /
                        (unsigned)(hi_stop[0] - lo_stop[0]));
      lo.r = (uint8_t)(((unsigned)lo.r * (255U - frac) +
                        (unsigned)hi.r * frac) / 255U);
      lo.g = (uint8_t)(((unsigned)lo.g * (255U - frac) +
                        (unsigned)hi.g * frac) / 255U);
      lo.b = (uint8_t)(((unsigned)lo.b * (255U - frac) +
                        (unsigned)hi.b * frac) / 255U);
      lo.a = ink.a;
      return lo;
    }
  }
  lo = stop_rgba(stops);
  lo.a = ink.a;
  return lo;
}

static void gradient_walk(lk_ccanvas *c, uint8_t count, const uint8_t *stops,
                          lk_cpaint ink,
                          unsigned (*t_at)(int x, int y, const void *ctx),
                          const void *ctx) {
  int x, y;
  if (c == 0 || stops == 0 || count < GFX_DOMAIN_GRADIENT_COUNT_MIN) {
    return;
  }
  c_op_begin(c);
  for (y = 0; y < c->h; ++y) {
    for (x = 0; x < c->w; ++x) {
      unsigned t = t_at(x, y, ctx);
      lk_rgba rgb = gradient_at(count, stops, t, c_paint_at(ink, x, y));
      c_plot(c, x, y, rgb);
    }
  }
}

typedef struct {
  int64_t x0, y0, vx, vy, len2;
} linear_ctx;

static unsigned linear_t(int x, int y, const void *opaque) {
  const linear_ctx *s = (const linear_ctx *)opaque;
  int64_t px = (int64_t)x - s->x0;
  int64_t py = (int64_t)y - s->y0;
  int64_t dot = px * s->vx + py * s->vy;
  int64_t t = (dot * 255) / s->len2;
  if (t < 0) {
    t = 0;
  } else if (t > 255) {
    t = 255;
  }
  return (unsigned)t;
}

typedef struct {
  int64_t cx, cy, r2;
} radial_ctx;

static unsigned radial_t(int x, int y, const void *opaque) {
  const radial_ctx *s = (const radial_ctx *)opaque;
  int64_t dx = (int64_t)x - s->cx;
  int64_t dy = (int64_t)y - s->cy;
  int64_t d2 = dx * dx + dy * dy;
  int64_t t = (d2 * 255) / s->r2;
  if (t > 255) {
    t = 255;
  }
  return (unsigned)t;
}

void c_gradient_linear(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                       uint8_t count, const uint8_t *stops, lk_cpaint ink) {
  linear_ctx ctx;
  ctx.x0 = x0;
  ctx.y0 = y0;
  ctx.vx = (int64_t)x1 - (int64_t)x0;
  ctx.vy = (int64_t)y1 - (int64_t)y0;
  ctx.len2 = ctx.vx * ctx.vx + ctx.vy * ctx.vy;
  if (ctx.len2 == 0) {
    return; /* named-refused by the executor before this verb is called */
  }
  gradient_walk(c, count, stops, ink, linear_t, &ctx);
}

void c_gradient_radial(lk_ccanvas *c, int cx, int cy, int r,
                       uint8_t count, const uint8_t *stops, lk_cpaint ink) {
  radial_ctx ctx;
  ctx.cx = cx;
  ctx.cy = cy;
  ctx.r2 = (int64_t)r * (int64_t)r;
  if (ctx.r2 == 0) {
    return; /* named-refused by the executor before this verb is called */
  }
  gradient_walk(c, count, stops, ink, radial_t, &ctx);
}
