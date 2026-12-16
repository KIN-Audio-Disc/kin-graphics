/* prims_poly.c — filled polygon (op `polygon`, wire opcode 78), exact integer
 * scanline fill that shares c_triangle's coverage rule term for term.
 *
 * THE RULE IS COPIED, NOT RESTATED. src/prims_tri.c is the reference and its
 * file header is the authority:
 *
 *   Sample points are pixel CENTRES on the integer lattice (no half-pixel
 *   term). For a directed edge a -> b,
 *
 *       E(x, y) = dx*(y - ay) - dy*(x - ax),   dx = bx - ax, dy = by - ay
 *
 *   and the edge is crossed with its TOP-LEFT inclusivity: a pixel centre
 *   exactly on the edge belongs to the shape only where the edge is
 *   inclusive (dy > 0, or dy == 0 and dx > 0). Of an edge and its reverse
 *   exactly one is inclusive, so two shapes that share an edge never both
 *   draw a pixel on it, and never both skip one.
 *
 * A polygon cannot use "E >= 0 for every edge" — that is the half-plane
 * INTERSECTION of a convex shape and it is exactly what fan triangulation
 * approximates (badly) for a concave one. So the walk below is one scanline
 * per row, and the SAME E-test supplies each edge's crossing:
 *
 *   * On row y, an edge's inside is x <= floor(x*) for dy > 0 and
 *     x >= floor(x*) + 1 for dy < 0, where x* is the real intersection of the
 *     edge with the row (E(x*) = 0). Both forms put the crossing at
 *     floor(x*) + 1, which is why a single event position serves both
 *     directions: the DERIVATION is prims_tri.c's two bounds, restated as one
 *     position plus a sign.
 *   * A row's crossings are sorted and swept, and a pixel is inside when the
 *     winding is NON-ZERO. Non-zero, not even-odd, and the choice is
 *     observable at a self-overlapping vertex: a walk that covers a region
 *     twice in the same direction keeps winding 2 there and is filled, where
 *     even-odd would punch a hole. For a simple polygon the two rules agree
 *     exactly (they differ only where the boundary overlaps itself), so this
 *     is a decision about malformed input, not about the shapes a designer
 *     draws.
 *   * The y test is half-open and is what makes horizontal edges and shared
 *     vertices unambiguous: an edge crosses row y iff y is in [ay, by) for a
 *     down edge and in [by, ay) for an up edge. A horizontal edge therefore
 *     contributes no crossing at all, and its row-inclusivity — the one part
 *     of the top-left rule that is not an x bound — is already implied: the
 *     topmost row of a shape whose top edge is inclusive is non-empty from
 *     the two edges leaving it, and the bottom row of a shape whose bottom
 *     edge is exclusive has no crossings at all. prims_tri.c states the same
 *     two cases explicitly (`num >= 0` for an inclusive horizontal edge, row
 *     emptied for an exclusive one); this file reaches them from the y
 *     half-open test, which is why it needs no horizontal-edge branch.
 *
 * WINDING-AGNOSTIC, AND THAT IS A THEOREM RATHER THAN A SPECIAL CASE.
 * Reversing the walk reverses every edge: dy flips sign, x* does not move, so
 * every crossing keeps its POSITION (floor(x*) + 1) and flips its SIGN. Every
 * pixel's winding is negated, and "non-zero" is preserved — so both vertex
 * orders paint the same pixels, and the tie-break is the same one in both
 * orders too. That is what makes the reference's winding normalisation
 * unnecessary here instead of imitated: for a 3-vertex polygon every pixel
 * agrees with c_triangle's normalised walk (deliverable (a)), a convex quad
 * agrees with the two c_triangle calls that split it along a diagonal, with
 * the diagonal pixel drawn EXACTLY ONCE, because the split's two triangles
 * are one down and one up crossing of the same x* (deliverable (b)), and a
 * concave polygon is right where a fan from vertex 0 is not (deliverable (c)).
 *
 * The walk is one row at a time and one span per accepted interval, through
 * the SAME writer dispatch c_triangle uses: SOLID and an axis-1 gradient
 * resolve once per row through c_fill_span, PATTERN and an axis-0 gradient
 * resolve per pixel through c_plot. Clip, the round aperture, the blend mode,
 * alpha, dirty lines and the touched count are therefore the writer's, not
 * this file's, and identical to the reference's for the same pixels.
 *
 * BOUNDS follow prims_rect.c/prims_tri.c: the int64 bounding box is tested
 * against C_RECT_MAX_SIDE (one side, the rect ceiling's rationale: a paint
 * resolves per pixel, so a tight bound ends the work early) and is then
 * intersected with the canvas before the walk. That ceiling is also what
 * makes every product below safe in 32 bits: inside the box |dx|, |dy|,
 * |y - ay| <= 1023, so `dx*(y - ay)` cannot overflow even on the ILP32
 * target, and the crossing position stays within `int` of a vertex.
 *
 * REFUSALS, none of them silent at the op boundary (src/ops_exec.c counts and
 * names the ones the wire can reach): fewer than 3 vertices draws nothing, a
 * count past C_POLY_MAX_VERTICES is refused WHOLE rather than truncated to
 * the first n vertices, a polygon whose vertices all lie on one line has no
 * interior and draws nothing, and a TEXEL paint draws nothing (it resolves
 * only through c_blit). A call that reaches this verb still counts in
 * `gfx_ops`, exactly as c_ellipse counts a zero-radius call.
 *
 * THE BLOB BOUND. C_POLY_MAX_VERTICES is the wire count's whole domain (u8),
 * so no count the format can express is truncated here; and it is enough for
 * a 240x240 panel because a row has 240 pixel centres, so at most 240
 * distinct crossings can change which pixels a row covers — 255 covers every
 * row a polygon can make differ. The scratch is one fixed row array of
 * C_POLY_MAX_VERTICES events (4 bytes each); nothing is allocated and nothing
 * is kept between calls.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* Same rationale and same number as C_TRI_MAX_SIDE (prims_tri.c), one bbox
 * rather than one box. */
#define C_POLY_MAX_SIDE C_RECT_MAX_SIDE

static int64_t poly_min64(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t poly_max64(int64_t a, int64_t b) { return a > b ? a : b; }

/* floor(n / d), verbatim from prims_tri.c (tri_floor_div): C's `/` truncates
 * toward zero, which is ceil for a negative divisor and for a negative
 * numerator under a positive one; adjust the one case each form gets wrong.
 * Exact floor is what makes the crossing an integer position rather than a
 * rounded approximation of one. */
static int64_t poly_floor_div(int64_t n, int64_t d) {
  int64_t q = n / d;
  int64_t r = n % d;
  if (r != 0 && ((r > 0) != (d > 0)))
    q--;
  return q;
}

/* Ascending insertion sort over the row's crossing events. n <= 255 and a
 * real shape is under twenty crossings, so the bounded array and the simple
 * sort beat carrying a second mechanism (and a second place to get the
 * ordering at coincident crossings wrong: events at the same position are
 * summed before any pixel is tested, so their relative order cannot matter).
 */
static void poly_sort(int32_t *v, int n) {
  int i;
  for (i = 1; i < n; ++i) {
    int32_t key = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > key) {
      v[j + 1] = v[j];
      j--;
    }
    v[j + 1] = key;
  }
}

/* One accepted interval on row `y`, written exactly as c_triangle writes its
 * row: the same three-way paint dispatch, so the accepted set, the dirty bits
 * and the touched count cannot differ from the reference for the same pixels.
 */
static void poly_span(lk_ccanvas *c, int y, int64_t x0, int64_t x1,
                      lk_cpaint p) {
  if (x0 >= x1)
    return;
  if (p.kind == LK_CSOLID) {
    c_fill_span(c, y, x0, x1, p.solid);
  } else if (p.kind == LK_CGRADIENT && p.axis != 0u) {
    c_fill_span(c, y, x0, x1, c_paint_at(p, 0, y));
  } else {
    for (int64_t x = x0; x < x1; x++)
      c_plot(c, (int)x, y, c_paint_at(p, (int)x, y));
  }
}

/* `xy` is `count` interleaved (x, y) pairs — the wire record's two i16 fields
 * in wire order, so the executor's decode is a copy and never a re-ordering.
 */
void c_polygon(lk_ccanvas *c, const int16_t *xy, int count, lk_cpaint p) {
  int32_t ev[C_POLY_MAX_VERTICES];
  int64_t xmin, xmax, ymin, ymax, ylo, yhi;
  int64_t ox, oy; /* the first vertex: the origin of the degenerate test */
  int64_t ux = 0, uy = 0;
  int have_axis = 0;
  int has_area = 0;
  int i;

  if (c == 0)
    return;
  c_op_begin(c);
  /* TEXEL resolves only through c_blit. */
  if (p.kind == LK_CTEXEL)
    return;
  /* Fewer than three vertices is a point or a segment, and a count past the
   * array above is refused WHOLE: truncating to the first n vertices would
   * draw a shape the caller never described. The executor refuses both before
   * it gets here (it can name the reason); this is the verb's own gate for a
   * direct caller, one place each. */
  if (xy == 0 || count < 3 || count > C_POLY_MAX_VERTICES)
    return;

  /* Bounding box first, in 64-bit and before any product, so the ceiling
   * below is what guarantees the products further down fit. */
  xmin = xmax = xy[0];
  ymin = ymax = xy[1];
  for (i = 1; i < count; i++) {
    int64_t x = xy[2 * i];
    int64_t y = xy[2 * i + 1];
    xmin = poly_min64(xmin, x);
    xmax = poly_max64(xmax, x);
    ymin = poly_min64(ymin, y);
    ymax = poly_max64(ymax, y);
  }
  if (xmax - xmin >= C_POLY_MAX_SIDE || ymax - ymin >= C_POLY_MAX_SIDE)
    return;

  /* DEGENERATE means "no interior", which is the triangle's rule reached for
   * a vertex list: every vertex on ONE line (that includes every vertex
   * coincident, and a duplicated vertex on a real edge changes nothing). A
   * signed-area test would refuse a symmetric bowtie, which is a shape with
   * two lobes and a zero sum, so the collinearity test is the honest one and
   * it agrees with the triangle's `area2 == 0` on every 3-vertex input. */
  ox = xy[0];
  oy = xy[1];
  for (i = 1; i < count; i++) {
    int64_t dx = (int64_t)xy[2 * i] - ox;
    int64_t dy = (int64_t)xy[2 * i + 1] - oy;
    if (dx != 0 || dy != 0) {
      ux = dx;
      uy = dy;
      have_axis = 1;
      break;
    }
  }
  if (!have_axis)
    return; /* every vertex is the same point */
  for (i = 1; i < count; i++) {
    int64_t dx = (int64_t)xy[2 * i] - ox;
    int64_t dy = (int64_t)xy[2 * i + 1] - oy;
    if (ux * dy - uy * dx != 0) {
      has_area = 1;
      break;
    }
  }
  if (!has_area)
    return;

  /* Rows are the canvas-intersected bbox: a row above or below the canvas is
   * rejected by the writer anyway, so skipping it moves no pixel, no dirty
   * bit and no touched count. */
  ylo = poly_max64(ymin, 0);
  yhi = poly_min64(ymax, (int64_t)c->h - 1);
  if (ylo > yhi)
    return;

  for (int64_t y = ylo; y <= yhi; y++) {
    int m = 0;      /* crossings on this row */
    int wind = 0;   /* winding of the pixels from `prev` on (sweep below) */
    int open = 0;   /* a span is currently open */
    int64_t span_lo = 0;
    int64_t prev = 0;
    int k = 0;

    for (i = 0; i < count; i++) {
      int j = (i + 1 == count) ? 0 : i + 1;
      int64_t ax = xy[2 * i];
      int64_t ay = xy[2 * i + 1];
      int64_t dx = (int64_t)xy[2 * j] - ax;
      int64_t dy = (int64_t)xy[2 * j + 1] - ay;
      int64_t pos;

      /* A horizontal edge (dy == 0) is never a crossing; a zero-length edge
       * (dy == 0 and dx == 0, a duplicated vertex) is not one either, so this
       * single test also keeps the division below away from zero. */
      if (dy == 0)
        continue;
      /* Half-open in y: the crossing belongs to the row of the edge's first
       * endpoint and not to the row of its second, which is exactly the
       * top-left rule's horizontal half. */
      if (dy > 0) {
        if (y < ay || y >= ay + dy)
          continue;
      } else {
        if (y < ay + dy || y >= ay)
          continue;
      }

      /* The crossing at floor(x*) + 1: the down edge accepts x <= floor(x*),
       * the up edge accepts x >= floor(x*) + 1 (prims_tri.c's two bounds). */
      pos = ax + poly_floor_div(dx * (y - ay), dy) + 1;
      if (pos < 0)
        pos = 0;
      if (pos > (int64_t)c->w)
        pos = (int64_t)c->w;
      /* Position in the high bits, sign in bit 0, so one sort orders the row
       * and the sign survives it. Clamped positions are inside the canvas, so
       * `pos * 2 + 1` cannot leave int32 for any canvas this engine can
       * allocate (240 columns on the panel). */
      ev[m] = (int32_t)(pos * 2) + ((dy < 0) ? 1 : 0);
      m++;
    }
    if (m == 0)
      continue;
    poly_sort(ev, m);

    /* Sweep the row. `wind` is the winding of the pixels in [prev, pos): the
     * events at a position are all applied before that position's pixels are
     * tested, which is the same half-open convention, in x this time. The span
     * that is still open when the events run out is the last one on the row —
     * it is closed at the LAST crossing rather than at infinity, so a walk the
     * crossing count cannot balance still stays inside the canvas. (Every
     * pending span has to be closed that way: the last crossing closes the
     * final interval, which is why the code below is the normal exit and not a
     * safety net.) */
    while (k < m) {
      int64_t pos = (int64_t)(ev[k] >> 1);
      if (wind != 0) {
        if (!open) {
          span_lo = prev;
          open = 1;
        }
      } else if (open) {
        poly_span(c, (int)y, span_lo, prev, p);
        open = 0;
      }
      while (k < m && (int64_t)(ev[k] >> 1) == pos) {
        wind += ((ev[k] & 1) != 0) ? 1 : -1;
        k++;
      }
      prev = pos;
    }
    if (open)
      poly_span(c, (int)y, span_lo, prev, p);
  }
}
