/* prims_round_rect.c — filled rectangle with corner radius (op round_rect).
 *
 * A TRUE rounded rectangle, not a decomposition. The refusal this verb
 * replaces was exactly right about the wrong thing: compositing a rect out of
 * a cross of bars and four c_disc quarters disagrees with a real rounded-rect
 * mirror about the corner pixels, because a disc is a separate draw with its
 * own box. Here the corner is the SAME integer predicate `c_disc` fills:
 *
 *   the pixel at offset (dx, dy) from a corner's arc centre is inside iff
 *   dx*dx + dy*dy <= r*r, evaluated as the exact floor(sqrt(r*r - dy*dy))
 *
 * with the walk itself shared (gfx_disc_halfspan, gyrfalcon_internal.h), so a
 * radius-r corner and a radius-r disc cannot disagree about a single pixel.
 * The arc centre of the top-left corner is (x + r, y + r): a row at box offset
 * dy < r is inset by `r - floor(sqrt(r*r - (dy - r)^2))` on BOTH sides, so row
 * 0 spans exactly the flat edge [x+r, x+w-r) and the corners close in as the
 * circle does. The bottom corners mirror it, and rows in
 * [r, h - r) carry no inset at all.
 *
 * Degeneracies, both documented and gated:
 *   r <= 0        -> the plain rect body (gfx_rect_fill_raw), so the drawing
 *                    is byte-identical to c_rect, not merely similar;
 *   r  > min(w,h)/2 -> clamped to min(w,h)/2, the largest radius that fits
 *                    without the two corner circles crossing. At that clamp
 *                    the corners close completely: a square of side 2r+1 is
 *                    exactly the radius-r lattice disc, row for row (an
 *                    even-sided square has no middle row to share with it).
 *
 * Bounds follow prims_rect.c: the same C_RECT_MAX_SIDE ceiling, the same
 * int64 box intersected with the canvas before the walk, so the clipped-away
 * part contributes no pixel, no dirty bit and no touched count, and every
 * derived coordinate fits an int (`w`, `h` <= 1024 and `r` <= 512, so
 * `r*r` <= 262144). TEXEL resolves only through c_blit and draws nothing.
 *
 * Row writing is the canvas' accepted-span writer: SOLID and an axis-1
 * gradient resolve once per row, PATTERN and an axis-0 gradient per pixel, and
 * the accepted set, dirty bits and touched count are identical either way.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

void c_round_rect(lk_ccanvas *c, int x, int y, int w, int h, int r,
                  lk_cpaint p) {
  int64_t x0, y0, x1, y1;
  int dx = 0; /* carried across the corner rows (gfx_disc_halfspan) */

  if (c == 0)
    return;
  c_op_begin(c);
  if (w <= 0 || h <= 0 || w > C_RECT_MAX_SIDE || h > C_RECT_MAX_SIDE)
    return;
  /* TEXEL resolves only through c_blit. */
  if (p.kind == LK_CTEXEL)
    return;

  if (r > 0) {
    /* Clamp before the r <= 0 fold below, not after it: a w or h of 1 clamps
     * the limit to 0, and a corner walk entered with r == 0 would hand
     * gfx_disc_halfspan a negative remainder. One decision point, so that
     * cannot happen. */
    int limit = (w < h ? w : h) / 2;
    if (r > limit)
      r = limit;
  }
  if (r <= 0) {
    /* Not an approximation of the rect: the rect. */
    gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y, w, h, p);
    return;
  }

  /* The int64 box, intersected with the canvas before the walk — the same
   * first gate as gfx_rect_fill_raw. */
  x0 = x;
  y0 = y;
  x1 = x0 + (int64_t)w;
  y1 = y0 + (int64_t)h;
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > (int64_t)c->w)
    x1 = (int64_t)c->w;
  if (y1 > (int64_t)c->h)
    y1 = (int64_t)c->h;
  if (x0 >= x1 || y0 >= y1)
    return;

  for (int64_t yy = y0; yy < y1; yy++) {
    int64_t dy = yy - (int64_t)y; /* 0 .. h-1 */
    int inset = 0;
    int64_t xa, xb;

    if (dy < (int64_t)r) {
      int off = (int)dy - r; /* -r .. -1: the top corners' row offset */
      gfx_disc_halfspan(r * r - off * off, &dx);
      inset = r - dx;
    } else if (dy >= (int64_t)h - (int64_t)r) {
      int off = (int)(dy - ((int64_t)h - 1 - (int64_t)r)); /* 1 .. r */
      gfx_disc_halfspan(r * r - off * off, &dx);
      inset = r - dx;
    }
    /* [x + inset, x + w - inset), clipped to the canvas box. */
    xa = (int64_t)x + inset;
    xb = (int64_t)x + (int64_t)w - inset;
    if (xa < x0)
      xa = x0;
    if (xb > x1)
      xb = x1;
    if (xa >= xb)
      continue;

    if (p.kind == LK_CSOLID) {
      c_fill_span(c, (int)yy, xa, xb, p.solid);
    } else if (p.kind == LK_CGRADIENT && p.axis != 0u) {
      c_fill_span(c, (int)yy, xa, xb, c_paint_at(p, 0, (int)yy));
    } else {
      for (int64_t xx = xa; xx < xb; xx++)
        c_plot(c, (int)xx, (int)yy, c_paint_at(p, (int)xx, (int)yy));
    }
  }
}
