/* cd_plate.c — the CD data-side face (op cd_disc, opcode 11): the pixel loop.
 *
 * Integer-only, no heap, deterministic. The BAM16 sincos, reciprocal LUT,
 * cd_hash2, cd_bruton and the CD_* physics constants come from
 * gyrfalcon_internal.h (defined once in cd_spectrum.c, which also documents
 * the Stam flow, the coat model and the Q formats). It plots through the
 * single work writer c_plot: a second plot loop would be a second rasteriser. */

#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* Defensive ceiling: the panel aperture radius is 120, so 128 covers any
 * legal face with margin while r*r (16384) stays far inside int range.
 * Radii below 8 no-op: smaller than the hub detail. */
#define C_CD_MAX_R 128
#define C_CD_MIN_R 8

/* Pure zone/colour assembly: the pixel loop only decides WHERE a pixel
 * lands and plots the ONE colour this function returns. Everything here is
 * integer and reads only the frame's fixed-point constants plus the pixel's
 * integer radius, so the same call has the same answer for the same inputs.
 * No canvas, no plot, no second rasteriser: c_plot remains the work writer. */
typedef struct {
  int r2;
  int32_t invDome, invTrack;
  int32_t hx14, hy14, cosp14, sinp14;
  int order, wear, groove, gain, seed;
} cd_colour_frame;

static lk_rgba cd_zone_colour(const cd_colour_frame *f, int x, int y,
                              int dx, int dy, int rr, uint32_t rpx) {
  int zone; /* 0 hub, 1 mirror, 2 data, 3 lip */
  int32_t tx14, ty14, rx14, ry14, u14, au, q;
  int32_t bx14, by14, w14;
  int32_t t16, p, p2, p4, p5, fq8;
  uint32_t acc_r = 0, acc_g = 0, acc_b = 0;
  int base_r, base_g, base_b, zg;
  int coat_q8, coat_c, sp, dim;
  uint32_t h;
  lk_rgba out;

  /* Zones on rr (rpx/r fractions squared: hub 0.15^2 = 9/400,
   * mirror 0.32^2 = 64/625, data 0.97^2 ~= 94/100). rr*625 <=
   * 16384*625 < 2^31; r2*94 <= 16384*94. No sqrt anywhere. */
  if (rr * 400 < f->r2 * 9)
    zone = 0;
  else if (rr * 625 < f->r2 * 64)
    zone = 1;
  else if (rr * 100 <= f->r2 * 94)
    zone = 2;
  else
    zone = 3;
  /* Radial-dome Fresnel input: t16 = rr/r2 in Q12 via the frame
   * reciprocal (rr*invDome <= 4096*65536 < 2^31), then the real
   * (1-n)^5 form in 4 integer mults. */
  t16 = (int32_t)(((uint32_t)rr * (uint32_t)f->invDome) >> 16);
  p = t16;
  p2 = (p * p) >> 12;
  p4 = (p2 * p2) >> 12;
  p5 = (p4 * p) >> 12;
  fq8 = 10 + ((p5 * 246) >> 12);
  if (fq8 > 255)
    fq8 = 255;
  if (zone == 0) {
    /* Hub: clear polycarbonate read + dome lift sells the glass. */
    int v = 10 + (fq8 >> 3);
    out.r = (uint8_t)(v > 255 ? 255 : v);
    v = 12 + (fq8 >> 3);
    out.g = (uint8_t)(v > 255 ? 255 : v);
    v = 20 + (fq8 >> 3);
    out.b = (uint8_t)(v > 255 ? 255 : v);
    out.a = 255;
    return out;
  }
  if (zone == 3) {
    /* Lip: faint bright edge, coat only. */
    int v = 60 + (fq8 >> 2);
    out.r = (uint8_t)(v > 255 ? 255 : v);
    v = 66 + (fq8 >> 2);
    out.g = (uint8_t)(v > 255 ? 255 : v);
    v = 78 + (fq8 >> 2);
    out.b = (uint8_t)(v > 255 ? 255 : v);
    out.a = 255;
    return out;
  }
  /* Spectral zones. Unit tangent in Q14 via the reciprocal LUT:
   * |dy| <= rpx keeps |dy|*rcp[rpx] <= 2^24 + rpx, so >>10 lands
   * in Q14 (16384 = 1.0). Exact Stam projection, no division. */
  tx14 = (int32_t)(((int32_t)(-dy) * (int32_t)cd_rcp_q24[rpx]) >> 10);
  ty14 = (int32_t)(((int32_t)dx * (int32_t)cd_rcp_q24[rpx]) >> 10);
  rx14 = ((tx14 * f->cosp14) >> 14) - ((ty14 * f->sinp14) >> 14);
  ry14 = ((tx14 * f->sinp14) >> 14) + ((ty14 * f->cosp14) >> 14);
  u14 = ((rx14 * f->hx14) >> 14) + ((ry14 * f->hy14) >> 14);
  au = u14 < 0 ? -u14 : u14;
  q = (int32_t)(((uint32_t)au * (uint32_t)au) >> 14);
  for (int m = 1; m <= f->order; m++) {
    uint32_t lambda, br, bg, bb, tap, env;
    int32_t ek;
    /* Grating equation, integer nm. au is Q14 (16384 = 1.0). */
    lambda = (uint32_t)(((uint32_t)au * CD_PITCH_NM) >> 14);
    if (m == 2)
      lambda >>= 1;
    else if (m == 3)
      lambda = (lambda * CD_THIRD_NUM) >> CD_THIRD_SHIFT;
    cd_bruton(lambda, &br, &bg, &bb);
    /* Tent envelope on q, Q8 out: 1 multiply, no division. */
    if (m == 1)
      ek = CD_ENV_K1;
    else if (m == 2)
      ek = CD_ENV_K2;
    else
      ek = CD_ENV_K3;
    {
      int32_t t = (int32_t)(((uint32_t)q * (uint32_t)ek) >> 16);
      env = t > 255 ? 0u : (uint32_t)(255 - t);
    }
    /* Order weight 1/m without division: exact for 1 and 2,
     * fixed-point reciprocal for 3 (deterministic by design). */
    tap = (br * env) >> 8;
    if (m == 2)
      tap >>= 1;
    else if (m == 3)
      tap = (tap * CD_THIRD_NUM) >> CD_THIRD_SHIFT;
    acc_r += tap;
    tap = (bg * env) >> 8;
    if (m == 2)
      tap >>= 1;
    else if (m == 3)
      tap = (tap * CD_THIRD_NUM) >> CD_THIRD_SHIFT;
    acc_g += tap;
    tap = (bb * env) >> 8;
    if (m == 2)
      tap >>= 1;
    else if (m == 3)
      tap = (tap * CD_THIRD_NUM) >> CD_THIRD_SHIFT;
    acc_b += tap;
  }
  /* Groove shimmer: track-coherent jitter (rings ARE grooves).
   * track = rr*360/r2 via the frame reciprocal (rr*invTrack <=
   * 360*65536 < 2^31). */
  if (f->groove != 0) {
    uint32_t track = (uint32_t)(((uint32_t)rr * (uint32_t)f->invTrack) >> 16);
    uint32_t gmix =
        141u + ((cd_hash2(track, (uint32_t)f->seed, 7u) & 255u) * 114u >> 8);
    acc_r = (acc_r * gmix) >> 8;
    acc_g = (acc_g * gmix) >> 8;
    acc_b = (acc_b * gmix) >> 8;
  }
  /* Wear as grading (the geometry was cut): dim + lift + glitter. */
  dim = 255 - f->wear * 40;
  acc_r = (acc_r * (uint32_t)dim) >> 8;
  acc_g = (acc_g * (uint32_t)dim) >> 8;
  acc_b = (acc_b * (uint32_t)dim) >> 8;
  /* Anisotropic coat: same projections, decoupled axes (track
   * axis stretched 4x). The radial vector is rot90 of the
   * tangent — no second normalisation. Skew biases H. */
  bx14 = ty14;
  by14 = -tx14;
  w14 = ((bx14 * f->hx14) >> 14) + ((by14 * f->hy14) >> 14);
  {
    int32_t uc = u14 + CD_SKEW_Q14;
    int32_t auc = uc < 0 ? -uc : uc;
    int32_t aw = w14 < 0 ? -w14 : w14;
    int32_t qc =
        (int32_t)(((uint32_t)auc * (uint32_t)auc) >> 14) >> 4;
    int32_t qw = (int32_t)(((uint32_t)aw * (uint32_t)aw) >> 14);
    int32_t t = (int32_t)(((uint32_t)(qc + qw) * 255u) >> 13);
    coat_q8 = t > 255 ? 0 : 255 - t;
  }
  coat_c = (coat_q8 * (int)fq8) >> 8;
  /* Assemble: base + spectral*(1-F)*zone + coat*F + wear lift. */
  if (zone == 1) {
    base_r = 38;
    base_g = 40;
    base_b = 48;
    zg = 90;
  } else {
    base_r = 8;
    base_g = 10;
    base_b = 18;
    zg = 256;
  }
  /* Gain: 128 = 1.0. acc sums three orders (max 467), so the
   * shift keeps headroom before the 255 clamp. */
  acc_r = (acc_r * (uint32_t)f->gain) >> 7;
  acc_g = (acc_g * (uint32_t)f->gain) >> 7;
  acc_b = (acc_b * (uint32_t)f->gain) >> 7;
  sp = (int)(((acc_r * (uint32_t)(256 - fq8)) >> 8) * (uint32_t)zg) >> 8;
  base_r += sp;
  sp = (int)(((acc_g * (uint32_t)(256 - fq8)) >> 8) * (uint32_t)zg) >> 8;
  base_g += sp;
  sp = (int)(((acc_b * (uint32_t)(256 - fq8)) >> 8) * (uint32_t)zg) >> 8;
  base_b += sp;
  /* Mirror band: extra neutral metal bounce. */
  if (zone == 1) {
    int mb = (fq8 * 153) >> 8;
    base_r += mb;
    base_g += mb;
    base_b += mb;
  }
  base_r += coat_c + f->wear * 6;
  base_g += coat_c + f->wear * 6;
  base_b += coat_c + f->wear * 6;
  /* Wear glitter: minority of pixel sparkle, hash-gated. */
  if (f->wear > 0) {
    h = cd_hash2((uint32_t)x, (uint32_t)(y ^ f->seed), 0x5Eu);
    if ((h & (uint32_t)(255 >> (f->wear * 2))) == 0u) {
      base_r += f->wear * 10;
      base_g += f->wear * 10;
      base_b += f->wear * 10;
    }
  }
  if (base_r > 255)
    base_r = 255;
  if (base_g > 255)
    base_g = 255;
  if (base_b > 255)
    base_b = 255;
  out.r = (uint8_t)base_r;
  out.g = (uint8_t)base_g;
  out.b = (uint8_t)base_b;
  out.a = 255;
  return out;
}

void c_cd_disc(lk_ccanvas *c, int cx, int cy, int r, int phase_bam,
               int light_bam, int gain, int flags, int seed) {
  int order, wear, groove, lod;
  int32_t hx, hy, cosp, sinp;
  int32_t hx14, hy14, cosp14, sinp14;
  int32_t invDome, invTrack;
  cd_colour_frame colour;
  int r2, x0, x1, y0, y1;
  if (c == 0)
    return;
  c_op_begin(c);
  if (r < C_CD_MIN_R || r > C_CD_MAX_R)
    return;
  if (gain < 0)
    gain = 0;
  if (gain > 255)
    gain = 255;
  flags &= 0xFF;
  seed &= 0xFF;
  order = flags & 3;
  if (order < 1)
    order = 1;
  if (order > 3)
    order = 3;
  wear = (flags >> 2) & 3;
  groove = (flags >> 4) & 1;
  lod = (flags >> 5) & 3;
  /* LOD caps the order loop (the per-pixel cost centre): LOD1 keeps 2
   * orders, LOD2 keeps 1 and drops the groove hash. LOD3 is FULL. */
  if (lod == 1 && order > 2)
    order = 2;
  if (lod == 2) {
    order = 1;
    groove = 0;
  }
  /* Key-light halfway vector + phase rotation, Q16 from the shared
   * table, folded to Q14 once per frame (never per pixel). */
  lk_bam_sincos(light_bam & 0xFFFF, &hy, &hx);
  lk_bam_sincos(phase_bam & 0xFFFF, &sinp, &cosp);
  hx14 = hx >> 2;
  hy14 = hy >> 2;
  cosp14 = cosp >> 2;
  sinp14 = sinp >> 2;
  /* The only divisions in the call: three reciprocals, once per frame.
   * Bounds: r >= 8, so invR <= 131072, invDome/invTrack fit int32, and
   * every per-pixel product below stays inside int32 (each bound is
   * derived in the loop comments). */
  r2 = r * r;
  invDome = (4096 * 65536) / r2;
  invTrack = (CD_GROOVE_N * 65536) / r2;
  {
    cd_colour_frame *f = &colour;
    f->r2 = r2;
    f->invDome = invDome;
    f->invTrack = invTrack;
    f->hx14 = hx14;
    f->hy14 = hy14;
    f->cosp14 = cosp14;
    f->sinp14 = sinp14;
    f->order = order;
    f->wear = wear;
    f->groove = groove;
    f->gain = gain;
    f->seed = seed;
  }
  /* The box is derived in 64 bits and intersected with the canvas before the
   * walk. `cx - r` / `cy + r` in `int` is signed-overflow UB for a centre near
   * INT_MAX/INT_MIN (`long` is 32-bit on the ILP32 target, so it is no help),
   * and the intersection with the canvas box is exactly the first gate c_plot
   * applies: every clipped-away pixel is rejected before `work` is touched, so
   * the accepted set, the dirty record and touched_pixels are unchanged. */
  {
    int64_t bx0 = (int64_t)cx - (int64_t)r, bx1 = (int64_t)cx + (int64_t)r;
    int64_t by0 = (int64_t)cy - (int64_t)r, by1 = (int64_t)cy + (int64_t)r;
    if (bx0 < 0)
      bx0 = 0;
    if (by0 < 0)
      by0 = 0;
    if (bx1 > (int64_t)c->w - 1)
      bx1 = (int64_t)c->w - 1;
    if (by1 > (int64_t)c->h - 1)
      by1 = (int64_t)c->h - 1;
    if (bx0 > bx1 || by0 > by1)
      return;
    x0 = (int)bx0;
    x1 = (int)bx1;
    y0 = (int)by0;
    y1 = (int)by1;
  }
  for (int y = y0; y <= y1; y++) {
    int64_t dy64 = (int64_t)y - (int64_t)cy;
    int dy, dy2;
    /* |dy| > r means rr = dx*dx + dy*dy > r2 for EVERY x in the row, which is
     * exactly the per-pixel `rr > r2` reject: skipping the row is the same
     * walk. It also keeps dy (and therefore rr) inside `int`: |dy| <= r <= 128,
     * so dx*dx + dy*dy <= 2*r2 < 2^15. */
    if (dy64 > (int64_t)r || dy64 < -(int64_t)r)
      continue;
    dy = (int)dy64;
    dy2 = dy * dy;
    /* Exact floor(sqrt(rr)) by incremental walk: rr(x) is a parabola
     * per row, so rpx drifts by ~1 per pixel; the two whiles converge
     * in ~0-2 iterations amortised (~5 ops/px). Row entry seeds rpx = r
     * (always within a short walk of the true value). rpx may exceed
     * 128 at skipped corners — the LUT is indexed only for rr <= r2
     * (rpx <= r <= 128 there). No sqrt, no division, exact. */
    uint32_t rpx = (uint32_t)r;
    for (int x = x0; x <= x1; x++) {
      int64_t dx64 = (int64_t)x - (int64_t)cx;
      int dx, rr;
      if (dx64 > (int64_t)r || dx64 < -(int64_t)r)
        continue;
      dx = (int)dx64;
      rr = dx * dx + dy2;
      while ((rpx + 1u) * (rpx + 1u) <= (uint32_t)rr)
        rpx++;
      while (rpx * rpx > (uint32_t)rr)
        rpx--;
      lk_rgba out;
      if (rr > r2)
        continue;
      /* Centre pixel: tangent undefined, hub plastic only (also
       * guards the LUT index: rpx >= 1 everywhere below). */
      if (rr == 0) {
        out.r = 10;
        out.g = 12;
        out.b = 20;
        out.a = 255;
        c_plot(c, x, y, out);
        continue;
      }
      out = cd_zone_colour(&colour, x, y, dx, dy, rr, rpx);
      c_plot(c, x, y, out);
    }
  }
}

