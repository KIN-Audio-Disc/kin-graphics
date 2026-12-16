/* sepia_raster.c — the MSDF sampler: a run and an atlas go in, 8-bit coverage
 * rows come out. No palette, canvas, file, heap, float or libm.
 *
 * The formulas are the committed GLYPH_RUN §2.5 contract. Every derived
 * coordinate is int64_t; divisions truncate toward zero, with explicit
 * floor_q16/ceil_q16 on the destination AABB. Bilinear weights sum to 256,
 * the median of three channels keeps MSDF corners sharp, and coverage is the
 * size-dependent linear ramp. The shadow pass is the SAME function with a
 * moved pen, a threshold shift and a wider ramp; all-zero shadow fields are
 * exact identities, so shadow-off cannot move a byte. The stroke pass is that
 * same function with a bounded band rule around d=0; weight 0 is an exact
 * identity, and an over-wide band is a refusal before any row.
 */
#include "sepia/sepia.h"

#define SEPIA_ONE_Q16 ((int64_t)65536)

typedef struct {
  int64_t dx_q16; /* pen offset in panel space */
  int64_t dy_q16;
  int bias_add;   /* distance-threshold shift (grow) */
  int slack_px;      /* destination-box expansion */
  int pass_id;       /* SEPIA_PASS_SHADOW, _GLYPH or _STROKE */
  uint8_t stroke_px; /* 0 = fill/shadow ramp; else TOTAL band width */
} sepia_pass_t;

static int64_t floor_q16(int64_t v) {
  int64_t q = v / SEPIA_ONE_Q16;
  if (v < 0 && q * SEPIA_ONE_Q16 != v)
    q -= 1;
  return q;
}

static int64_t ceil_q16(int64_t v) {
  int64_t q = v / SEPIA_ONE_Q16;
  if (v > 0 && q * SEPIA_ONE_Q16 != v)
    q += 1;
  return q;
}

/* Two 1-D lerps, +128>>8, identical on host and wasm. */
static int bilinear_u8(int v00, int v10, int v01, int v11, int fx8, int fy8) {
  int top = (v00 * (256 - fx8) + v10 * fx8 + 128) >> 8;
  int bot = (v01 * (256 - fx8) + v11 * fx8 + 128) >> 8;
  return (top * (256 - fy8) + bot * fy8 + 128) >> 8;
}

static int median3(int a, int b, int c) {
  if (a > b) {
    int t = a;
    a = b;
    b = t;
  }
  if (b > c)
    b = c;
  return a > b ? a : b;
}

static int ceil_px_q8(int v) {
  int a = v < 0 ? -v : v;
  return (a + 255) >> 8;
}

static int ceil_px_q16(int64_t v) {
  int64_t a = v < 0 ? -v : v;
  return (int)((a + 65535) / SEPIA_ONE_Q16);
}

/* One pass. `ramp_q8` is the distance-to-coverage ramp for this face at this
 * run's em; the shadow pass supplies a widened one. Glyph and shadow share
 * this function byte for byte — only `pass` and `ramp_q8` differ. */
static int raster_pass(const sepia_ctx_t *ctx, const sepia_font_t *face,
                       const sepia_glyph_t *g, const sepia_run_t *run,
                       const sepia_pass_t *pass, int64_t ramp_q8,
                       uint8_t *row, sepia_row_fn emit, void *user) {
  int32_t sin_q16 = 0;
  int32_t cos_q16 = (int32_t)SEPIA_ONE_Q16;
  /* TRUE Q8: the run's em_q8 is a Q8 pixel size, not a whole pixel with a
   * decorative fraction. Scaling, bearings and the ramp all use the Q8 value;
   * integer-multiplied em values keep their historical bytes exactly. */
  int64_t em_q8 = run->em_q8;
  int64_t em_bake_q8 = (int64_t)face->bake_px << 8;
  int w_px = (int)g->w_px;
  int h_px = (int)g->h_px;
  int64_t scale_q16 = (em_q8 << 16) / em_bake_q8;
  int bias_px = 0;
  int64_t pen_x_q16 = ((int64_t)run->x << 16) + ((int64_t)run->frac_x << 8);
  int64_t pen_y_q16 = ((int64_t)run->y << 16) + ((int64_t)run->frac_y << 8);
  int64_t ink_x, ink_y, ink_w, ink_h;
  int64_t bx0, bx1, by0, by1;
  int row_count = 0;

  pen_x_q16 += pass->dx_q16;
  pen_y_q16 += pass->dy_q16;

  /* Optical weight is zero at em >= bake; a NO_OPTICAL run is the field
   * verbatim. The bias is compared and accumulated in Q8, so a fractional
   * em moves the optical weight by its fraction instead of vanishing. */
  if ((run->flags & SEPIA_RUN_NO_OPTICAL) == 0u && em_bake_q8 > em_q8) {
    int64_t bias_q8 = ((em_bake_q8 - em_q8) *
                       (int64_t)SEPIA_OPTICAL_K_Q8) / em_bake_q8;
    if (bias_q8 > (int64_t)SEPIA_OPTICAL_MAX_Q8)
      bias_q8 = (int64_t)SEPIA_OPTICAL_MAX_Q8;
    bias_px = (int)(bias_q8 >> 8);
  }

  ink_x = ((int64_t)g->bear_x_fu * em_q8 * SEPIA_ONE_Q16) /
          ((int64_t)face->upm << 8);
  ink_y = ((int64_t)g->bear_y_fu * em_q8 * SEPIA_ONE_Q16) /
          ((int64_t)face->upm << 8);
  ink_w = (int64_t)w_px * scale_q16;
  ink_h = (int64_t)h_px * scale_q16;

  /* Angle 0 is the exact identity: gyrfalcon's table has cos(0)=65534, which
   * would move a supposedly upright line by a fraction of a pixel. */
  if (run->angle_bam16 != 0u)
    ctx->sincos(run->angle_bam16, &sin_q16, &cos_q16);

  {
    int64_t cxs[4], cys[4], minx, maxx, miny, maxy;
    int k;
    cxs[0] = ink_x;
    cys[0] = ink_y;
    cxs[1] = ink_x + ink_w;
    cys[1] = ink_y;
    cxs[2] = ink_x;
    cys[2] = ink_y + ink_h;
    cxs[3] = ink_x + ink_w;
    cys[3] = ink_y + ink_h;
    minx = maxx = 0;
    miny = maxy = 0;
    for (k = 0; k < 4; k++) {
      int64_t rx = (cxs[k] * (int64_t)cos_q16 - cys[k] * (int64_t)sin_q16) /
                   SEPIA_ONE_Q16;
      int64_t ry = (cxs[k] * (int64_t)sin_q16 + cys[k] * (int64_t)cos_q16) /
                   SEPIA_ONE_Q16;
      if (k == 0 || rx < minx)
        minx = rx;
      if (k == 0 || rx > maxx)
        maxx = rx;
      if (k == 0 || ry < miny)
        miny = ry;
      if (k == 0 || ry > maxy)
        maxy = ry;
    }
    bx0 = floor_q16(pen_x_q16 + minx);
    bx1 = ceil_q16(pen_x_q16 + maxx);
    by0 = floor_q16(pen_y_q16 + miny);
    by1 = ceil_q16(pen_y_q16 + maxy);
  }

  /* One pixel of slack for rotated corners; a shadow adds the reach of its
   * offset, grow and blur so the halo is not cut off by the AABB. */
  bx0 -= 1 + (int64_t)pass->slack_px;
  by0 -= 1 + (int64_t)pass->slack_px;
  bx1 += 1 + (int64_t)pass->slack_px;
  by1 += 1 + (int64_t)pass->slack_px;
  if (bx0 < 0)
    bx0 = 0;
  if (by0 < 0)
    by0 = 0;
  if (bx1 > (int64_t)ctx->panel_w)
    bx1 = (int64_t)ctx->panel_w;
  if (by1 > (int64_t)ctx->panel_h)
    by1 = (int64_t)ctx->panel_h;
  if (bx0 >= bx1 || by0 >= by1)
    return 0;
  /* The row buffer is the consumer's; a wider row would corrupt its state. */
  if (bx1 - bx0 > (int64_t)ctx->row_bytes)
    return 0;

  for (int64_t py = by0; py < by1; py++) {
    int n = 0;
    int64_t dy_q16 = (py * SEPIA_ONE_Q16 + 32768) - pen_y_q16;
    for (int64_t px = bx0; px < bx1; px++) {
      uint8_t cov = 0;
      int64_t dx_q16 = (px * SEPIA_ONE_Q16 + 32768) - pen_x_q16;
      int64_t gx_q16 =
          (dx_q16 * (int64_t)cos_q16 + dy_q16 * (int64_t)sin_q16) /
          SEPIA_ONE_Q16;
      int64_t gy_q16 =
          (-dx_q16 * (int64_t)sin_q16 + dy_q16 * (int64_t)cos_q16) /
          SEPIA_ONE_Q16;
      int64_t u_q16 = gx_q16 - ink_x;
      int64_t v_q16 = gy_q16 - ink_y;
      if (u_q16 >= 0 && v_q16 >= 0 && u_q16 < ink_w && v_q16 < ink_h) {
        int64_t tx_q16 = u_q16 * SEPIA_ONE_Q16 / scale_q16;
        int64_t ty_q16 = v_q16 * SEPIA_ONE_Q16 / scale_q16;
        int tx = (int)(tx_q16 >> 16);
        int ty = (int)(ty_q16 >> 16);
        int fx8 = (int)((tx_q16 >> 8) & 255);
        int fy8 = (int)((ty_q16 >> 8) & 255);
        int tx1, ty1;
        const uint8_t *row_a, *row_b, *ta, *ta1, *tb, *tb1;
        int ch, med[3], median, d, cv;
        if (tx > w_px - 1)
          tx = w_px - 1;
        if (ty > h_px - 1)
          ty = h_px - 1;
        tx1 = tx + 1 < w_px ? tx + 1 : tx;
        ty1 = ty + 1 < h_px ? ty + 1 : ty;
        row_a = ctx->atlas +
                (((size_t)g->atlas_y + (size_t)ty) * (size_t)ctx->atlas_w *
                     3u +
                 ((size_t)g->atlas_x + (size_t)tx) * 3u);
        row_b = ctx->atlas +
                (((size_t)g->atlas_y + (size_t)ty1) * (size_t)ctx->atlas_w *
                     3u +
                 ((size_t)g->atlas_x + (size_t)tx) * 3u);
        ta = row_a;
        tb = row_b;
        ta1 = row_a + (size_t)(tx1 - tx) * 3u;
        tb1 = row_b + (size_t)(tx1 - tx) * 3u;
        for (ch = 0; ch < 3; ch++)
          med[ch] = bilinear_u8(ta[ch], ta1[ch], tb[ch], tb1[ch], fx8, fy8);
        median = median3(med[0], med[1], med[2]);
        d = median - 128 + bias_px + pass->bias_add;
        if (pass->stroke_px == 0u) {
          cv = (int)(128 + ((int64_t)d * ramp_q8) / 256);
        } else {
          /* d -> signed screen px in Q8. A field unit is
           * pxrange_px*em/(128*bake) screen px, and ramp_q8 is
           * pxrange_px*em*256/bake, so the factor is ramp_q8/128.
           * edge >= +128 is solid, edge <= -128 empty: a one-pixel ramp at
           * each edge of the requested [-w/2, +w/2] screen band. */
          int64_t dist_q8 = ((int64_t)d * ramp_q8) / 128;
          int64_t half_q8 = (int64_t)pass->stroke_px * 128;
          if (dist_q8 < 0)
            dist_q8 = -dist_q8;
          cv = (int)(128 + half_q8 - dist_q8);
        }
        if (cv < 0)
          cv = 0;
        else if (cv > 255)
          cv = 255;
        cov = (uint8_t)cv;
      }
      row[n] = cov;
      n++;
    }
    if (n > 0) {
      emit(user, pass->pass_id, (int)bx0, (int)py, n, row);
      row_count++;
    }
  }
  return row_count > 0 ? 1 : 0;
}

int sepia_draw_run_stroked(const sepia_ctx_t *ctx, const sepia_font_t *face,
                           const sepia_run_t *run,
                           const sepia_shadow_t *shadow,
                           uint8_t stroke_weight_px, uint8_t *row,
                           sepia_row_fn emit, void *user) {
  const sepia_glyph_t *g;
  sepia_pass_t glyph_pass = {0, 0, 0, 0, SEPIA_PASS_GLYPH, 0u};
  sepia_pass_t sh_pass = {0, 0, 0, 0, SEPIA_PASS_SHADOW, 0u};
  sepia_pass_t stroke_pass = {0, 0, 0, 0, SEPIA_PASS_STROKE, 0u};
  int64_t scale_q16, glyph_ramp_q8, shadow_ramp_q8;
  int64_t em_q8, em_bake_q8;
  int w_px, h_px;
  int result = 0;
  int has_shadow = 0;

  if (ctx == 0 || ctx->sincos == 0 || ctx->atlas == 0 || ctx->row_bytes <= 0 ||
      ctx->panel_w <= 0 || ctx->panel_h <= 0 || face == 0 || run == 0 ||
      row == 0 || emit == 0)
    return 0;
  /* A named refusal: never a clipped approximation of a wider band. The
   * check precedes every emit, so a refused draw also writes no row. */
  if (stroke_weight_px > SEPIA_STROKE_WEIGHT_MAX)
    return 0;
  if (face->bake_px == 0 || face->upm < SEPIA_UPM_MIN ||
      face->upm > SEPIA_UPM_MAX)
    return 0;
  g = sepia_glyph_by_slot(face, run->atlas_index);
  if (g == 0 || (g->flags & 1u) == 0u)
    return 0;
  w_px = (int)g->w_px;
  h_px = (int)g->h_px;
  if (w_px <= 0 || h_px <= 0)
    return 0;
  if ((int64_t)g->atlas_x + w_px > (int64_t)ctx->atlas_w ||
      (int64_t)g->atlas_y + h_px > (int64_t)ctx->atlas_h)
    return 0;
  if (run->em_q8 < (1u << 8))
    return 0; /* less than one Q8 pixel is a named refusal, not a round-up */
  em_q8 = run->em_q8;
  em_bake_q8 = (int64_t)face->bake_px << 8;
  scale_q16 = (em_q8 << 16) / em_bake_q8;
  if (scale_q16 <= 0)
    return 0;
  glyph_ramp_q8 = ((int64_t)face->pxrange_q8 * em_q8) / em_bake_q8;
  (void)scale_q16; /* computed here for the scale>0 refusal, used per pass */
  if (stroke_weight_px != 0u) {
    /* A zero pxrange has no distance-to-pixel conversion for the band. */
    if (glyph_ramp_q8 <= 0)
      return 0;
    stroke_pass.stroke_px = stroke_weight_px;
    stroke_pass.slack_px = (int)((stroke_weight_px + 1u) / 2u);
  }

  /* The shadow is the FIRST pass: a glyph composites over its own halo in
   * call order, exactly as two rects would. The band follows it and the
   * glyph covers its own interior, which is the fill's half of the band. */
  if (shadow == 0 || shadow->enable == 0u || shadow->opacity == 0u) {
    if (stroke_pass.stroke_px != 0u &&
        raster_pass(ctx, face, g, run, &stroke_pass, glyph_ramp_q8, row, emit,
                    user))
      result |= SEPIA_DREW_STROKE;
    if (raster_pass(ctx, face, g, run, &glyph_pass, glyph_ramp_q8, row, emit, user))
      result |= SEPIA_DREW_GLYPH;
    return result;
  }

  {
    int32_t sin_q16 = 0;
    int32_t cos_q16 = (int32_t)SEPIA_ONE_Q16;
    int64_t dist_q16 = (int64_t)shadow->distance_q8 << 8;
    int reach, reach_y;
    if (shadow->angle_bam16 != 0u)
      ctx->sincos(shadow->angle_bam16, &sin_q16, &cos_q16);
    sh_pass.dx_q16 = (dist_q16 * (int64_t)cos_q16) / SEPIA_ONE_Q16;
    sh_pass.dy_q16 = (dist_q16 * (int64_t)sin_q16) / SEPIA_ONE_Q16;
    reach = ceil_px_q16(sh_pass.dx_q16);
    reach_y = ceil_px_q16(sh_pass.dy_q16);
    if (reach_y > reach)
      reach = reach_y;
    sh_pass.slack_px = ceil_px_q8((int)shadow->grow_q8) +
                       ceil_px_q8((int)shadow->blur_q8) + reach;
    sh_pass.bias_add = 0;
    if (glyph_ramp_q8 > 0)
      sh_pass.bias_add =
          (int)(((int64_t)shadow->grow_q8 * 128) / glyph_ramp_q8);
    shadow_ramp_q8 =
        (glyph_ramp_q8 << 8) / (256 + (int64_t)shadow->blur_q8);
    has_shadow = 1;
  }
  if (has_shadow &&
      raster_pass(ctx, face, g, run, &sh_pass, shadow_ramp_q8, row, emit, user))
    result |= SEPIA_DREW_SHADOW;
  if (stroke_pass.stroke_px != 0u &&
      raster_pass(ctx, face, g, run, &stroke_pass, glyph_ramp_q8, row, emit,
                  user))
    result |= SEPIA_DREW_STROKE;
  if (raster_pass(ctx, face, g, run, &glyph_pass, glyph_ramp_q8, row, emit, user))
    result |= SEPIA_DREW_GLYPH;
  return result;
}

int sepia_draw_run(const sepia_ctx_t *ctx, const sepia_font_t *face,
                   const sepia_run_t *run, const sepia_shadow_t *shadow,
                   uint8_t *row, sepia_row_fn emit, void *user) {
  return sepia_draw_run_stroked(ctx, face, run, shadow, 0u, row, emit, user);
}
