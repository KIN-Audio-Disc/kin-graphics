/* prims_ellipse.c — filled ellipse (op ellipse, opcode 77): the scaled form of
 * THE one integer disc predicate, never a second circle rule.
 *
 * The engine has exactly one coverage predicate (gyrfalcon_color.h "Geometry
 * conventions"): the pixel at offset (dx, dy) from the centre shows iff
 * dx*dx + dy*dy <= r*r — pixel centres, no half-pixel term. An ellipse with
 * independent radii is that same lattice with the axes scaled apart:
 *
 *     dx*dx*ry*ry + dy*dy*rx*rx <= rx*rx*ry*ry        (route (a), the one used)
 *
 * Both sides are evaluated in `int64_t`. Divide the inequality through by
 * rx*rx*ry*ry and it is (dx/rx)^2 + (dy/ry)^2 <= 1; at rx == ry == r it is
 * EXACTLY dx*dx + dy*dy <= r*r, because both sides carry the same positive
 * factor r*r. So the set of accepted offsets is identical, the largest dx per
 * row is identical, and this file reproduces c_disc pixel for pixel at
 * rx == ry. That is the hard requirement and the reason for this route: an
 * incremental span walk (route (b)) would need a second derivation of the
 * per-row advance (two accumulating error terms, one per radius) and the one
 * thing it could NOT promise is bit-parity with prims_disc.c's carried
 * gfx_disc_halfspan. Two circle rules in one rasteriser is the drift this
 * workspace keeps paying for, so the ellipse takes the form that provably
 * cannot introduce one.
 *
 * Cost model matches c_disc: the half-span is CARRIED across rows (the maximum
 * dx is unimodal in |dy|, peaking at dy == 0), so the walk is amortised O(1)
 * per row and O(ry + rx) per draw, and each row is emitted as one exact span
 * [cx-dx, cx+dx] through the shared c_fill_span writer. A SOLID paint or an
 * axis-1 gradient (constant across a row) therefore resolves once per row;
 * PATTERN and an axis-0 gradient resolve per pixel. The lattice, the dirty
 * record and the touched count are the ones every other verb produces.
 *
 * Integer-only, allocation-free, freestanding: no float, no heap, no clock
 * (kin-engines/AGENTS.md §2). Every derivative is computed in 64 bits because
 * the ILP32 target makes `long` 32-bit, exactly as prims_disc.c does.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* Both radii share the disc's shipped ceiling. It is not a taste: the predicate
 * multiplies four radius-sized quantities, so the ceiling is what keeps every
 * product far inside `int64_t` — at 512 a term is at most
 * 512^2 * 512^2 = 2^36, and even the sum of both sides stays under 2^37. The
 * wire's u16 radius can therefore name a value this verb refuses (r > 512
 * draws nothing, exactly like c_disc/C_RING_MAX_R), and the executor passes it
 * through instead of clamping in a second place. */
#define C_ELLIPSE_MAX_R 512

/* Does offset (dx, dy) lie inside the ellipse? `dx2_ry2` is dx*dx*ry*ry,
 * `dy2_rx2` is dy*dy*rx*rx, `rhs` is rx*rx*ry*ry — precomputed in 64 bits so
 * the per-candidate test is two multiplies and one add. */
static int c_ellipse_fits(int64_t dx2_ry2, int64_t dy2_rx2, int64_t rhs) {
  return (dx2_ry2 + dy2_rx2) <= rhs;
}

/* The per-row half-span: leave in `*dx` the largest dx >= 0 with
 * dx*dx*ry*ry + dy*dy*rx*rx <= rx*rx*ry*ry.
 *
 * The accepted set in dx is the downward-closed interval [0, D] (the left side
 * grows with dx), so the two walks below converge on exactly D from ANY
 * starting point: increment while the next candidate still fits, then
 * decrement while the current one does not. `dx == 0` always fits (|dy| <= ry
 * makes dy*dy*rx*rx <= rx*rx*ry*ry), so the decrement terminates.
 *
 * `*dx` is carried across rows by the caller: D is unimodal in |dy| (0 at
 * dy == -ry, rising to rx at dy == 0, then falling), so the two loops together
 * move `*dx` a total of at most 2*rx over a whole draw. Correctness does not
 * depend on that — only the cost does. */
static void c_ellipse_halfspan(int dy, int64_t rx2, int64_t ry2, int64_t rhs,
                               int *dx) {
  const int64_t dy2_rx2 = (int64_t)dy * dy * rx2;
  while (c_ellipse_fits((int64_t)(*dx + 1) * (*dx + 1) * ry2, dy2_rx2, rhs))
    (*dx)++;
  while (!c_ellipse_fits((int64_t)(*dx) * (*dx) * ry2, dy2_rx2, rhs))
    (*dx)--;
}

void c_ellipse(lk_ccanvas *c, int cx, int cy, int rx, int ry, lk_cpaint p) {
  int64_t rx2;
  int64_t ry2;
  int64_t rhs;
  int dx = 0; /* carried across rows; D(dy) is unimodal, so this converges */

  if (c == 0)
    return;
  c_op_begin(c);
  /* One ceiling for both radii, and it is the disc's: an ellipse is not a
   * second kind of thing to bound. */
  if (rx < 0 || rx > C_ELLIPSE_MAX_R || ry < 0 || ry > C_ELLIPSE_MAX_R)
    return;
  /* A ZERO radius draws NOTHING, and this guard is load-bearing rather than
   * tidy. At ry == 0 the right-hand side rx*rx*ry*ry is 0 and the dy term
   * vanishes with it (dy == 0 is the only row), so the predicate degenerates
   * to 0 <= 0 for EVERY dx: the half-span walk would run away. At rx == 0 the
   * same happens mirrored, one row of unbounded width. So the degenerate axis
   * is refused up front, which is also the honest answer — an ellipse with no
   * extent has no interior.
   *
   * Note the ONE place this differs from c_disc: c_disc(0) draws a single
   * pixel (its dx == dy == 0 term is `0 <= 0`), and this verb at rx == ry == 0
   * draws nothing. That is deliberate and it is the wire's contract (opcode
   * 77's row: "rx 0 or ry 0 draws nothing"), because a caller asking for an
   * axis of zero length is asking for a shape with no area, while a
   * radius-0 disc is the lattice's own unit pixel. Every radius >= 1 is
   * byte-identical to c_disc at rx == ry; 0 is the documented exception, and
   * the gate asserts both halves of it. */
  if (rx == 0 || ry == 0)
    return;
  /* TEXEL resolves only through c_blit — the same rejection c_disc makes, at
   * the same point, so the two verbs cannot disagree about what a paint may
   * be. */
  if (p.kind == LK_CTEXEL)
    return;

  rx2 = (int64_t)rx * rx;
  ry2 = (int64_t)ry * ry;
  rhs = rx2 * ry2;
  for (int dy = -ry; dy <= ry; dy++) {
    /* THE scaled lattice predicate — at rx == ry this leaves exactly the dx
     * prims_disc.c's gfx_disc_halfspan leaves for the same row. */
    c_ellipse_halfspan(dy, rx2, ry2, rhs, &dx);
    /* Derived coordinates are 64-bit for the same reason c_disc's are (ILP32
     * `long` is 32-bit, so `cy + dy` would be signed-overflow UB for a centre
     * near INT_MAX/INT_MIN). A row outside the canvas box is dropped by the
     * writer anyway, so skipping it moves no pixel, no dirty bit and no
     * touched count. */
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
