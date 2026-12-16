/* prims_line.c — integer Bresenham segment (op line).
 *
 * Ported verbatim from the retired 1-bit `line.c` (battle-tested; the
 * tie-break is the adopted one): the doubled-error term decides x first, so a
 * perfect diagonal steps both axes on the same iteration and a slope-of-one
 * segment is a clean stair. Integer only, no float, no libm (D2).
 *
 * The only change from the mono body is the `int64_t` difference/error term:
 * mono computed `|x1 - x0|` in `int`, which is signed-overflow UB for an
 * extreme endpoint pair (audit §5.3). Widen, do not clamp — every in-range
 * pixel sequence is bit-identical, and an endpoint pair that spans the whole
 * int range still walks per pixel (callers keep geometry in panel range).
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* Shared with prims_shape.c: the generated domain ceiling for stroke weight.
 * There is no second weight limit in the native line path. */
#define SHAPE_STROKE_MAX ((int)GFX_DOMAIN_STYLE_STROKE_WEIGHT_MAX)

static int64_t c_abs64(int64_t v) { return v < 0 ? -v : v; }

/* THE ONE distance-to-segment predicate. Interior uses the exact rational
 * test 4*cross^2 <= w^2*len2 exactly with bounded 64-bit quotients: no rounding
 * no double composite. Endpoint caps use exact rational nearest-point
 * predicates, so no division truncation can move a cap pixel. BUTT ends at the
 * endpoint; ROUND is Euclidean; SQUARE is the Chebyshev cap. `join` has no
 * meaning for one segment and is deliberately not read here. */
uint8_t gfx_segment_coverage(int x, int y, int x0, int y0, int x1, int y1,
                             int weight, int cap) {
  int64_t vx = (int64_t)x1 - (int64_t)x0;
  int64_t vy = (int64_t)y1 - (int64_t)y0;
  int64_t dx = (int64_t)x - (int64_t)x0;
  int64_t dy = (int64_t)y - (int64_t)y0;
  int64_t len2 = vx * vx + vy * vy;
  int64_t dot = dx * vx + dy * vy;
  int64_t cross = dx * vy - dy * vx;
  int64_t w2 = (int64_t)weight * (int64_t)weight;
  int interior;

  if (weight <= 0 || (unsigned)weight > SHAPE_STROKE_MAX) return 0U;
  if (len2 == 0) {
    if (cap == LK_CAP_SQUARE) {
      return (2 * c_abs64(dx) <= (int64_t)weight &&
              2 * c_abs64(dy) <= (int64_t)weight) ? 255U : 0U;
    }
    if (cap == LK_CAP_BUTT) return (dx == 0 && dy == 0) ? 255U : 0U;
    return (4 * (dx * dx + dy * dy) <= w2) ? 255U : 0U;
  }
  interior = (dot >= 0 && dot <= len2);
  if (interior) {
    /* Exact 4*cross^2 <= w^2*len2 without a 128-bit type: divide the
     * bounded limit (w^2*len2 fits int64) by 4*|cross|. */
    int64_t a = c_abs64(cross);
    int64_t limit = w2 * len2;
    return (a == 0 || 4 * a <= limit / a) ? 255U : 0U;
  }
  if (cap == LK_CAP_BUTT) return 0U;
  {
    /* Endpoint at p0 when dot<0, else p1. Both predicates are exact before
     * any division: SQUARE compares 2*|rational offset| <= w*len2; ROUND
     * compares 4*|endpoint vector|^2 <= w^2. */
    int64_t ex = (dot < 0) ? dx : dx - vx;
    int64_t ey = (dot < 0) ? dy : dy - vy;
    if (cap == LK_CAP_SQUARE) {
      return (2 * c_abs64(ex) <= (int64_t)weight &&
              2 * c_abs64(ey) <= (int64_t)weight) ? 255U : 0U;
    }
    return (4 * (ex * ex + ey * ey) <= w2) ? 255U : 0U;
  }
}

void c_line(lk_ccanvas *c, int x0, int y0, int x1, int y1, lk_cpaint p) {
  int64_t dx, dy, err;
  int sx, sy;
  if (c == 0)
    return;
  c_op_begin(c);
  /* TEXEL resolves only through c_blit. */
  if (p.kind == LK_CTEXEL)
    return;

  dx = c_abs64((int64_t)x1 - (int64_t)x0);
  dy = -c_abs64((int64_t)y1 - (int64_t)y0);
  sx = x0 < x1 ? 1 : -1;
  sy = y0 < y1 ? 1 : -1;
  err = dx + dy;

  for (;;) {
    c_plot(c, x0, y0, c_paint_at(p, x0, y0));
    if (x0 == x1 && y0 == y1)
      break;
    {
      int64_t e2 = 2 * err; /* Bresenham's doubled-error decision term */
      if (e2 >= dy) {
        err += dy;
        x0 += sx;
      }
      if (e2 <= dx) {
        err += dx;
        y0 += sy;
      }
    }
  }
}
