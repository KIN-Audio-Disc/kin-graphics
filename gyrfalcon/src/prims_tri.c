/* prims_tri.c — filled triangle (op triangle), exact integer scanline fill.
 *
 * THE COVERAGE RULE, which is the whole contract a mirror has to reproduce:
 *
 *   Sample points are pixel CENTRES on the integer lattice — the convention
 *   `c_disc` settled (gyrfalcon_color.h "Geometry conventions"), no half-pixel
 *   term. The vertices are first normalised to ONE winding, so the walk below
 *   never depends on the order the caller passed them in:
 *
 *       area2 = (x1-x0)*(y2-y0) - (x2-x0)*(y1-y0)      (2x signed area)
 *       area2 < 0  ->  swap v1 and v2  (walk the same triangle the other way)
 *       area2 == 0 ->  draw nothing    (collinear, or two vertices coincide)
 *
 *   For the normalised triangle, a pixel (x, y) is inside iff every directed
 *   edge a -> b satisfies E >= 0, where
 *
 *       E(x, y) = dx*(y - ay) - dy*(x - ax),   dx = bx - ax, dy = by - ay
 *
 *   and a pixel with E == 0 (exactly on the edge) is accepted only when that
 *   edge is INCLUSIVE:
 *
 *       inclusive  <=>  dy > 0  or  (dy == 0 and dx > 0)     [top-left rule]
 *
 *   The tie-break is antisymmetric by construction: reversing an edge flips
 *   the sign of both dx and dy, so of an edge and its reverse exactly one is
 *   inclusive. Therefore of the two triangles that share an edge, EXACTLY ONE
 *   draws a pixel lying on it. Tiling a quad with two triangles leaves no
 *   seam and composites no pixel twice — the property tests/test_prims.c
 *   gates by drawing the pair with a half-alpha ink and looking for the
 *   double-composite value.
 *
 *   The cost of any top-left rule is symmetric and documented rather than
 *   hidden: a pixel exactly on an EXCLUSIVE edge of a standalone triangle is
 *   not drawn, so the closed quad in that test loses two of its four boundary
 *   rows/columns. Every pixel STRICTLY inside a triangle is drawn, and the
 *   interior of a tiled quad is covered exactly once. (The mirrored rule —
 *   including dy < 0 — is the same rule with the opposite sign; this engine
 *   takes the one that includes the top and right edges of an upright shape,
 *   because the panel's y axis points down.)
 *
 * The walk is one row at a time and one `c_fill_span` per row: each edge's
 * E >= 0 is a HALF-LINE in x on a fixed row, so the row's accepted set is the
 * intersection of three half-lines — one interval, computed exactly with two
 * integer divisions, never sampled per pixel. SOLID and an axis-1 gradient
 * (constant along a row) resolve once per row; PATTERN and an axis-0 gradient
 * (their value depends on x) still resolve per pixel through c_plot. Clip, the
 * round aperture, alpha, dirty lines and the touched count are the writer's,
 * so they are identical either way.
 *
 * Bounds follow prims_rect.c. The int64 bounding box is tested against
 * C_TRI_MAX_SIDE (the rect ceiling's rationale: a paint resolves per pixel,
 * so a tight bound ends the work early) and is then intersected with the
 * canvas before the walk, so the clipped-away part contributes no pixel, no
 * dirty bit and no touched count. That ceiling is also what makes every
 * product below safe in 32 bits: inside the box |dx|, |dy|, |y - ay| <= 1023,
 * so `dx*(y-ay)` cannot overflow even on the ILP32 target, and the derived
 * row bound stays within `int` of a vertex. The row loop itself is bounded by
 * the canvas height.
 *
 * TEXEL resolves only through c_blit, so it draws nothing here.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* Same rationale and same number as C_RECT_MAX_SIDE, one bbox rather than one
 * box: past it the triangle no-ops, which is where the rect no-ops too. */
#define C_TRI_MAX_SIDE C_RECT_MAX_SIDE

static int64_t tri_min64(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t tri_max64(int64_t a, int64_t b) { return a > b ? a : b; }

/* floor(n / d). C's `/` truncates toward zero, which is ceil for a negative
 * divisor and for a negative numerator under a positive one; adjust the one
 * case each form gets wrong. Exact floor is what makes the row bound an
 * integer test (E >= 0) rather than a rounded approximation of it. */
static int64_t tri_floor_div(int64_t n, int64_t d) {
  int64_t q = n / d;
  int64_t r = n % d;
  if (r != 0 && ((r > 0) != (d > 0)))
    q--;
  return q;
}

void c_triangle(lk_ccanvas *c, int x0, int y0, int x1, int y1, int x2, int y2,
                lk_cpaint p) {
  int64_t ax, ay, bx, by, cx, cy;
  int64_t xmin, xmax, ymin, ymax, ylo, yhi;
  int64_t area2;

  if (c == 0)
    return;
  c_op_begin(c);
  /* TEXEL resolves only through c_blit. */
  if (p.kind == LK_CTEXEL)
    return;

  /* Bounding box first, in 64-bit and before any product, so the ceiling
   * below is what guarantees the products fit. */
  xmin = tri_min64(tri_min64(x0, x1), x2);
  xmax = tri_max64(tri_max64(x0, x1), x2);
  ymin = tri_min64(tri_min64(y0, y1), y2);
  ymax = tri_max64(tri_max64(y0, y1), y2);
  if (xmax - xmin >= C_TRI_MAX_SIDE || ymax - ymin >= C_TRI_MAX_SIDE)
    return;

  /* Winding normalisation: `area2 > 0` is the one order the walk understands,
   * so either vertex order paints the same pixels. Zero area is degenerate
   * (collinear points, or two vertices coincident) and draws nothing — one
   * rule for both, stated in the header and gated in tests/test_prims.c. */
  area2 = ((int64_t)x1 - x0) * ((int64_t)y2 - y0) -
          ((int64_t)x2 - x0) * ((int64_t)y1 - y0);
  if (area2 == 0)
    return;
  ax = x0;
  ay = y0;
  if (area2 > 0) {
    bx = x1;
    by = y1;
    cx = x2;
    cy = y2;
  } else {
    bx = x2;
    by = y2;
    cx = x1;
    cy = y1;
  }

  /* Rows are the canvas-intersected bbox: a row above or below the canvas is
   * rejected by the writer anyway, so skipping it moves no pixel, no dirty bit
   * and no touched count. */
  ylo = tri_max64(ymin, 0);
  yhi = tri_min64(ymax, (int64_t)c->h - 1);
  if (ylo > yhi)
    return;

  for (int64_t y = ylo; y <= yhi; y++) {
    int64_t lo = 0;
    int64_t hi = (int64_t)c->w - 1;
    int empty = 0;

    for (int e = 0; e < 3; e++) {
      int64_t px = (e == 0) ? ax : (e == 1 ? bx : cx);
      int64_t py = (e == 0) ? ay : (e == 1 ? by : cy);
      int64_t qx = (e == 2) ? ax : ((e == 0) ? bx : cx);
      int64_t qy = (e == 2) ? ay : ((e == 0) ? by : cy);
      int64_t dx = qx - px;
      int64_t dy = qy - py;
      int64_t num = dx * (y - py); /* |dx|, |y-py| <= 1023: no overflow */

      if (dy == 0) {
        /* E is constant along the row: every pixel is on this edge (num == 0)
         * or none is inside it. Only an inclusive horizontal edge (dx > 0)
         * keeps the row. */
        if (num < 0 || (num == 0 && dx < 0)) {
          empty = 1;
          break;
        }
        continue;
      }
      if (dy > 0) {
        /* inclusive (top-left rule): E >= 0  <=>  x <= px + floor(num/dy) */
        int64_t bound = px + tri_floor_div(num, dy);
        if (bound < hi)
          hi = bound;
      } else {
        /* exclusive: E > 0  <=>  x > px + num/dy  <=>  x >= floor+1 */
        int64_t bound = px + tri_floor_div(num, dy) + 1;
        if (bound > lo)
          lo = bound;
      }
    }
    if (empty || lo > hi)
      continue;

    /* The interval is already intersected with the canvas columns; the
     * writer re-gates clip and the aperture on the whole span at once. */
    if (p.kind == LK_CSOLID) {
      c_fill_span(c, (int)y, lo, hi + 1, p.solid);
    } else if (p.kind == LK_CGRADIENT && p.axis != 0u) {
      c_fill_span(c, (int)y, lo, hi + 1, c_paint_at(p, 0, (int)y));
    } else {
      for (int64_t x = lo; x <= hi; x++)
        c_plot(c, (int)x, (int)y, c_paint_at(p, (int)x, (int)y));
    }
  }
}
