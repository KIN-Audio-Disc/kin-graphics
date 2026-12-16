/* prims_rect.c — axis-aligned filled rectangle (op rect) and its outline.
 *
 * C_RECT_MAX_SIDE is a shipped ceiling: the colour rasteriser resolves a
 * paint per pixel, so a tight bound caps the O(w*h) work sooner than the
 * pixel count alone would suggest; moving it moves where a draw no-ops. The
 * outline inherits it bar by bar, so a degenerate fold of an oversized box
 * no-ops exactly like the fill it folds into.
 *
 * The fill body is row-specialised: SOLID resolves once per row, an axis-1
 * GRADIENT interpolates once per row (t = y/239), an axis-0 GRADIENT once per
 * column (t = x/239). All three then run the canvas' accepted-span writer,
 * which evaluates the clip/aperture gate once instead of once per pixel. A
 * PATTERN still resolves per pixel (its residue is a function of x and y) and
 * TEXEL still draws nil. The accepted pixel set, the dirty bits and the
 * touched count are identical either way.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* The one fill body: `c_rect`, every bar of `c_rect_outline` and
 * `c_round_rect`'s `r <= 0` path come through here, so the box test, the TEXEL
 * rejection, the C_RECT_MAX_SIDE ceiling and the paint dispatch exist once.
 * TEXEL resolves only through c_blit.
 *
 * `x`/`y` are `int64_t`: an outline bar coordinate is `y + h - t`, which leaves
 * `int` for an extreme origin on any ABI (and `long` is 32-bit on the ILP32
 * target, so it is no help — the audit 5.3 defect fixed in prims_line.c).
 * The box is then intersected with the canvas in 64-bit before the walk: that
 * intersection is exactly the writer's first gate, so the clipped-away part
 * contributes no pixel, no dirty bit and no touched count, and every loop
 * counter below is provably inside `int`. */
void gfx_rect_fill_raw(lk_ccanvas *c, int64_t x, int64_t y, int w, int h,
                       lk_cpaint p) {
  int64_t x1, y1;
  if (w <= 0 || h <= 0 || w > C_RECT_MAX_SIDE || h > C_RECT_MAX_SIDE)
    return;
  if (p.kind == LK_CTEXEL)
    return;
  x1 = x + (int64_t)w;
  y1 = y + (int64_t)h;
  if (x < 0)
    x = 0;
  if (y < 0)
    y = 0;
  if (x1 > (int64_t)c->w)
    x1 = (int64_t)c->w;
  if (y1 > (int64_t)c->h)
    y1 = (int64_t)c->h;
  if (x >= x1 || y >= y1)
    return;
  if (p.kind == LK_CSOLID) {
    for (int yy = (int)y; yy < (int)y1; yy++)
      c_fill_span(c, yy, x, x1, p.solid);
    return;
  }
  if (p.kind == LK_CGRADIENT) {
    /* The interpolation factor is constant along one axis: resolve it once
     * per row (axis 1) or per column (axis 0) and fill the span. */
    if (p.axis == 0u) {
      for (int xx = (int)x; xx < (int)x1; xx++)
        c_fill_col(c, xx, y, y1, c_paint_at(p, xx, 0));
    } else {
      for (int yy = (int)y; yy < (int)y1; yy++)
        c_fill_span(c, yy, x, x1, c_paint_at(p, 0, yy));
    }
    return;
  }
  for (int yy = (int)y; yy < (int)y1; yy++) {
    for (int xx = (int)x; xx < (int)x1; xx++)
      c_plot(c, xx, yy, c_paint_at(p, xx, yy));
  }
}

void c_rect(lk_ccanvas *c, int x, int y, int w, int h, lk_cpaint p) {
  if (c == 0)
    return;
  c_op_begin(c);
  gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y, w, h, p);
}

void c_rect_outline(lk_ccanvas *c, int x, int y, int w, int h, int t,
                    lk_cpaint p) {
  if (c == 0)
    return;
  c_op_begin(c);
  if (w <= 0 || h <= 0 || t <= 0)
    return;
  /* Bars would overlap (and colour would composite the same pixel twice), so
   * fold to a fill — the mono `t*2 >= w` rule, kept. `int64_t` widens the
   * comparison (`long` is 32-bit on ILP32, so `(long)t * 2` can wrap). */
  if ((int64_t)t * 2 >= (int64_t)w || (int64_t)t * 2 >= (int64_t)h) {
    gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y, w, h, p);
    return;
  }
  gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y, w, t, p); /* top bar */
  gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y + h - t, w, t, p); /* bottom */
  gfx_rect_fill_raw(c, (int64_t)x, (int64_t)y + t, t, h - 2 * t,
                    p); /* left */
  gfx_rect_fill_raw(c, (int64_t)x + w - t, (int64_t)y + t, t, h - 2 * t,
                    p); /* right */
}
