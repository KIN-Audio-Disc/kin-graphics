/* prims_ring.c — ring/arc outlines (ops ring, arc) on the committed BAM16
 * sine table, ported from the retired 1-bit `ring.c`.
 *
 * The mono file sampled one radial spoke per LK_TURN/(8r) and rounded x and
 * y independently at each radius. That is gap-free in the 8-connected sense
 * but NOT hole-free: pixels inside the nominal band can be nobody's nearest
 * pixel, which is exactly the one-pixel black notch seen in the HOME ring.
 * This port therefore walks the ANNULUS by row instead:
 *
 *   - rows |dy| <= r, outer x reach of the half-pixel ramp from the same
 *     disc predicate scaled by 4 (max dx with 4*(dx²+dy²) <= (2r+1)²),
 *     inner x half-span from gfx_disc_halfspan((r-t-1)²-dy²); the skipped
 *     interior makes the cost perimeter x thickness, not r². Skipping at
 *     r-t-1 (not r-t) keeps the whole inner half-pixel ramp in play.
 *   - each candidate's Q8 radial distance to the ideal band [r-t, r] is
 *     integer sqrt(dx²+dy²)<<8, with a half-pixel (128 Q8) ramp OUTSIDE each
 *     edge. Every pixel whose centre lies in the band has coverage 255.
 *   - a partial arc multiplies that by angular coverage: the Q8 cross-product
 *     distance to the two BAM16 endpoint rays, ramped the same way. A full
 *     ring skips the term entirely; span > half a turn takes the UNION of the
 *     two endpoint half-planes instead of their intersection.
 *   - coverage is folded into the ONE threshold decision: the generated
 *     32x32 blue-noise tile at the destination pixel, channel 0. Accepted
 *     pixels go through c_plot with
 *     the resolved pen colour at full alpha; the pen's own alpha scales the
 *     coverage FIRST, so a 128-alpha stroke stays dim instead of being
 *     re-dithered by the frame writer. No partial alpha ever reaches c_plot.
 *
 * Each pixel is visited once, so an arc or a semi-transparent ring can never
 * composite the same pixel twice. Everything still samples through c_plot:
 * clip, round aperture, alpha, blend mode and dirty-line tracking keep their
 * one writer. C_RING_MAX_R mirrors the disc ceiling. No heap, no float, no
 * libm, no second circle rule: the row spans are the disc's own predicate.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

#define C_RING_MAX_R 512
#define C_RING_MAX_T 512
/* Half a pixel in Q8 units: the width of the edge ramp. */
#define C_RING_RAMP_Q8 128

/* lk_bam_sincos at sub-table resolution: linear interpolation between the
 * committed entries k and k+1 (Q16.16, floor-shifted — deterministic). The
 * 1.40625-degree quantisation of the raw table costs up to 0.0122*r px of
 * offset error; interpolating recovers the true angle to within 0.02 px.
 * `ang` must be normalised into [0, LK_TURN). */
static void c_bam_sincos_lerp(int ang, int32_t *sin_q16, int32_t *cos_q16) {
  int base = ang & ~0xFF;
  long frac = (long)(ang & 0xFF);
  int32_t s0_q16, c0_q16, s1_q16, c1_q16;
  lk_bam_sincos(base, &s0_q16, &c0_q16);
  lk_bam_sincos(base + 0x100, &s1_q16, &c1_q16); /* wraps to entry 0 */
  *sin_q16 = (int32_t)((long)s0_q16 + (((long)(s1_q16 - s0_q16) * frac) >> 8));
  *cos_q16 = (int32_t)((long)c0_q16 + (((long)(c1_q16 - c0_q16) * frac) >> 8));
}

/* floor(sqrt(d2) * 256), digit by digit in uint64_t. d2 <= 2*(512+1)² here,
 * so the shifted radicand is < 2^36 and the result < 2^18; the int return is
 * safe on the ILP32 target. This is the one subpixel distance measure the
 * ring uses — no libm, no float, and no second radial rule. */
static int c_ring_dist_q8(int64_t d2) {
  uint64_t v = (uint64_t)d2 << 16;
  uint64_t bit = (uint64_t)1 << 62;
  uint64_t res = 0;
  while (bit > v)
    bit >>= 2;
  while (bit != 0) {
    if (v >= res + bit) {
      v -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return (int)res;
}

/* Outer reach of the half-pixel ramp on one row: largest dx >= 0 with
 * 4*(dx²+dy²) <= (2r+1)², i.e. distance <= r+0.5. The caller carries dx
 * across rows; the set is unimodal, so the two walks converge in O(1) per
 * row. This is gfx_disc_halfspan's predicate with the radius scaled by 2,
 * not a second circle rule. */
static void c_ring_outer_halfspan(int64_t rem_q4, int *dx) {
  while (4 * (int64_t)(*dx + 1) * (*dx + 1) <= rem_q4)
    (*dx)++;
  while (4 * (int64_t)*dx * (*dx) > rem_q4)
    (*dx)--;
}

/* Signed distance in Q8 pixels, with a half-pixel ramp outside the boundary:
 * q >= 0 is fully inside (255); q == -128 is fully outside (0); the ramp
 * has slope 2 so the full 0..255 span fits in the half pixel. */
static int c_ring_cov_q8(int q) {
  int cov;
  if (q >= 0)
    return 255;
  cov = 2 * (q + C_RING_RAMP_Q8);
  return cov < 0 ? 0 : cov;
}

/* One radial ray, kept ONLY for the degenerate zero-length arc. A zero-width
 * sweep has no angular area to cover, and the settled convention is that it
 * emits exactly one spoke (one nearest pixel per radius, endpoint emitted
 * once). The full-ring and non-degenerate-arc paths use the annulus walk. */
static void c_arc_ray(lk_ccanvas *c, int cx, int cy, int r, int t, int ang,
                      lk_cpaint p) {
  int32_t s_q16, c_q16;
  /* Radii march monotonically inward, so a repeated rounded pixel can only
   * be the immediately preceding one. Without this de-dup a ray at alpha
   * < 255 plots twice (128 then 192) where two radii round to one pixel. */
  int64_t last_x = -1, last_y = -1;
  c_bam_sincos_lerp(ang, &s_q16, &c_q16);
  for (int i = 0; i < t; i++) {
    int rr = r - i;
    int64_t px, py;
    /* Never paint the centre (or beyond it): a full-disc "ring" stays a ring
     * and (cx, cy) is never touched. */
    if (rr <= 0)
      break;
    /* Q16.16 -> nearest pixel offset; int64_t keeps rr*65534 exact and leaves
     * the centre add room so an extreme origin cannot overflow int. */
    px = (int64_t)cx + (((int64_t)rr * (int64_t)c_q16 + 32768) >> 16);
    py = (int64_t)cy + (((int64_t)rr * (int64_t)s_q16 + 32768) >> 16);
    /* Off-canvas samples are rejected by c_plot's box gate before the work
     * buffer is touched, so dropping them here moves no pixel. */
    if (px < 0 || px >= (int64_t)c->w || py < 0 || py >= (int64_t)c->h)
      continue;
    if (px == last_x && py == last_y)
      continue;
    last_x = px;
    last_y = py;
    c_plot(c, (int)px, (int)py, c_paint_at(p, (int)px, (int)py));
  }
}

/* Row-bounded annulus walk. `full` == 1 skips the angular term; otherwise
 * `base`/`span` are the already-normalised BAM16 endpoints. */
static void c_arc_annulus(lk_ccanvas *c, int cx, int cy, int r, int t, int base,
                          int span, int full, lk_cpaint p) {
  int ri = r - t;
  int inner_r = ri - 1; /* pixels at d <= ri-1 are provably outside the ramp */
  int64_t ri2;
  int dx_outer = 0, dx_inner = 0;
  int32_t s0_q16 = 0, c0_q16 = 0, s1_q16 = 0, c1_q16 = 0;
  int inner_limit;

  if (ri < 0)
    ri = 0;
  ri2 = (int64_t)inner_r * inner_r;
  if (!full) {
    c_bam_sincos_lerp(base, &s0_q16, &c0_q16);
    c_bam_sincos_lerp((base + span) & (LK_TURN - 1), &s1_q16, &c1_q16);
  }

  for (int dy = -r; dy <= r; dy++) {
    int64_t dy2 = (int64_t)dy * dy;
    int64_t yy;
    int xa, xb;
    /* Reach of the OUTER half-pixel ramp, carried across rows: floor of the
     * radius-(r+0.5) half-span. A fixed +1 on floor(sqrt(r²-dy²)) misses ramp
     * pixels near the pole rows (r=8, dy=8 reaches dx=2, not 1). */
    c_ring_outer_halfspan((int64_t)(2 * r + 1) * (2 * r + 1) - 4 * dy2,
                          &dx_outer);
    xa = -dx_outer;
    xb = dx_outer;
    /* Skip the interior disc of radius (r-t)-1: any pixel at that distance
     * is a full pixel inside the inner edge, so its coverage is provably 0.
     * Same disc predicate as the outer span, so the walk touches the band
     * and its half-pixel fringe only, never the whole canvas. */
    inner_limit = -1;
    if (inner_r > 0 && dy2 < ri2) {
      gfx_disc_halfspan((int)(ri2 - dy2), &dx_inner);
      inner_limit = dx_inner;
    }
    yy = (int64_t)cy + (int64_t)dy;
    if (yy < 0 || yy >= (int64_t)c->h)
      continue;

    for (int dx = xa; dx <= xb; dx++) {
      int64_t xx;
      int cov, radial, ang;
      unsigned threshold;
      lk_rgba ink;
      if (inner_limit >= 0 && dx >= -inner_limit && dx <= inner_limit)
        continue;
      /* The centre is never painted, even when t > r makes ri == 0. */
      if (dx == 0 && dy == 0)
        continue;
      xx = (int64_t)cx + (int64_t)dx;
      if (xx < 0 || xx >= (int64_t)c->w)
        continue;

      /* Q8 distance to [ri, r], ramped half a pixel outside each edge. */
      {
        int d_q8 = c_ring_dist_q8(dy2 + (int64_t)dx * dx);
        int outer;
        radial = c_ring_cov_q8(d_q8 - ri * 256);
        outer = c_ring_cov_q8(r * 256 - d_q8);
        if (outer < radial)
          radial = outer;
      }
      cov = radial;
      if (cov == 0)
        continue;

      if (!full) {
        /* Cross product with the TWO BAM16 endpoint rays, converted from
         * Q16.16 to Q8 pixels by >> 8. start: positive is inside; end:
         * negative is inside. For a sweep past half a turn the covered
         * sector is the UNION of the two half-planes (max), otherwise the
         * INTERSECTION (min) — the complement rule, not a second trig. */
        int64_t cr0 = (int64_t)c0_q16 * (int64_t)dy -
                      (int64_t)s0_q16 * (int64_t)dx;
        int64_t cr1 = (int64_t)c1_q16 * (int64_t)dy -
                      (int64_t)s1_q16 * (int64_t)dx;
        int a0 = c_ring_cov_q8((int)(cr0 >> 8));
        int a1 = c_ring_cov_q8((int)(-cr1 >> 8));
        ang = span <= LK_TURN / 2 ? (a0 < a1 ? a0 : a1)
                                  : (a0 > a1 ? a0 : a1);
        if (ang < cov)
          cov = ang;
        if (cov == 0)
          continue;
      }

      /* ONE blue-noise coverage decision at the destination pixel, from the
       * same helper the quantiser uses; no second threshold source. Resolve
       * the paint first so the pen alpha scales coverage; a pattern's off
       * pixel resolves to alpha 0 and is simply not accepted. Accepted pixels
       * are plotted at full source alpha — never handed fractional alpha to
       * c_plot, which the frame writer would threshold a second time. */
      ink = c_paint_at(p, (int)xx, (int)yy);
      cov = (cov * (int)ink.a + 127) / 255;
      threshold = gfx_blue_noise_threshold((int)xx, (int)yy, 0u);
      if (cov == 0 || threshold >= (unsigned)cov)
        continue;
      c_plot(c, (int)xx, (int)yy, ink);
    }
  }
}

/* Shared entry. `full` is 1 for c_ring; a zero-length arc keeps its one-ray
 * convention, every other arc uses the coverage walk. */
static void c_arc_sweep(lk_ccanvas *c, int cx, int cy, int r, int t, int base,
                        int span, int full, lk_cpaint p) {
  if (!full && span == 0)
    c_arc_ray(c, cx, cy, r, t, base, p);
  else
    c_arc_annulus(c, cx, cy, r, t, base, span, full, p);
}

/* The radius/thickness/paint gate both public verbs share; 1 => draw. */
static int c_ring_ready(int r, int t, lk_cpaint p) {
  if (r <= 0 || r > C_RING_MAX_R)
    return 0;
  if (t <= 0 || t > C_RING_MAX_T)
    return 0;
  /* TEXEL resolves only through c_blit. */
  return p.kind != LK_CTEXEL;
}

void c_ring(lk_ccanvas *c, int cx, int cy, int r, int t, lk_cpaint p) {
  if (c == 0)
    return;
  c_op_begin(c);
  if (!c_ring_ready(r, t, p))
    return;
  c_arc_sweep(c, cx, cy, r, t, 0, LK_TURN, 1, p);
}

void c_arc(lk_ccanvas *c, int cx, int cy, int r, int t, int ang0_bam,
           int ang1_bam, lk_cpaint p) {
  int base, span;
  if (c == 0)
    return;
  c_op_begin(c);
  if (!c_ring_ready(r, t, p))
    return;
  base = ((ang0_bam % LK_TURN) + LK_TURN) % LK_TURN;
  /* `int64_t` (not `long`: 32-bit on the ILP32 target) keeps an extreme BAM
   * pair free of signed overflow. */
  span = (int)((((int64_t)ang1_bam - (int64_t)ang0_bam) % LK_TURN + LK_TURN) %
               LK_TURN);
  c_arc_sweep(c, cx, cy, r, t, base, span, 0, p);
}
