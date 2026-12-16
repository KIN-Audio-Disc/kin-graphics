/* prims_disc.c — filled disc (op disc), exact integer span walk.
 *
 * C_DISC_MAX_R is a shipped ceiling (same rationale as the rect bound): it
 * ends the O(r^2) work early. The loop's per-pixel action is specific to it.
 *
 * Each row is already an exact span [cx-dx, cx+dx]; a SOLID paint or an
 * axis-1 gradient (constant across the row) therefore resolves once per row
 * and hands the span to the canvas' accepted-span writer. Pattern and axis-0
 * gradient still resolve per pixel. The lattice, the dirty record and the
 * touched count are unchanged.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

#define C_DISC_MAX_R 512

void c_disc(lk_ccanvas *c, int cx, int cy, int r, lk_cpaint p) {
  if (c == 0)
    return;
  c_op_begin(c);
  if (r < 0 || r > C_DISC_MAX_R)
    return;
  /* TEXEL resolves only through c_blit. */
  if (p.kind == LK_CTEXEL)
    return;
  int dx = 0; /* carried across rows; rem(dy) is unimodal, so this converges */
  for (int dy = -r; dy <= r; dy++) {
    int rem = r * r - dy * dy;
    /* The shared lattice walk (gyrfalcon_internal.h): c_round_rect's corner
     * inset advances the very same expression, so the two verbs cannot
     * disagree about the radius-r predicate. */
    gfx_disc_halfspan(rem, &dx);
    /* Derived coordinates are 64-bit: the ILP32 target makes `long` 32-bit,
     * so `cy + dy` is signed-overflow UB for a centre near INT_MAX/INT_MIN.
     * A row/column that lands outside the canvas box is rejected by the
     * writer anyway (c_plot and the span writers gate on the same box first),
     * so skipping it moves no pixel, no dirty bit and no touched count. */
    int64_t yy = (int64_t)cy + (int64_t)dy;
    int64_t xa = (int64_t)cx - (int64_t)dx;
    int64_t xb = (int64_t)cx + (int64_t)dx + 1;
    if (yy < 0 || yy >= (int64_t)c->h)
      continue;
    if (p.kind == LK_CSOLID) {
      c_fill_span(c, (int)yy, xa, xb, p.solid);
    } else if (p.kind == LK_CGRADIENT && p.axis != 0u) {
      c_fill_span(c, (int)yy, xa, xb, c_paint_at(p, 0, (int)yy));
    } else {
      for (int64_t x = xa; x < xb; x++) {
        if (x < 0 || x >= (int64_t)c->w)
          continue;
        c_plot(c, (int)x, (int)yy, c_paint_at(p, (int)x, (int)yy));
      }
    }
  }
}

