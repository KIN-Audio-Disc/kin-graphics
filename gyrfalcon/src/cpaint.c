/* cpaint.c — the paint vocabulary: constructors, gradient ramp, pattern
 * residue, per-pixel resolve. TEXEL never resolves here (that is c_blit's
 * path) — it is see-through everywhere else. Every other kind resolves in
 * `c_paint_at`, which is what makes PATTERN free for every verb. */
#include "gyrfalcon_color.h"

lk_cpaint lk_cpaint_solid(lk_rgba fg) {
  lk_cpaint p;
  p.kind = LK_CSOLID;
  p.axis = 0;
  p.bpp = 0;
  p.trans_on = 0;
  p.solid = fg;
  p.lo = fg;
  p.hi = fg;
  p.pal = 0;
  p.trans_idx = 0;
  p.pattern = 0;
  return p;
}

lk_cpaint lk_cpaint_gradient(lk_rgba lo, lk_rgba hi, int axis) {
  lk_cpaint p;
  p.kind = LK_CGRADIENT;
  p.axis = axis == 0 ? 0u : 1u;
  p.bpp = 0;
  p.trans_on = 0;
  p.solid = lo;
  p.lo = lo;
  p.hi = hi;
  p.pal = 0;
  p.trans_idx = 0;
  p.pattern = 0;
  return p;
}

lk_cpaint lk_cpaint_texel(const lk_rgba *pal, int bpp, int trans_on,
                          uint8_t trans_idx) {
  lk_cpaint p;
  p.kind = LK_CTEXEL;
  p.axis = 0;
  p.bpp = (uint8_t)bpp;
  p.trans_on = trans_on != 0 ? 1u : 0u;
  p.solid.r = 0;
  p.solid.g = 0;
  p.solid.b = 0;
  p.solid.a = 0;
  p.lo = p.solid;
  p.hi = p.solid;
  p.pal = pal;
  p.trans_idx = trans_idx;
  p.pattern = 0;
  return p;
}

/* Stipple/hatch ink: `solid` is the ink, `pattern` picks the residue (see
 * LK_CPAT_* in the header). Selector 0 is the retired 1-bit `paint.c`
 * expression kept verbatim, so the mono look ports without re-tuning. */
lk_cpaint lk_cpaint_pattern(lk_rgba fg, int pattern) {
  lk_cpaint p;
  p.kind = LK_CPATTERN;
  p.axis = 0;
  p.bpp = 0;
  p.trans_on = 0;
  p.solid = fg;
  p.lo = fg;
  p.hi = fg;
  p.pal = 0;
  p.trans_idx = 0;
  p.pattern = (uint8_t)((unsigned)pattern & 3u);
  return p;
}

/* Gradient channel interpolation across the full 240 span:
 * t = (pos*255)/239, ch = lo + (hi-lo)*t/255. Long intermediates keep the
 * (hi-lo)*t product (max 255*255) exact; t itself truncates, which is fine
 * because it is deterministic. */
static uint8_t c_grad_ch(uint8_t lo, uint8_t hi, int pos) {
  long t = ((long)pos * 255L) / 239L;
  long d = (long)hi - (long)lo;
  return (uint8_t)((long)lo + (d * t) / 255L);
}

/* Pattern residue test: 1 => this pixel takes the ink. All four selectors are
 * single-bit reads of (x, y), so a pattern is phase-locked to the panel and
 * cannot drift between hosts/frames. */
static int c_pattern_on(uint8_t sel, int x, int y) {
  unsigned ux = (unsigned)x;
  unsigned uy = (unsigned)y;
  switch ((unsigned)sel & 3u) {
  case LK_CPAT_CHECKER:
    return (int)((ux ^ uy) & 1u);
  case LK_CPAT_HSTRIPE:
    return (int)(uy & 1u);
  case LK_CPAT_VSTRIPE:
    return (int)(ux & 1u);
  default: /* LK_CPAT_DOTS */
    return (int)(((ux | uy) & 1u) == 0u);
  }
}

lk_rgba c_paint_at(lk_cpaint p, int x, int y) {
  lk_rgba o;
  switch (p.kind) {
  case LK_CSOLID:
    return p.solid;
  case LK_CGRADIENT: {
    int pos = p.axis == 0u ? x : y;
    if (pos < 0)
      pos = 0;
    if (pos > 239)
      pos = 239;
    o.r = c_grad_ch(p.lo.r, p.hi.r, pos);
    o.g = c_grad_ch(p.lo.g, p.hi.g, pos);
    o.b = c_grad_ch(p.lo.b, p.hi.b, pos);
    o.a = c_grad_ch(p.lo.a, p.hi.a, pos);
    return o;
  }
  case LK_CPATTERN: {
    /* "off" pixels resolve to transparent black: c_plot composites nothing,
     * so a pattern never disturbs what is under its gaps. */
    if (c_pattern_on(p.pattern, x, y))
      return p.solid;
    o.r = 0;
    o.g = 0;
    o.b = 0;
    o.a = 0;
    return o;
  }
  default:
    /* TEXEL resolves only through c_blit; anywhere else it is see-through. */
    o.r = 0;
    o.g = 0;
    o.b = 0;
    o.a = 0;
    return o;
  }
}
