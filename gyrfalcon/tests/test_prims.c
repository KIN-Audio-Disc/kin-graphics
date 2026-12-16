/* test_prims.c — gate `prim-coverage`.
 *
 * Claims gated here, quoted from the authority:
 *
 *  1. gyrfalcon_color.h `c_triangle` — "WINDING-AGNOSTIC: the vertices are
 *     normalised to one signed area first, so either vertex order paints the
 *     same pixels." All six vertex orders of an asymmetric triangle are drawn
 *     and their work buffers compared byte for byte.
 *
 *  2. gyrfalcon_color.h `c_triangle` — "Covered pixels follow the TOP-LEFT
 *     fill rule ... of an edge and its reverse exactly one is inclusive. Two
 *     triangles that share an edge therefore tile a quad with no seam and with
 *     no pixel composited twice." Executed, not restated: a quad is built from
 *     two triangles sharing a diagonal, drawn with HALF-ALPHA ink on black so
 *     a double composite would read 192 instead of 128, and the union is
 *     compared against the plain rect the two triangles tile. The count is
 *     also conserved (touched(T1) + touched(T2) == painted(union)), which is
 *     the seam property stated arithmetically.
 *
 *  3. gyrfalcon_color.h `c_triangle` — "A zero-area triangle (three collinear
 *     points, or two vertices coincident) draws nothing".
 *
 *  4. gyrfalcon_color.h `c_round_rect` — "a TRUE rounded rect, not a rect+disc
 *     decomposition. Each corner row is inset by the same integer disc
 *     predicate `c_disc` fills ... so a radius-r corner and a radius-r disc
 *     cannot disagree about a pixel." Every corner pixel of r = 1..20 is
 *     compared against the arithmetic lattice oracle dx²+dy² <= r², and one
 *     radius is compared against `c_disc` painted on its own canvas. The same
 *     section proves the corner actually CLIPS: a pixel a plain rect draws is
 *     gone.
 *
 *  5. gyrfalcon_color.h `c_round_rect` — "`r <= 0` is the plain rect (`c_rect`,
 *     byte-identical); `r` is clamped to `min(w,h)/2`". Hash-compared, and the
 *     clamp is compared against the already-clamped call. At `r ==
 *     min(w,h)/2` a square therefore IS the lattice disc, which is also
 *     asserted.
 *
 *  6. gyrfalcon_color.h `c_triangle`/`c_round_rect`, and AGENTS.md §2 — the
 *     paint dispatch is invisible: SOLID and an axis-1 gradient resolve once
 *     per row through c_fill_span, PATTERN and an axis-0 gradient per pixel, so
 *     a shape drawn with any of the four paints is the same accepted set. The
 *     tiled quad is drawn with all four and compared against the plain rect
 *     drawn with the same paint (a pattern and an axis-0 gradient are functions
 *     of the absolute pixel), which is what proves the row path kept the
 *     per-pixel resolve honest.
 *
 *  7. AGENTS.md §2 / audit §5.3 — integer math with no signed overflow, and the
 *     prims_rect.c bound discipline: an absurd coordinate yields no pixel, no
 *     dirty line, no touched count and no byte of `work`, and a TEXEL paint
 *     draws nothing (it resolves only through c_blit). The `host-debug` preset
 *     compiles this file with -fsanitize=undefined -fno-sanitize-recover=undefined,
 *     so a reintroduced signed overflow in either verb aborts the gate.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gate.h"
#include "gyrfalcon_color.h"

#include <limits.h>

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];

static lk_rgba rgba8(int r, int g, int b, int a) {
  lk_rgba o;
  o.r = (uint8_t)r;
  o.g = (uint8_t)g;
  o.b = (uint8_t)b;
  o.a = (uint8_t)a;
  return o;
}

static void fresh(lk_ccanvas *c) {
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    g_work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    g_fb[i] = 0;
  c_init(c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

static int ink(const lk_ccanvas *c, int x, int y) {
  if (x < 0 || y < 0 || x >= c->w || y >= c->h)
    return 0;
  return c->work[((size_t)y * (size_t)c->stride + (size_t)x) * 3u] != 0u;
}

/* Count working pixels that are no longer black. */
static int painted(const lk_ccanvas *c) {
  int n = 0;
  for (int y = 0; y < c->h; y++)
    for (int x = 0; x < c->w; x++)
      if (ink(c, x, y))
        n++;
  return n;
}

/* The red channel of one working pixel (0 when off-canvas). */
static int red(const lk_ccanvas *c, int x, int y) {
  if (x < 0 || y < 0 || x >= c->w || y >= c->h)
    return 0;
  return c->work[((size_t)y * (size_t)c->stride + (size_t)x) * 3u];
}

static uint64_t frame_hash(void) {
  return gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES);
}

int main(void) {
  lk_ccanvas c;
  const lk_rgba white = rgba8(255, 255, 255, 255);
  const lk_rgba half = rgba8(255, 255, 255, 128);

  /* ---- 1. winding invariance: all six vertex orders agree -------------- */
  {
    static const int vx[3] = {20, 200, 70};
    static const int vy[3] = {30, 50, 190};
    static const int order[6][3] = {
        {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    uint64_t ref = 0;
    int ref_touched = 0;

    for (int i = 0; i < 6; i++) {
      fresh(&c);
      c_triangle(&c, vx[order[i][0]], vy[order[i][0]], vx[order[i][1]],
                 vy[order[i][1]], vx[order[i][2]], vy[order[i][2]],
                 lk_cpaint_solid(white));
      if (i == 0) {
        ref = frame_hash();
        ref_touched = c.touched_pixels;
        CHECK(ref_touched > 10000,
              "the winding test triangle is large enough to be meaningful");
      } else {
        CHECK(c.touched_pixels == ref_touched,
              "gyrfalcon_color.h: c_triangle is winding-agnostic — every "
              "vertex order accepts the same number of pixels");
        CHECK(frame_hash() == ref,
              "gyrfalcon_color.h: every vertex order paints the SAME pixels, "
              "not merely the same count");
      }
    }
    CHECK(c.gfx_ops == 1, "a triangle is exactly one counted op");
  }

  /* ---- 2. degenerate triangles draw nothing ---------------------------- */
  {
    uint64_t empty;

    fresh(&c);
    empty = frame_hash(); /* a zeroed working buffer */
    c_triangle(&c, 20, 40, 100, 40, 60, 40, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0,
          "gyrfalcon_color.h: three collinear points draw nothing");
    CHECK(frame_hash() == empty,
          "a collinear triangle writes no byte of the working buffer");

    fresh(&c);
    c_triangle(&c, 50, 50, 50, 50, 120, 190, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0,
          "a triangle with two coincident vertices has no area and draws "
          "nothing");
    CHECK(frame_hash() == empty, "a coincident-vertex triangle writes nothing");

    fresh(&c);
    c_triangle(&c, 30, 30, 90, 90, 120, 120, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0,
          "a third collinear triple (a diagonal run) draws nothing either");

    /* TEXEL resolves only through c_blit: no verb plots it. */
    fresh(&c);
    {
      static const lk_rgba pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
      c_triangle(&c, 30, 30, 120, 40, 70, 150, lk_cpaint_texel(pal, 1, 0, 0));
      CHECK(c.touched_pixels == 0, "a TEXEL paint draws no triangle");
    }
  }

  /* ---- 3. the top-left rule: two triangles tile a quad exactly once ---- */
  {
    const int qx = 10, qy = 10, qw = 50, qh = 50;
    int t1, t2, both;
    uint64_t two;

    /* The diagonal is (qx,qy) -> (qx+qw-1, qy+qh-1); the quad is split into
     * the upper-right and lower-left halves. */
    fresh(&c);
    c_triangle(&c, qx, qy, qx + qw - 1, qy, qx + qw - 1, qy + qh - 1,
               lk_cpaint_solid(white));
    t1 = painted(&c);
    fresh(&c);
    c_triangle(&c, qx, qy, qx + qw - 1, qy + qh - 1, qx, qy + qh - 1,
               lk_cpaint_solid(white));
    t2 = painted(&c);
    CHECK(t1 > 0 && t2 > 0, "both halves of the quad draw pixels");

    /* Half-alpha ink on black: one composite is 128, two would be 192. */
    fresh(&c);
    c_triangle(&c, qx, qy, qx + qw - 1, qy, qx + qw - 1, qy + qh - 1,
               lk_cpaint_solid(half));
    c_triangle(&c, qx, qy, qx + qw - 1, qy + qh - 1, qx, qy + qh - 1,
               lk_cpaint_solid(half));
    both = painted(&c);
    CHECK(both == t1 + t2,
          "gyrfalcon_color.h: touched(T1) + touched(T2) == the union's pixel "
          "count — no pixel is drawn by both triangles (the top-left rule)");
    {
      int doubled = 0;
      int not_single = 0;
      for (int y = 0; y < c.h; y++) {
        for (int x = 0; x < c.w; x++) {
          int v = red(&c, x, y);
          if (v == 0)
            continue;
          if (v == 192)
            doubled++;
          if (v != 128)
            not_single++;
        }
      }
      CHECK(doubled == 0,
            "gyrfalcon_color.h: the shared diagonal composites no pixel twice");
      CHECK(not_single == 0,
            "every painted pixel is exactly one half-alpha composite");
    }

    /* The tiled quad is exactly the plain rect the top-left rule carves out of
     * it: rows qy..qy+qh-2 and columns qx+1..qx+qw-1 (the exclusive left edge
     * and the exclusive bottom row are the documented cost of the rule).
     * Comparing the whole buffer proves coverage AND absence of a seam in one
     * assertion, which the count above cannot do on its own. */
    fresh(&c);
    c_triangle(&c, qx, qy, qx + qw - 1, qy, qx + qw - 1, qy + qh - 1,
               lk_cpaint_solid(white));
    c_triangle(&c, qx, qy, qx + qw - 1, qy + qh - 1, qx, qy + qh - 1,
               lk_cpaint_solid(white));
    two = frame_hash();
    fresh(&c);
    c_rect(&c, qx + 1, qy, qw - 1, qh - 1, lk_cpaint_solid(white));
    CHECK(frame_hash() == two,
          "the two-triangle quad IS the rect the top-left rule carves out of "
          "it — complete coverage across the shared diagonal, no seam");
  }

  /* ---- 4. the paint dispatch does not move the accepted set ------------ */
  {
    const int qx = 10, qy = 10, qw = 50, qh = 50;
    lk_cpaint paints[4];
    paints[0] = lk_cpaint_gradient(white, rgba8(0, 0, 0, 255), 0);
    paints[1] = lk_cpaint_gradient(white, rgba8(0, 0, 0, 255), 1);
    paints[2] = lk_cpaint_pattern(white, 0);
    paints[3] = lk_cpaint_pattern(white, 1);

    for (int i = 0; i < 4; i++) {
      uint64_t want;
      fresh(&c);
      c_rect(&c, qx + 1, qy, qw - 1, qh - 1, paints[i]);
      want = frame_hash();
      fresh(&c);
      c_triangle(&c, qx, qy, qx + qw - 1, qy, qx + qw - 1, qy + qh - 1,
                 paints[i]);
      c_triangle(&c, qx, qy, qx + qw - 1, qy + qh - 1, qx, qy + qh - 1,
                 paints[i]);
      CHECK(frame_hash() == want,
            "gyrfalcon_color.h: SOLID, both gradient axes and both patterns "
            "resolve at the same pixel through c_fill_span or c_plot — a "
            "tiled quad is the rect whatever the paint");
    }
  }

  /* ---- 5. a rounded corner is the c_disc lattice, and it clips --------- */
  {
    const int bx = 60, by = 60, bw = 80, bh = 80;

    /* A pixel the plain rect draws, at the very corner, is gone. */
    fresh(&c);
    c_rect(&c, bx, by, bw, bh, lk_cpaint_solid(white));
    CHECK(ink(&c, bx, by) && ink(&c, bx + bw - 1, by) &&
              ink(&c, bx, by + bh - 1) && ink(&c, bx + bw - 1, by + bh - 1),
          "the plain rect does draw all four corner pixels (the guard)");
    fresh(&c);
    c_round_rect(&c, bx, by, bw, bh, 10, lk_cpaint_solid(white));
    CHECK(!ink(&c, bx, by), "gyrfalcon_color.h: c_round_rect clips the "
                            "top-left corner pixel a plain rect draws");
    CHECK(!ink(&c, bx + bw - 1, by), "and the top-right one");
    CHECK(!ink(&c, bx, by + bh - 1), "and the bottom-left one");
    CHECK(!ink(&c, bx + bw - 1, by + bh - 1), "and the bottom-right one");
    /* Row 0 spans exactly the flat edge [x+r, x+w-r). */
    CHECK(ink(&c, bx + 10, by) && ink(&c, bx + bw - 11, by),
          "gyrfalcon_color.h: row 0 spans exactly the flat edge [x+r, x+w-r)");
    CHECK(ink(&c, bx, by + bh / 2) && ink(&c, bx + bw - 1, by + bh / 2),
          "the middle rows carry no inset: the straight edges are full width");

    /* Every corner pixel for r = 1..20 is the arithmetic lattice predicate. */
    {
      int mismatches = 0;
      for (int r = 1; r <= 20; r++) {
        fresh(&c);
        c_round_rect(&c, bx, by, bw, bh, r, lk_cpaint_solid(white));
        for (int y = by; y < by + r; y++) {
          for (int x = bx; x < bx + r; x++) {
            int dx = x - (bx + r);
            int dy = y - (by + r);
            int want = (dx * dx + dy * dy <= r * r);
            if (ink(&c, x, y) != want)
              mismatches++;
          }
        }
        for (int y = by + bh - r; y < by + bh; y++) {
          for (int x = bx + bw - r; x < bx + bw; x++) {
            int dx = x - (bx + bw - 1 - r);
            int dy = y - (by + bh - 1 - r);
            int want = (dx * dx + dy * dy <= r * r);
            if (ink(&c, x, y) != want)
              mismatches++;
          }
        }
      }
      CHECK(mismatches == 0,
            "gyrfalcon_color.h: every corner pixel of r = 1..20 is the integer "
            "lattice dx*dx + dy*dy <= r*r that c_disc fills");
    }

    /* Cross-check against c_disc itself. A square whose side is 2r+1 is the
     * disc exactly — pixel for pixel, not an approximation of it, because the
     * corner rows ARE the disc's rows. (An even-sided square has no middle row
     * to share, so it is the disc minus that one row; the radius clamp is a
     * fit rule, not a claim that every clamp is a disc.) */
    {
      const int cr = 20;
      const int cs = 2 * cr + 1;
      uint64_t round_hash;
      fresh(&c);
      c_round_rect(&c, bx, by, cs, cs, cr, lk_cpaint_solid(white));
      round_hash = frame_hash();
      CHECK(c.touched_pixels > 1000, "the disc-equivalent square draws");
      fresh(&c);
      c_disc(&c, bx + cr, by + cr, cr, lk_cpaint_solid(white));
      CHECK(frame_hash() == round_hash,
            "gyrfalcon_color.h: a (2r+1) square at r = min(w,h)/2 IS the "
            "c_disc lattice — a radius-r corner cannot disagree with a "
            "radius-r disc");
      /* And the clamped odd square still goes through the clamp path. */
      fresh(&c);
      c_round_rect(&c, bx, by, cs, cs, INT_MAX, lk_cpaint_solid(white));
      CHECK(frame_hash() == round_hash,
            "an INT_MAX radius on that square clamps to exactly the same "
            "pixels, i.e. to r = min(w,h)/2 = 20");
    }
  }

  /* ---- 6. r <= 0 is the plain rect, and r is clamped ------------------- */
  {
    static const struct {
      int x, y, w, h;
    } boxes[3] = {{20, 30, 60, 40}, {-15, -20, 100, 90}, {120, 120, 40, 40}};
    lk_cpaint paints[2];

    paints[0] = lk_cpaint_solid(white);
    paints[1] = lk_cpaint_pattern(white, 0);

    for (int b = 0; b < 3; b++) {
      for (int i = 0; i < 2; i++) {
        uint64_t rect_hash;
        fresh(&c);
        c_rect(&c, boxes[b].x, boxes[b].y, boxes[b].w, boxes[b].h, paints[i]);
        rect_hash = frame_hash();
        fresh(&c);
        c_round_rect(&c, boxes[b].x, boxes[b].y, boxes[b].w, boxes[b].h, 0,
                     paints[i]);
        CHECK(frame_hash() == rect_hash,
              "gyrfalcon_color.h: r = 0 is byte-identical to c_rect");
        fresh(&c);
        c_round_rect(&c, boxes[b].x, boxes[b].y, boxes[b].w, boxes[b].h, -7,
                     paints[i]);
        CHECK(frame_hash() == rect_hash,
              "gyrfalcon_color.h: a negative radius is byte-identical to "
              "c_rect too");
      }
    }

    /* Clamp: a radius past min(w,h)/2 draws the clamped shape, not nothing
     * and not a bigger one. */
    {
      uint64_t clamped;
      fresh(&c);
      c_round_rect(&c, 60, 60, 80, 40, 20, lk_cpaint_solid(white));
      clamped = frame_hash();
      fresh(&c);
      c_round_rect(&c, 60, 60, 80, 40, 5000, lk_cpaint_solid(white));
      CHECK(frame_hash() == clamped,
            "gyrfalcon_color.h: r is clamped to min(w,h)/2 (here 20)");
      fresh(&c);
      c_round_rect(&c, 60, 60, 80, 40, INT_MAX, lk_cpaint_solid(white));
      CHECK(frame_hash() == clamped,
            "an INT_MAX radius clamps to the same shape (no overflow, no "
            "empty draw)");
    }

    /* A box one pixel thin clamps the radius to 0: still the plain rect, and
     * still terminates (the corner walk is never entered with r == 0). */
    {
      static const struct {
        int x, y, w, h, r;
      } thin[3] = {{100, 100, 1, 40, 5}, {100, 100, 40, 1, 5},
                   {100, 100, 1, 1, 3}};
      for (int i = 0; i < 3; i++) {
        uint64_t thin_rect;
        fresh(&c);
        c_rect(&c, thin[i].x, thin[i].y, thin[i].w, thin[i].h,
               lk_cpaint_solid(white));
        thin_rect = frame_hash();
        fresh(&c);
        c_round_rect(&c, thin[i].x, thin[i].y, thin[i].w, thin[i].h,
                     thin[i].r, lk_cpaint_solid(white));
        CHECK(frame_hash() == thin_rect,
              "a box thinner than 2 pixels clamps r to 0 and draws the plain "
              "rect (no corner walk, no hang)");
      }
    }

    /* TEXEL resolves only through c_blit. */
    fresh(&c);
    {
      static const lk_rgba pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
      c_round_rect(&c, 40, 40, 60, 60, 8, lk_cpaint_texel(pal, 1, 0, 0));
      CHECK(c.touched_pixels == 0, "a TEXEL paint draws no rounded rect");
    }
  }

  /* ---- 7. absurd geometry: no pixel, no cost, no byte ------------------ */
  {
#define EXTREME_CASE(what, call)                                               \
    do {                                                                       \
      int changed = 0;                                                         \
      fresh(&c);                                                               \
      for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)                            \
        g_work[i] = 0xA5u;                                                     \
      call;                                                                    \
      CHECK(c.touched_pixels == 0,                                             \
            what ": an absurd-coordinate draw accepts no pixel");              \
      CHECK(c.gfx_ops == 1, what ": it is still exactly one counted op");      \
      CHECK(c_dirty_lines(&c) == 0, what ": it records no dirty line");        \
      for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)                            \
        if (g_work[i] != 0xA5u)                                                \
          changed++;                                                           \
      CHECK(changed == 0, what ": the working buffer is untouched");           \
    } while (0)

    EXTREME_CASE("c_triangle INT_MAX",
                 c_triangle(&c, INT_MAX, INT_MAX, INT_MAX - 20, INT_MAX,
                            INT_MAX - 10, INT_MAX - 30,
                            lk_cpaint_solid(white)));
    EXTREME_CASE("c_triangle INT_MIN",
                 c_triangle(&c, INT_MIN, INT_MIN, INT_MIN + 20, INT_MIN,
                            INT_MIN + 10, INT_MIN + 30,
                            lk_cpaint_solid(white)));
    EXTREME_CASE("c_triangle spanning the int range",
                 c_triangle(&c, INT_MIN, INT_MIN, INT_MAX, INT_MAX, INT_MIN,
                            INT_MAX, lk_cpaint_solid(white)));
    EXTREME_CASE("c_triangle INT_MAX/INT_MIN mixed",
                 c_triangle(&c, INT_MAX, INT_MIN, INT_MIN, INT_MAX, INT_MAX,
                            INT_MAX, lk_cpaint_gradient(white, white, 0)));
    EXTREME_CASE("c_round_rect INT_MAX",
                 c_round_rect(&c, INT_MAX, INT_MAX, 40, 40, 8,
                              lk_cpaint_solid(white)));
    EXTREME_CASE("c_round_rect INT_MIN",
                 c_round_rect(&c, INT_MIN, INT_MIN, 40, 40, 8,
                              lk_cpaint_solid(white)));
    EXTREME_CASE("c_round_rect INT_MIN + INT_MAX radius",
                 c_round_rect(&c, INT_MIN, INT_MIN, 40, 40, INT_MAX,
                              lk_cpaint_pattern(white, 0)));
#undef EXTREME_CASE
  }

  /* ---- 8. the two verbs agree with the rect/triangle bounds discipline -- */
  {
    /* Past C_RECT_MAX_SIDE the rect no-ops; the rounded rect inherits that,
     * and the triangle has the same ceiling on its bounding box. */
    fresh(&c);
    c_rect(&c, 0, 0, 2000, 2000, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0, "a rect past the side ceiling no-ops (guard)");
    fresh(&c);
    c_round_rect(&c, 0, 0, 2000, 2000, 20, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0,
          "a rounded rect past the side ceiling no-ops like the rect");
    fresh(&c);
    c_triangle(&c, 0, 0, 2000, 0, 1000, 2000, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 0,
          "a triangle whose bounding box is past the side ceiling no-ops "
          "rather than walking 2000 rows");

    /* A triangle larger than the canvas (but inside the ceiling) is clipped,
     * not rejected: the bbox bound is not a "fits on screen" test. */
    fresh(&c);
    c_triangle(&c, -200, 120, 440, -200, 440, 440, lk_cpaint_solid(white));
    CHECK(c.touched_pixels > 10000,
          "a triangle larger than the canvas fills the visible part (the "
          "ceiling bounds the bbox, not the geometry)");
  }

  return gate_finish("prim-coverage");
}
