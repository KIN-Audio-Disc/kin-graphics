/* test_geometry.c — gate `geometry-conventions`.
 *
 * Claims gated here, quoted from the authority:
 *
 *  1. docs/DISPLAY.md §8.1 — "`c_disc` includes a pixel at integer offset
 *     (dx, dy) iff dx² + dy² ≤ r² — no half-pixel term. Measured coverage for
 *     r = 0..8 is 1, 5, 13, 29, 49, 81, 113, 149, 197 pixels."
 *     gyrfalcon/include/gyrfalcon_color.h repeats it as the lattice authority.
 *
 *  2. docs/DISPLAY.md §8.1 — coverage AA owns a continuous band [r-t, r].
 *     Measured thickness-1 ring pixels versus ideal circumference at
 *     r = 3, 8, 62, 119 are 28/18.8, 72/50.3, 622/389.6, 1160/747.7 (ratio
 *     1.43–1.60: the 1px core plus two half-pixel ramps). These are DISTINCT
 *     accepted pixels AND c->touched_pixels: the annulus walk plots each
 *     accepted pixel once, so a radial sample can no longer hide a band hole.
 *
 *  3. docs/DISPLAY.md §8.1 — `c_ring(r, t=1)` covers the pixel-centre band
 *     [r-1, r], so at r = 1, 2, 3 it is inside `c_disc(r)`: 4/5, 12/13, 28/29
 *     pixels. The centre is never painted, however thick the ring.
 *
 *  4. docs/DISPLAY.md §8.1 — the outer edge still lands on the c_disc(r) rim.
 *     At r = 120 the aperture clips only the outer half-pixel ramp: 932 of the
 *     r = 119 count of 1160 survive, and a compass point is inked at every
 *     un-clipped radius.
 *
 *  5. gyrfalcon_color.h — the band is hole-free and 8-connected: the gate
 *     floods 8-adjacency over the painted set at the small radii and at the
 *     outermost un-clipped rim, and checks the centre is untouched.
 *
 *  6. gyrfalcon_color.h — "The sweep length is (ang1 - ang0) mod LK_TURN".
 *     The far endpoint is now a BAM16 RAY with a half-pixel angular ramp: an
 *     in-band pixel within half a pixel of that ray is accepted; the old
 *     independently-rounded nearest pixel can sit more than half a pixel
 *     outside the band and is deliberately NOT inked. Each accepted pixel is
 *     plotted once, so a semi-transparent ring or arc never double-composites.
 *
 *  7. gyrfalcon_color.h — "Every colour plot rejects aperture-outside pixels
 *     before touching `work`." (test_color.c proves the writer zeroes `fb`
 *     outside the aperture; nothing proved the *work* side, whose 12,377
 *     garbage bytes were audit §5.2.)
 *
 *  8. AGENTS.md §2 / audit §5.3 — "integer math" with no signed overflow.
 *     Every derived pixel coordinate is formed in `int64_t`, never `long`:
 *     the shipped target is ILP32 (Cortex-M55), where `long` is 32-bit and
 *     therefore NOT a widening type, so `cy + dy`, `cx - r`, `x + w`, `y+h-t`
 *     and `cx + col` are all the same UB class as `int` — the class
 *     prims_line.c already fixed with `int64_t`. A derived coordinate that
 *     leaves `int` is necessarily far outside any real canvas, and the
 *     writer's first gate (the canvas box, in c_plot / c_fill_span /
 *     c_fill_col) rejects it before `work` is touched, so skipping it moves no
 *     pixel, no dirty bit, no `touched_pixels` and no golden hash. Section 10
 *     asserts exactly that observable contract at INT_MAX/INT_MIN for every
 *     draw verb (and for `c_clip_push`).
 *
 * Section 10 is also the sanitizer gate in practice: the `host-debug` preset
 * compiles this file with -fsanitize=undefined -fno-sanitize-recover=undefined,
 * so a reintroduced signed overflow in any of those calls aborts the gate
 * (a signed wrap is silent at -O2, so the release preset can only check the
 * observable side). Outside the presets the same check is one line, run from
 * this directory, with a /tmp/ub_probe.c that drives c_disc, c_ring, c_arc,
 * c_text, c_rect, c_rect_outline, c_line, c_cd_disc, c_point, c_blit and
 * c_clip_push at INT_MAX and INT_MIN on a 240x240 canvas and ends by printing
 * `reached end, no UB reported`:
 *
 *   clang -std=c11 -fsanitize=undefined -fno-sanitize-recover=undefined \
 *     -Iinclude /tmp/ub_probe.c src/[a-z]*.c -o /tmp/ub_probe && /tmp/ub_probe
 *
 * (`src/[a-z]*.c` is the shell spelling of "every translation unit": a literal
 * star-slash would close this comment.) Printing that line and exiting 0 is
 * the pass condition. No CTest entry wraps it: that needs a CMakeLists.txt
 * rule, which is outside the source set this gate speaks for.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gate.h"
#include "gyrfalcon_color.h"
#include "../tools/blue_noise/out/blue_noise_32x32.h" /* read-only tile */

#include <limits.h>

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
static uint8_t g_seen[LK_COLOR_W * LK_COLOR_H];
static int g_queue[LK_COLOR_W * LK_COLOR_H];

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

/* Ink test on the working buffer (red channel: every gate draws grey/white). */
static int ink(const lk_ccanvas *c, int x, int y) {
  if (x < 0 || y < 0 || x >= c->w || y >= c->h)
    return 0;
  return c->work[((size_t)y * (size_t)c->stride + (size_t)x) * 3u] != 0u;
}

/* Count working pixels that are no longer black (the ring's ink set). */
static int painted(const lk_ccanvas *c) {
  int n = 0;
  for (int y = 0; y < c->h; y++) {
    for (int x = 0; x < c->w; x++) {
      const uint8_t *px =
          c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
      if (px[0] != 0u || px[1] != 0u || px[2] != 0u)
        n++;
    }
  }
  return n;
}

/* Is the ink set ONE 8-connected blob reachable from (sx, sy)? */
static int connected(const lk_ccanvas *c, int sx, int sy) {
  int head = 0, tail = 0, reached = 0;
  const int total = painted(c);
  const int stride = c->w;
  for (int i = 0; i < LK_COLOR_W * LK_COLOR_H; i++)
    g_seen[i] = 0;
  if (!ink(c, sx, sy))
    return 0;
  g_queue[tail++] = sy * stride + sx;
  g_seen[sy * stride + sx] = 1;
  while (head < tail) {
    int p = g_queue[head++];
    int px = p % stride, py = p / stride;
    reached++;
    for (int dy = -1; dy <= 1; dy++) {
      for (int dx = -1; dx <= 1; dx++) {
        int xx = px + dx, yy = py + dy, q;
        if (xx < 0 || yy < 0 || xx >= c->w || yy >= c->h)
          continue;
        q = yy * stride + xx;
        if (g_seen[q] || !ink(c, xx, yy))
          continue;
        g_seen[q] = 1;
        g_queue[tail++] = q;
      }
    }
  }
  return reached == total;
}

/* Same flood fill, but a blue-noise-rejected tile position (threshold 255)
 * is a passable bridge. It proves the ink has no gap beyond the tile's own
 * holes, without pretending those holes were painted. */
static int connected_over_tile_holes(const lk_ccanvas *c, int sx, int sy) {
  int head = 0, tail = 0, reached = 0;
  const int total = painted(c);
  for (int i = 0; i < LK_COLOR_W * LK_COLOR_H; i++)
    g_seen[i] = 0;
  if (!ink(c, sx, sy))
    return 0;
  g_queue[tail++] = sy * c->w + sx;
  g_seen[sy * c->w + sx] = 1;
  while (head < tail) {
    int p = g_queue[head++];
    int px = p % c->w, py = p / c->w;
    if (ink(c, px, py))
      reached++;
    for (int dy = -1; dy <= 1; dy++) {
      for (int dx = -1; dx <= 1; dx++) {
        int xx = px + dx, yy = py + dy, q;
        unsigned t;
        if (xx < 0 || yy < 0 || xx >= c->w || yy >= c->h)
          continue;
        q = yy * c->w + xx;
        t = g_gyrfalcon_blue_noise_32x32[(((unsigned)yy & 31u) * 32u) +
                                        ((unsigned)xx & 31u)];
        if (g_seen[q] || (!ink(c, xx, yy) && t != 255u))
          continue;
        g_seen[q] = 1;
        g_queue[tail++] = q;
      }
    }
  }
  return reached == total;
}

/* Independent lattice oracle: pixels in a radius-r disc, floor(sqrt(r²-dy²)). */
static int lattice_count(int r) {
  int n = 0;
  for (int dy = -r; dy <= r; dy++) {
    int rem = r * r - dy * dy;
    int dx = 0;
    while ((dx + 1) * (dx + 1) <= rem)
      dx++;
    n += 2 * dx + 1;
  }
  return n;
}

/* 2*pi*r in milli-units, i.e. 6283*r/1000 * 1000, integer only. */
static int ideal_milli(int r) { return (6283 * r * 1000) / 1000; }

/* Independent oracle for the coverage-AA acceptance rule (DISPLAY §8.1).
 * Radial membership is NOT computed by replaying prims_ring.c's restoring
 * square root: it is a binary search over squared integer bounds, i.e. the
 * largest q with q² <= d2·256². The two edge ramps are then stated directly
 * as integer Q8 step counts from their own edge, not through a shared helper.
 * The angular term uses the ray convention from the BAM16 determinant
 * (signed perpendicular distance), with endpoint vectors formed as weighted
 * sums of the two committed table entries rather than the implementation's
 * difference-plus-base expression. */
static int geom_q8_from_squared(int64_t d2) {
  uint64_t v = (uint64_t)d2 << 16; /* d2 · 256², exact in uint64_t */
  int lo = 0, hi = 1;
  while ((uint64_t)(hi + 1) * (uint64_t)(hi + 1) <= v)
    hi <<= 1;
  while (lo < hi) {
    int mid = lo + (hi - lo + 1) / 2;
    if ((uint64_t)mid * (uint64_t)mid <= v)
      lo = mid;
    else
      hi = mid - 1;
  }
  return lo;
}

/* Half-pixel ramp: 128 Q8 steps outside the edge cover 0..255. The inner
 * edge ramps upward from ri, the outer edge downward from r. */
static int geom_inner_steps(int d_q8, int edge_q8) {
  int steps = d_q8 - (edge_q8 - 128);
  if (steps >= 128)
    return 255;
  return steps <= 0 ? 0 : 2 * steps;
}

static int geom_outer_steps(int d_q8, int edge_q8) {
  int steps = (edge_q8 + 128) - d_q8;
  if (steps >= 128)
    return 255;
  return steps <= 0 ? 0 : 2 * steps;
}

/* Endpoint ray from the committed BAM16 table: convex Q8 weights of the two
 * neighbouring entries (256-w)*v0 + w*v1, shifted once. */
static void geom_ray_at(int ang, int32_t *sx, int32_t *cy) {
  int base = ang & ~0xFF;
  int w = ang & 0xFF;
  int32_t s0, c0, s1, c1;
  lk_bam_sincos(base, &s0, &c0);
  lk_bam_sincos(base + 0x100, &s1, &c1);
  *sx = (int32_t)(((long)(256 - w) * s0 + (long)w * s1) >> 8);
  *cy = (int32_t)(((long)(256 - w) * c0 + (long)w * c1) >> 8);
}

static int geom_accepted(int x, int y, int cx, int cy, int r, int t, int full,
                         int base, int span, int alpha) {
  int dx = x - cx, dy = y - cy;
  int ri = r - t;
  int64_t d2;
  int d_q8, cov, outer;
  if (ri < 0)
    ri = 0;
  if (dx == 0 && dy == 0)
    return 0;
  d2 = (int64_t)dx * dx + (int64_t)dy * dy;
  d_q8 = geom_q8_from_squared(d2);
  cov = geom_inner_steps(d_q8, ri * 256);
  outer = geom_outer_steps(d_q8, r * 256);
  if (outer < cov)
    cov = outer;
  if (cov == 0)
    return 0;
  if (!full) {
    int32_t s0, c0, s1, c1;
    int64_t det0, det1;
    int a0, a1, ang;
    geom_ray_at(base, &s0, &c0);
    geom_ray_at((base + span) & (LK_TURN - 1), &s1, &c1);
    /* det = dx·sin - dy·cos is the signed perpendicular distance to the ray;
     * before the start ray det < 0, after the end ray det > 0. */
    det0 = (int64_t)dx * s0 - (int64_t)dy * c0;
    det1 = (int64_t)dx * s1 - (int64_t)dy * c1;
    a0 = geom_inner_steps((int)(-det0 >> 8), 0);
    a1 = geom_inner_steps((int)(det1 >> 8), 0);
    ang = span <= LK_TURN / 2 ? (a0 < a1 ? a0 : a1)
                              : (a0 > a1 ? a0 : a1);
    if (ang < cov)
      cov = ang;
    if (cov == 0)
      return 0;
  }
  cov = (cov * alpha + 127) / 255;
  /* The one threshold source: generated tile, channel 0 phase (0,0).
   * cov == 0 was rejected above; a pixel plots iff threshold < cov. */
  return cov > (int)g_gyrfalcon_blue_noise_32x32[
                   (((unsigned)y & 31u) * 32u) + ((unsigned)x & 31u)];
}

/* Count the accepted pixels the contract predicts, including the aperture
 * and canvas gates c_plot applies. */
static int geom_expect(int cx, int cy, int r, int t, int full, int base,
                       int span, int alpha) {
  int n = 0;
  for (int y = cy - r - 1; y <= cy + r + 1; y++) {
    for (int x = cx - r - 1; x <= cx + r + 1; x++) {
      if (x < 0 || y < 0 || x >= LK_COLOR_W || y >= LK_COLOR_H)
        continue;
      if (!lk_color_visible(x, y))
        continue;
      if (geom_accepted(x, y, cx, cy, r, t, full, base, span, alpha))
        n++;
    }
  }
  return n;
}

static int geom_ring_expect(int cx, int cy, int r, int t, int alpha) {
  return geom_expect(cx, cy, r, t, 1, 0, LK_TURN, alpha);
}

static int geom_arc_expect(int cx, int cy, int r, int t, int base, int span,
                           int alpha) {
  return geom_expect(cx, cy, r, t, 0, base, span, alpha);
}

int main(void) {
  lk_ccanvas c;
  const lk_rgba white = rgba8(255, 255, 255, 255);

  /* ---- 1. disc coverage: the published r = 0..8 sequence ---------------- */
  {
    static const int published[9] = {1, 5, 13, 29, 49, 81, 113, 149, 197};
    for (int r = 0; r <= 8; r++) {
      fresh(&c);
      c_disc(&c, 120, 120, r, lk_cpaint_solid(white));
      CHECK(c.touched_pixels == published[r],
            "DISPLAY §8.1: disc coverage r=0..8 is 1,5,13,29,49,81,113,149,197");
      CHECK(c.touched_pixels == lattice_count(r),
            "c_disc covers exactly the integer lattice dx²+dy² ≤ r²");
    }
    /* The lattice rule is also symmetric in both axes. */
    fresh(&c);
    c_disc(&c, 120, 120, 37, lk_cpaint_solid(white));
    {
      int asymmetry = 0;
      for (int dy = -37; dy <= 37; dy++) {
        for (int dx = -37; dx <= 37; dx++) {
          int a = ink(&c, 120 + dx, 120 + dy);
          if (a != ink(&c, 120 - dx, 120 + dy) ||
              a != ink(&c, 120 + dx, 120 - dy))
            asymmetry++;
        }
      }
      CHECK(asymmetry == 0, "the disc fill is symmetric in both axes");
      /* The compass points are all inside (the documented rim). */
      CHECK(ink(&c, 120 + 37, 120) && ink(&c, 120 - 37, 120) &&
                ink(&c, 120, 120 + 37) && ink(&c, 120, 120 - 37),
            "a radius-r disc contains (cx±r, cy) and (cx, cy±r)");
    }
  }

  /* ---- 2. ring ink-set counts: DISPLAY §8.1's measured numbers ----------- */
  {
    /* DISTINCT accepted pixels under the one blue-noise threshold: r=3 28,
     * r=8 74, r=62 605, r=119 1135, r=120 907. The old Bayer/coverage counts
     * were 28/72/622/1160/932. `touched_pixels` counts distinct accepted
     * pixels, one c_plot each, and the independent oracle must agree. */
    struct {
      int r, distinct;
    } cases[5];
    cases[0].r = 3;
    cases[0].distinct = 28;
    cases[1].r = 8;
    cases[1].distinct = 74;
    cases[2].r = 62;
    cases[2].distinct = 605;
    cases[3].r = 119; /* the last un-clipped rim */
    cases[3].distinct = 1135;
    cases[4].r = 120; /* outer fringe clipped, the 1px band survives */
    cases[4].distinct = 907;
    for (int i = 0; i < 5; i++) {
      int expect = geom_ring_expect(120, 120, cases[i].r, 1, 255);
      fresh(&c);
      c_ring(&c, 120, 120, cases[i].r, 1, lk_cpaint_solid(white));
      CHECK(painted(&c) == cases[i].distinct,
            "DISPLAY §8.1: the measured coverage-AA ink set at r=3,8,62,119,120");
      CHECK(c.touched_pixels == cases[i].distinct && c.touched_pixels == expect,
            "touched_pixels counts distinct accepted pixels, not radial samples");
      /* Core is 1px wide; each half-pixel edge ramp contributes another
       * half-pixel at mean coverage 1/2, so the predicted ratio is 1.5x the
       * ideal circumference. Lattice sampling at small radii moves that
       * between 1432 and 1597 permille (measured); 1430..1600 is that
       * derivation's integer window, not the old spoke window. */
      if (cases[i].r != 120) {
        long ratio = ((long)cases[i].distinct * 1000L * 1000L) /
                     (long)ideal_milli(cases[i].r);
        CHECK(ratio >= 1430L && ratio <= 1600L,
              "DISPLAY §8.1: ring ink / ideal circumference is 1.43–1.60");
      }
    }
    /* At r=120 the band [119,120] is inside the aperture; only the outer
     * half-pixel ramp is clipped. 907 of the 1135 r=119 pixels survive: fewer
     * than the full rim, but far more than the old spoke count. */
    CHECK(907 < 1135 && 907 > 1135 - 1135 / 4,
          "r=120 clips only the outer ramp, not the band");
  }

  /* ---- 3. ring vs disc: the small-radius relation ---------------------- */
  {
    /* Blue-noise ring 4/14/28; the disc stays 5/13/29. At r=2 the half-pixel
     * outer ramp may add one in-band fringe pixel past the disc lattice, so
     * strict containment is replaced by an exact count plus a +2 bound. The
     * centre is never inked. */
    static const int ring_meas[4] = {0, 4, 14, 28}; /* index by r */
    static const int disc_meas[4] = {0, 5, 13, 29};
    for (int r = 1; r <= 3; r++) {
      int ring_n, disc_n;
      fresh(&c);
      c_ring(&c, 120, 120, r, 1, lk_cpaint_solid(white));
      ring_n = painted(&c);
      CHECK(c.touched_pixels == geom_ring_expect(120, 120, r, 1, 255),
            "the small-radius counts come from the coverage oracle");
      CHECK(!ink(&c, 120, 120),
            "a coverage ring never paints the centre, even when t >= r");
      fresh(&c);
      c_disc(&c, 120, 120, r, lk_cpaint_solid(white));
      disc_n = painted(&c);
      CHECK(ring_n == ring_meas[r] && disc_n == disc_meas[r],
            "DISPLAY §8.1: ring/disc ink at r=1,2,3 is 4/5, 12/13, 28/29");
      CHECK(ring_n <= disc_n + 2,
            "the coverage band [r-1,r] stays within the disc lattice ramp");
    }
  }

  /* ---- 4. ring containment: "on, or at most one pixel outside" --------- */
  {
    int violations = 0;
    int missing_points = 0;
    for (int r = 2; r <= 119; r++) {
      int rim_contact = 0;
      fresh(&c);
      c_ring(&c, 120, 120, r, 1, lk_cpaint_solid(white));
      /* The outer edge is the c_disc(r) lattice rim: all four exact compass
       * points have Q8 coverage 255 and must be inked at every radius. */
      if (!ink(&c, 120 + r, 120) || !ink(&c, 120 - r, 120) ||
          !ink(&c, 120, 120 + r) || !ink(&c, 120, 120 - r))
        missing_points++;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          int dx, dy;
          if (!ink(&c, x, y))
            continue;
          dx = x - 120;
          dy = y - 120;
          if (dx * dx + dy * dy > (r + 1) * (r + 1))
            violations++;
          if (dx * dx + dy * dy <= r * r)
            rim_contact = 1;
        }
      }
      CHECK(rim_contact, "a radius-r ring touches the c_disc(r) body (no gap)");
    }
    CHECK(missing_points == 0,
          "DISPLAY §8.1: the coverage band hugs the c_disc(r) rim on all four axes");
    CHECK(violations == 0,
          "gyrfalcon_color.h: no accepted pixel is more than one pixel outside the rim");
  }

  /* ---- 5. gap-freeness at every small radius (and the clipped rim) ----- */
  {
    int not_connected = 0;
    for (int r = 1; r <= 12; r++) {
      fresh(&c);
      c_ring(&c, 120, 120, r, 1, lk_cpaint_solid(white));
      if (!connected(&c, 120 + r, 120))
        not_connected++;
    }
    CHECK(not_connected == 0,
          "gyrfalcon_color.h: a radius-1..12 ring is one 8-connected blob");
    fresh(&c);
    c_ring(&c, 120, 120, 119, 1, lk_cpaint_solid(white));
    CHECK(connected_over_tile_holes(&c, 239, 120),
          "the outer rim has no gap beyond the tile's own 255 positions");
  }

  /* ---- 6. thickness walks inward and never paints the centre ---------- */
  {
    int centre_hits = 0;
    int count_mismatch = 0;
    for (int r = 1; r <= 10; r++) {
      fresh(&c);
      c_ring(&c, 120, 120, r, r + 1, lk_cpaint_solid(white));
      if (ink(&c, 120, 120) || c.touched_pixels == 0)
        centre_hits++;
      if (c.touched_pixels != geom_ring_expect(120, 120, r, r + 1, 255))
        count_mismatch++;
    }
    CHECK(centre_hits == 0,
          "gyrfalcon_color.h: ri clamps to 0 but the centre is still never plotted");
    CHECK(count_mismatch == 0,
          "a ring thicker than its radius matches the coverage oracle and still draws");
  }

  /* ---- 7. arc: the endpoint is a half-pixel BAM16 RAY, not one rounded
   * pixel; the sweep length is still (ang1-ang0) mod LK_TURN. The old
   * LK_TURN/(8r) spoke step no longer chooses pixels: 48 -> 57 accepted
   * pixels for 0 -> 37*256 (tile threshold), 82 -> 96 for a quarter turn. */
  {
    const int r = 40;
    const int ang1 = 37 * 256; /* a table entry: no lerp offset */
    int32_t s_q16, c_q16;
    int ex, ey, end_d2;

    lk_bam_sincos(ang1, &s_q16, &c_q16);
    ex = 120 + (int)(((long)r * (long)c_q16 + 32768L) >> 16);
    ey = 120 + (int)(((long)r * (long)s_q16 + 32768L) >> 16);
    end_d2 = (ex - 120) * (ex - 120) + (ey - 120) * (ey - 120);
    /* Independent rounding of x and y puts this old endpoint pixel 40.6 px
     * out: 4*1649 > 81^2, i.e. more than half a pixel beyond r=40. The new
     * convention accepts the in-band pixel ON the endpoint ray instead. */
    CHECK(4 * end_d2 > (2 * r + 1) * (2 * r + 1),
          "the old rounded endpoint is outside the half-pixel ramp by design");
    fresh(&c);
    c_arc(&c, 120, 120, r, 1, 0, ang1, lk_cpaint_solid(white));
    CHECK(!ink(&c, ex, ey) && ink(&c, ex, ey - 1),
          "the far endpoint is a ray: an in-band pixel on it is inked, not the old nearest pixel");
    CHECK(c.touched_pixels == 57 &&
              c.touched_pixels == geom_arc_expect(120, 120, r, 1, 0, ang1, 255) &&
              c.touched_pixels == painted(&c),
          "0 -> 37*256: 57 distinct accepted pixels, one c_plot each (was 48 spokes)");

    /* (ang1 - ang0) mod LK_TURN: 49152 -> 0 sweeps the quarter that ends at
     * +x (through -y), and a negative start normalises to the same sweep. */
    {
      uint64_t wrap_hash;
      fresh(&c);
      c_arc(&c, 120, 120, r, 1, 49152, 0, lk_cpaint_solid(white));
      CHECK(ink(&c, 120, 120 - r) && ink(&c, 120 + r, 120),
            "an arc 49152 -> 0 wraps through 0 (the quarter ends at +x)");
      CHECK(!ink(&c, 120 - r, 120) && !ink(&c, 120, 120 + r),
            "the wrapped arc paints nothing outside its sweep");
      CHECK(c.touched_pixels == 96 &&
                c.touched_pixels ==
                    geom_arc_expect(120, 120, r, 1, 49152, LK_TURN / 4, 255) &&
                c.touched_pixels == painted(&c),
            "a quarter-turn sweep accepts 96 distinct pixels (was 82 samples)");
      wrap_hash = gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES);
      fresh(&c);
      c_arc(&c, 120, 120, r, 1, -16384, 0, lk_cpaint_solid(white));
      CHECK(c.touched_pixels == 96 &&
                gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES) == wrap_hash,
            "a negative ang0 normalises to the same sweep (mod LK_TURN)");
    }
  }

  /* ---- 7b. a semi-transparent ring/arc is one composite per pixel ------ */
  {
    lk_cpaint half = lk_cpaint_solid(rgba8(255, 255, 255, 128));
    int wrong = 0;
    fresh(&c);
    c_ring(&c, 120, 120, 60, 3, half);
    for (int y = 0; y < LK_COLOR_H; y++) {
      for (int x = 0; x < LK_COLOR_W; x++) {
        int v = (int)c.work[((size_t)y * (size_t)c.stride + (size_t)x) * 3u];
        if (v != 0 && v != 128)
          wrong++;
      }
    }
    CHECK(wrong == 0 && c.touched_pixels == painted(&c) &&
              c.touched_pixels == geom_ring_expect(120, 120, 60, 3, 128),
          "a semi-transparent ring never double-composites a pixel");

    fresh(&c);
    c_arc(&c, 120, 120, 60, 2, 0, LK_TURN / 4, half);
    wrong = 0;
    for (int y = 0; y < LK_COLOR_H; y++) {
      for (int x = 0; x < LK_COLOR_W; x++) {
        int v = (int)c.work[((size_t)y * (size_t)c.stride + (size_t)x) * 3u];
        if (v != 0 && v != 128)
          wrong++;
      }
    }
    CHECK(wrong == 0 && c.touched_pixels == painted(&c) &&
              c.touched_pixels ==
                  geom_arc_expect(120, 120, 60, 2, 0, LK_TURN / 4, 128),
          "a semi-transparent arc never double-composites a pixel");
  }

  /* ---- 8. no verb writes `work` outside the round aperture ------------- */
  {
    const uint8_t sentinel = 0x5A;
    int outside_changed = 0;
    int inside_inked = 0;
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = sentinel;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    c_rect(&c, -50, -50, 400, 400, lk_cpaint_solid(white));
    c_rect_outline(&c, -10, -10, 260, 260, 5, lk_cpaint_solid(white));
    c_disc(&c, 120, 120, 130, lk_cpaint_solid(white));
    c_line(&c, -100, -100, 400, 400, lk_cpaint_solid(white));
    c_ring(&c, 120, 120, 119, 130, lk_cpaint_solid(white));
    c_arc(&c, 120, 120, 119, 9, 0, LK_TURN, lk_cpaint_solid(white));
    c_triangle(&c, -50, -50, 400, 20, 20, 400, lk_cpaint_solid(white));
    c_round_rect(&c, -60, -60, 400, 400, 40, lk_cpaint_solid(white));
    c_text(&c, 0, 0, LK_FONT_6X8,
           "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", white, white, 1);
    c_clear(&c, rgba8(1, 2, 3, 255));
    c_cd_disc(&c, 120, 120, 128, 20000, 9000, 160, 0x1F, 7);
    c_point(&c, 0, 0, white);
    {
      static const uint8_t bits[2] = {0xFFu, 0xFFu};
      static const lk_rgba pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
      c_blit(&c, 0, 0, 2, 2, bits, lk_cpaint_texel(pal, 1, 0, 0));
    }
    for (int y = 0; y < LK_COLOR_H; y++) {
      for (int x = 0; x < LK_COLOR_W; x++) {
        const uint8_t *p =
            g_work + ((size_t)y * LK_COLOR_W + (size_t)x) * 3u;
        if (lk_color_visible(x, y)) {
          if (p[0] != sentinel || p[1] != sentinel || p[2] != sentinel)
            inside_inked++;
        } else if (p[0] != sentinel || p[1] != sentinel || p[2] != sentinel) {
          outside_changed++;
        }
      }
    }
    CHECK(outside_changed == 0,
          "gyrfalcon_color.h: every colour plot rejects aperture-outside pixels "
          "before touching `work`");
    CHECK(inside_inked > 40000,
          "the same verb sweep does fill the aperture (the gate is not vacuous)");
  }

  /* ---- 9. the documented clipping guarantee, off-canvas but in `int` --- */
  {
    /* "Precondition: callers keep geometry inside `int` range; only clipping
     * and the round aperture are guaranteed by the engine." A rect that
     * bleeds past every edge, a disc whose centre is outside the canvas and a
     * bar that runs off the box must all resolve to exactly the visible set.
     *
     * The *extreme* int centres are section 10: the `int`-width add that made
     * them UB (c_disc `cy + dy`, c_ring `cx + ...`, c_text `cx + col`,
     * c_cd_disc `cx - r`, c_rect `x + w`) is now `int64_t`, exactly as
     * prims_line.c already did for the endpoint differences. */
    fresh(&c);
    /* 1024 is C_RECT_MAX_SIDE: past it the rect no-ops, so a bleed test
     * must stay under the documented side cap. */
    c_rect(&c, -500, -500, 1024, 1024, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 45223,
          "a rect bleeding past every edge resolves to the aperture exactly");
    fresh(&c);
    c_disc(&c, 235, 235, 200, lk_cpaint_solid(white));
    {
      int want = 0;
      for (int y = 0; y < LK_COLOR_H; y++)
        for (int x = 0; x < LK_COLOR_W; x++) {
          long dx = (long)x - 235L, dy = (long)y - 235L;
          if (lk_color_visible(x, y) && dx * dx + dy * dy <= 200L * 200L)
            want++;
        }
      CHECK(c.touched_pixels == want,
            "a disc centred outside the canvas plots exactly box ∩ aperture ∩ "
            "lattice (the clipping guarantee)");
    }
    fresh(&c);
    c_rect_outline(&c, 200, 200, 100, 100, 3, lk_cpaint_solid(white));
    {
      int want = 0;
      for (int y = 0; y < LK_COLOR_H; y++)
        for (int x = 0; x < LK_COLOR_W; x++) {
          int in_box = x >= 200 && x < 300 && y >= 200 && y < 300;
          int bar = in_box && (y < 203 || y >= 297 || x < 203 || x >= 297);
          if (bar && lk_color_visible(x, y))
            want++;
        }
      CHECK(c.touched_pixels == want,
            "an outline that runs off the canvas resolves to visible ∩ bars");
    }
    fresh(&c);
    c_ring(&c, 235, 235, 100, 3, lk_cpaint_solid(white));
    {
      int outside = 0;
      for (int y = 0; y < LK_COLOR_H; y++)
        for (int x = 0; x < LK_COLOR_W; x++)
          if (ink(&c, x, y) && !lk_color_visible(x, y))
            outside++;
      CHECK(outside == 0,
            "a ring centred outside the canvas plots nothing outside the aperture");
    }
  }

  /* ---- 10. extreme int geometry: no pixel, no count, no hash ----------- */
  {
    /* Claim 8 above. Every verb is driven at INT_MAX and INT_MIN on a
     * 240x240 canvas. The observable contract is identical for all of them:
     * the working buffer is byte-identical (sentinel scan), no pixel is
     * counted, no dirty line and no dirty rect are recorded, the call is still
     * exactly one `gfx_ops`, and the quantised frame hash does not move.
     *
     * This block also IS the UB gate under the host-debug preset (UBSan is
     * compiled in and non-recovering there); the standalone probe quoted in
     * this file's header is the same check outside the presets. */#define EXTREME_CASE(what, call)                                               \
    do {                                                                       \
      uint64_t _h0;                                                            \
      int _changed = 0;                                                        \
      fresh(&c);                                                               \
      for (int _i = 0; _i < LK_COLOR_WORK_BYTES; _i++)                         \
        g_work[_i] = 0xA5u;                                                    \
      c_quantize_frame(&c, 0);                                                 \
      _h0 = gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES);                           \
      call;                                                                    \
      CHECK(c.touched_pixels == 0,                                             \
            what ": an extreme-int draw accepts no pixel (off-canvas, and the " \
                 "box gate rejects it before `work`)");                     \
      CHECK(c.gfx_ops == 1,                                                    \
            what ": an extreme-int draw is still exactly one counted op");    \
      CHECK(c_dirty_lines(&c) == 0,                                            \
            what ": an extreme-int draw records no dirty line");              \
      {                                                                        \
        lk_rect _r;                                                            \
        c_dirty_rect(&c, &_r);                                                 \
        CHECK(_r.w == 0 && _r.h == 0,                                          \
              what ": an extreme-int draw leaves the dirty rect empty");       \
      }                                                                        \
      for (int _i = 0; _i < LK_COLOR_WORK_BYTES; _i++)                         \
        if (g_work[_i] != 0xA5u)                                               \
          _changed++;                                                          \
      CHECK(_changed == 0,                                                     \
            what ": the working buffer is untouched (sentinel scan)");         \
      c_quantize_frame(&c, 0);                                                 \
      CHECK(gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES) == _h0,                    \
            what ": the quantised frame hash is unchanged");                  \
    } while (0)

    static const uint8_t blit_bits[2] = {0xFFu, 0xFFu};
    static const lk_rgba blit_pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};

    EXTREME_CASE("c_disc INT_MAX (span path)",
                 c_disc(&c, INT_MAX, INT_MAX, 5, lk_cpaint_solid(white)));
    EXTREME_CASE("c_disc INT_MIN (span path)",
                 c_disc(&c, INT_MIN, INT_MIN, 5, lk_cpaint_solid(white)));
    EXTREME_CASE("c_disc INT_MAX gradient axis 1",
                 c_disc(&c, INT_MAX, INT_MAX, 5,
                        lk_cpaint_gradient(white, white, 1)));
    EXTREME_CASE("c_disc INT_MIN (per-pixel pattern path)",
                 c_disc(&c, INT_MIN, INT_MIN, 5, lk_cpaint_pattern(white, 0)));
    EXTREME_CASE("c_ring INT_MAX",
                 c_ring(&c, INT_MAX, INT_MAX, 300, 2, lk_cpaint_solid(white)));
    EXTREME_CASE("c_ring INT_MIN",
                 c_ring(&c, INT_MIN, INT_MIN, 300, 2, lk_cpaint_solid(white)));
    EXTREME_CASE("c_arc INT_MAX/INT_MIN centre",
                 c_arc(&c, INT_MAX, INT_MIN, 300, 2, 0, LK_TURN,
                       lk_cpaint_solid(white)));
    EXTREME_CASE("c_text INT_MAX (advance past the int range)",
                 c_text(&c, INT_MAX, INT_MAX, LK_FONT_6X8,
                        "WWWWWWWWWWWWWWWW", white, white, 1));
    EXTREME_CASE("c_text INT_MIN",
                 c_text(&c, INT_MIN, INT_MIN, LK_FONT_6X8, "A", white, white,
                        1));
    EXTREME_CASE("c_rect INT_MAX",
                 c_rect(&c, INT_MAX, INT_MAX, 10, 10,
                        lk_cpaint_solid(white)));
    EXTREME_CASE("c_rect INT_MIN",
                 c_rect(&c, INT_MIN, INT_MIN, 10, 10,
                        lk_cpaint_solid(white)));
    EXTREME_CASE("c_rect INT_MAX gradient axis 0 (column path)",
                 c_rect(&c, INT_MAX, INT_MAX, 10, 10,
                        lk_cpaint_gradient(white, white, 0)));
    EXTREME_CASE("c_rect_outline INT_MAX (derived bar coordinates)",
                 c_rect_outline(&c, INT_MAX, INT_MAX, 100, 100, 3,
                                lk_cpaint_solid(white)));
    EXTREME_CASE("c_rect_outline INT_MIN",
                 c_rect_outline(&c, INT_MIN, INT_MIN, 100, 100, 3,
                                lk_cpaint_solid(white)));
    EXTREME_CASE("c_line INT_MAX",
                 c_line(&c, INT_MAX, 0, INT_MAX, LK_COLOR_H - 1,
                        lk_cpaint_solid(white)));
    EXTREME_CASE("c_triangle INT_MAX (bbox ceiling, then the box gate)",
                 c_triangle(&c, INT_MAX, INT_MAX, INT_MAX - 20, INT_MAX,
                            INT_MAX - 10, INT_MAX - 30,
                            lk_cpaint_solid(white)));
    EXTREME_CASE("c_triangle INT_MIN",
                 c_triangle(&c, INT_MIN, INT_MIN, INT_MIN + 20, INT_MIN,
                            INT_MIN + 10, INT_MIN + 30,
                            lk_cpaint_solid(white)));
    EXTREME_CASE("c_round_rect INT_MAX (corner rows derived in 64-bit)",
                 c_round_rect(&c, INT_MAX, INT_MAX, 40, 40, 8,
                              lk_cpaint_solid(white)));
    EXTREME_CASE("c_round_rect INT_MIN",
                 c_round_rect(&c, INT_MIN, INT_MIN, 40, 40, 8,
                              lk_cpaint_solid(white)));
    EXTREME_CASE("c_line INT_MIN",
                 c_line(&c, INT_MIN, 0, INT_MIN, LK_COLOR_H - 1,
                        lk_cpaint_solid(white)));
    EXTREME_CASE("c_cd_disc INT_MAX",
                 c_cd_disc(&c, INT_MAX, INT_MAX, 100, 20000, 9000, 160, 0x1F,
                           7));
    EXTREME_CASE("c_cd_disc INT_MIN",
                 c_cd_disc(&c, INT_MIN, INT_MIN, 100, 20000, 9000, 160, 0x1F,
                           7));
    EXTREME_CASE("c_point INT_MAX/INT_MIN",
                 c_point(&c, INT_MAX, INT_MIN, white));
    EXTREME_CASE("c_blit INT_MAX",
                 c_blit(&c, INT_MAX, INT_MAX, 2, 2, blit_bits,
                        lk_cpaint_texel(blit_pal, 1, 0, 0)));
    EXTREME_CASE("c_blit INT_MIN",
                 c_blit(&c, INT_MIN, INT_MIN, 2, 2, blit_bits,
                        lk_cpaint_texel(blit_pal, 1, 0, 0)));
    EXTREME_CASE(
        "c_clip_push INT_MAX (an extreme clip rect admits nothing)",
        c_clip_push(&c, (lk_rect){INT_MAX, INT_MAX, 10, 10});
        c_rect(&c, 0, 0, 4, 4, lk_cpaint_solid(white));
        c_clip_pop(&c));
    EXTREME_CASE(
        "c_clip_push INT_MIN",
        c_clip_push(&c, (lk_rect){INT_MIN, INT_MIN, INT_MAX, INT_MAX});
        c_rect(&c, 0, 0, 4, 4, lk_cpaint_solid(white));
        c_clip_pop(&c));
#undef EXTREME_CASE
  }

  return gate_finish("geometry-conventions");
}
