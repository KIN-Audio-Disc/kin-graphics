/* text_msdf.c — the ONE native wire-v8 text path.
 *
 * A bound MSDF face (gfx_msdf_face_view), a Q8 em, a BAM16 angle and the
 * pinned 12-byte Sepia shadow record go in. Sepia's ONE sampler emits shadow,
 * stroke and glyph coverage rows; this file folds those rows into ONE bounded
 * per-cell code (none/face/band/shadow), then calls c_plot ONCE per accepted
 * pixel. There is no bitmap '?' fallback, no host-side replay and no second
 * rasteriser: UTF-8 is decoded here once and the scalar is looked up by
 * Sepia's canonical codepoint rule.
 *
 * WIRE v8 TRANSFORM: the canvas matrix is applied to Q16 POINTS — the aligned
 * anchor and every glyph origin — with lk_xform_map_q16, never to an int16
 * glyph box. An identity, a translation or an orientation-preserving similarity
 * is exact: the matrix angle composes into run.angle_bam16, the recovered
 * uniform scale multiplies the em and the band/shadow distances, and the
 * linear part carries the advances. Shear/mirror/non-uniform/singular are
 * named refusals at the op boundary, never approximations. Vertical centring
 * is the caller's job: the wire owns only horizontal align.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

#define GFX_TEXT_RUN_MAX GFX_DOMAIN_TEXT_N_MAX
#define GFX_TEXT_ROW_BYTES GFX_DOMAIN_GRADIENT_POSITION_MAX /* 255: the wire cap */
/* The panel's whole box: one static, allocation-free sheet reused per glyph.
 * Sepia clips its rows to the canvas, so no event can fall outside it. */
static uint8_t g_text_cov[LK_COLOR_W * LK_COLOR_H];
static uint8_t g_text_cov_byte[LK_COLOR_W * LK_COLOR_H];

static int cov_priority(int code) {
  if (code == GFX_DOMAIN_TEXT_COVERAGE_FACE) return 3;
  if (code == GFX_DOMAIN_TEXT_COVERAGE_BAND) return 2;
  if (code == GFX_DOMAIN_TEXT_COVERAGE_SHADOW) return 1;
  return 0; /* none=0 < shadow=1 < band=2 < face=3 */
}

typedef struct {
  int x0, y0, x1, y1;
  int face_on, band_on;
} cov_box;

static void text_sincos(uint16_t angle, int32_t *s, int32_t *c) {
  lk_bam_sincos((int)angle, s, c);
}

/* Sepia emits pass rows; the band wins overlap, then the face, then the
 * shadow. One byte per destination pixel is the only coverage state. */
static void text_row(void *user, int pass, int x, int y, int w,
                     const uint8_t *coverage) {
  cov_box *box = (cov_box *)user;
  int code;
  int i;
  if (pass == SEPIA_PASS_STROKE) {
    if (!box->band_on) return;
    code = GFX_DOMAIN_TEXT_COVERAGE_BAND;
  } else if (pass == SEPIA_PASS_GLYPH) {
    if (!box->face_on) return;
    code = GFX_DOMAIN_TEXT_COVERAGE_FACE;
  } else {
    code = GFX_DOMAIN_TEXT_COVERAGE_SHADOW;
  }
  if (y < 0 || y >= LK_COLOR_H) {
    return;
  }
  for (i = 0; i < w; ++i) {
    int px = x + i;
    uint8_t old;
    if (px < 0 || px >= LK_COLOR_W) {
      continue;
    }
    if (box->x0 < 0 || px < box->x0) box->x0 = px;
    if (px > box->x1) box->x1 = px;
    if (box->y0 < 0 || y < box->y0) box->y0 = y;
    if (y > box->y1) box->y1 = y;
    if (coverage[i] == 0U) {
      continue;
    }
    old = g_text_cov[(size_t)y * LK_COLOR_W + (size_t)px];
    if (cov_priority(code) > cov_priority(old)) {
      g_text_cov[(size_t)y * LK_COLOR_W + (size_t)px] = (uint8_t)code;
      g_text_cov_byte[(size_t)y * LK_COLOR_W + (size_t)px] = coverage[i];
    } else if (code == (int)old && coverage[i] > g_text_cov_byte[
                   (size_t)y * LK_COLOR_W + (size_t)px]) {
      g_text_cov_byte[(size_t)y * LK_COLOR_W + (size_t)px] = coverage[i];
    }
  }
}

/* Canonical UTF-8 only: overlong C0/C1, surrogates and >U+10FFFF are
 * rejected. An invalid scalar advances ONE byte and draws nothing; there is
 * no replacement glyph and no cross-face fallback. */
static uint32_t text_scalar(const char *s, int n, int *used) {
  const uint8_t *p = (const uint8_t *)s;
  uint32_t cp;
  int k, need;
  *used = 1;
  if (n < 1) return 0xFFFFFFFFU;
  if (p[0] < 0x80U) return p[0];
  if (p[0] >= 0xC2U && p[0] <= 0xDFU) { need = 2; cp = p[0] & 0x1FU; }
  else if (p[0] >= 0xE0U && p[0] <= 0xEFU) { need = 3; cp = p[0] & 0x0FU; }
  else if (p[0] >= 0xF0U && p[0] <= 0xF4U) { need = 4; cp = p[0] & 0x07U; }
  else return 0xFFFFFFFFU; /* C0/C1 overlong, continuation byte or F5..FF */
  if (need > n) return 0xFFFFFFFFU;
  for (k = 1; k < need; ++k) {
    if ((p[k] & 0xC0U) != 0x80U) return 0xFFFFFFFFU;
    cp = (cp << 6) | (uint32_t)(p[k] & 0x3FU);
  }
  if ((need == 3 && cp < 0x800U) || (need == 4 && cp < 0x10000U) ||
      cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
    return 0xFFFFFFFFU;
  }
  *used = need;
  return cp;
}

/* Binary search the sorted 6-byte kern records from the bound face. */
static int text_kern(const gfx_msdf_face_view *view, uint32_t left,
                     uint32_t right) {
  uint32_t lo = 0U, hi = view->face.kern_count;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2U;
    const sepia_kern_t *k = &view->face.kerns[mid];
    uint64_t key = ((uint64_t)k->left_cp << 16) | (uint64_t)k->right_cp;
    uint64_t want = ((uint64_t)left << 16) | (uint64_t)right;
    if (key == want) return (int)k->kern_fu;
    if (key < want) lo = mid + 1U; else hi = mid;
  }
  return 0;
}

static int16_t sat16(int64_t v) {
  if (v < -32768) return -32768;
  if (v > 32767) return 32767;
  return (int16_t)v;
}

/* Scale a Q8 field by the recovered Q16 similarity. The caller chooses the
 * domain: em must REFUSE outside its generated bounds, while the stroke band
 * and the shadow distances CLAMP to theirs. Rounding to nearest keeps an
 * identity (scale == LK_XFORM_ONE) byte-identical. */
static int text_scale_em(uint16_t v, uint32_t scale, uint16_t *out) {
  int64_t n;
  if (scale == 0U || v < GFX_DOMAIN_TEXT_EM_Q8_MIN) {
    return 0;
  }
  n = ((int64_t)v * (int64_t)scale + LK_XFORM_HALF) / (int64_t)LK_XFORM_ONE;
  if (n < GFX_DOMAIN_TEXT_EM_Q8_MIN || n > GFX_DOMAIN_TEXT_EM_Q8_MAX) {
    return 0;
  }
  *out = (uint16_t)n;
  return 1;
}

static int16_t text_scale_i16_q8(int16_t v, uint32_t scale) {
  int64_t n = ((int64_t)v * (int64_t)scale + (v >= 0 ? LK_XFORM_HALF
                                                     : -LK_XFORM_HALF)) /
              (int64_t)LK_XFORM_ONE;
  return sat16(n);
}

static uint16_t text_scale_u16_q8(uint16_t v, uint32_t scale) {
  int64_t n = ((int64_t)v * (int64_t)scale + LK_XFORM_HALF) /
              (int64_t)LK_XFORM_ONE;
  if (n < 0) return 0U;
  if (n > 65535) return 65535U;
  return (uint16_t)n;
}

static lk_rgba scaled_ink(lk_rgba ink, uint8_t coverage) {
  ink.a = (uint8_t)(((unsigned)ink.a * (unsigned)coverage + 127U) / 255U);
  return ink;
}

void c_text_msdf(lk_ccanvas *c, const void *face_view, int x, int y,
                 uint16_t angle_bam16, uint16_t em_q8, int align,
                 const char *text, int n, int tracking_q8, int word_q8,
                 int flags, lk_rgba face, lk_rgba band, lk_rgba shadow_ink,
                 int face_on, int band_on, int band_weight) {
  const gfx_msdf_face_view *view = (const gfx_msdf_face_view *)face_view;
  const lk_xform *m = c_xform(c);
  const sepia_glyph_t *glyph[GFX_TEXT_RUN_MAX];
  uint32_t scalar[GFX_TEXT_RUN_MAX];
  int64_t advance[GFX_TEXT_RUN_MAX];
  int count = 0;
  int64_t total = 0;
  int64_t anchor_x, anchor_y;
  int64_t mapped_anchor_x, mapped_anchor_y;
  sepia_ctx_t ctx;
  sepia_shadow_t sh;
  uint8_t row[GFX_TEXT_ROW_BYTES];
  int32_t sin_q16, cos_q16;
  uint16_t run_angle, draw_em, matrix_angle;
  uint32_t scale;
  int i, used, trim = 0;
  cov_box box;

  if (c == 0 || view == 0 || view->face.glyphs == 0 || text == 0 ||
      n < 1 || n > (int)GFX_TEXT_RUN_MAX || em_q8 < GFX_DOMAIN_TEXT_EM_Q8_MIN ||
      align < (int)GFX_DOMAIN_TEXT_ALIGN_MIN ||
      align > (int)GFX_DOMAIN_TEXT_ALIGN_MAX ||
      band_weight < 0 ||
      band_weight > (int)GFX_DOMAIN_STYLE_TEXT_STROKE_WEIGHT_MAX) {
    return;
  }
  if (c->w > LK_COLOR_W || c->h > LK_COLOR_H) {
    return;
  }
  if ((flags & (int)GFX_DOMAIN_TEXT_FLAG_KNOWN) != 0) {
    return; /* named-refused by the executor before this verb */
  }
  /* THE TRANSFORM GATE, repeated defensively: the executor names the reason
   * first, and a direct caller of this verb gets a silent no-op rather than a
   * decomposition Sepia cannot represent exactly. */
  if (!lk_xform_is_similarity(m)) {
    return;
  }
  scale = lk_xform_scale_q16(m);
  matrix_angle = lk_xform_angle_bam16(m);
  if (!text_scale_em(em_q8, scale, &draw_em)) {
    return;
  }
  run_angle = (uint16_t)(angle_bam16 + matrix_angle);
  /* The advance vector is laid out in the run's OWN angle; the matrix then
   * maps the resulting Q16 glyph-origin point. That carries the matrix's
   * rotation and uniform scale into the spacing without a second trig call.
   * run.angle_bam16 is the composed orientation of each glyph cell. */
  lk_bam_sincos((int)angle_bam16, &sin_q16, &cos_q16);
  if (angle_bam16 == 0U) { sin_q16 = 0; cos_q16 = LK_XFORM_ONE; }
  if ((flags & GFX_DOMAIN_TEXT_FLAG_TRIM_LEFT) != 0) {
    while (trim < n && text[trim] == ' ') ++trim;
  }
  i = trim;
  while (i < n) {
    uint32_t cp = text_scalar(text + i, n - i, &used);
    i += used;
    scalar[count] = cp;
    glyph[count] = sepia_glyph_by_codepoint(&view->face, cp);
    advance[count] = total;
    if (glyph[count] != 0) {
      int kern = (count > 0 && scalar[count - 1] != 0xFFFFFFFFU)
                     ? text_kern(view, scalar[count - 1], cp) : 0;
      int64_t step = ((int64_t)glyph[count]->adv_fu * (int64_t)em_q8 *
                      LK_XFORM_ONE) / ((int64_t)view->face.upm << 8);
      step += ((int64_t)tracking_q8 + (cp == 0x20U ? (int64_t)word_q8 : 0)) * 256;
      step += ((int64_t)kern * (int64_t)em_q8 * LK_XFORM_ONE) /
              ((int64_t)view->face.upm << 8);
      total += step;
      if (total < 0) total = 0;
    }
    count++;
  }
  if (total <= 0) return;
  anchor_x = (int64_t)x * LK_XFORM_ONE;
  anchor_y = (int64_t)y * LK_XFORM_ONE;
  if (align == 1) anchor_x -= total / 2;
  else if (align == 2) anchor_x -= total;
  /* Align is caller-side horizontal layout in the run's own space; mapping
   * the ALIGNED anchor is what makes a centred run stay centred under a
   * rotation. Vertical centring is not a wire field. */
  lk_xform_map_q16(m, anchor_x, anchor_y, &mapped_anchor_x,
                   &mapped_anchor_y);
  ctx.sincos = text_sincos;
  ctx.atlas = view->atlas;
  ctx.atlas_w = view->atlas_w;
  ctx.atlas_h = view->atlas_h;
  ctx.panel_w = c->w;
  ctx.panel_h = c->h;
  ctx.row_bytes = (int)sizeof(row);
  {
    uint8_t *p = (uint8_t *)&sh;
    size_t k;
    for (k = 0U; k < sizeof(sh); ++k) p[k] = 0U;
  }
  {
    lk_text_shadow s = c_pen_text_shadow(c);
    sh.enable = s.enable; sh.colour = s.colour; sh.opacity = s.opacity;
    sh.reserved = 0U;
    sh.angle_bam16 = (uint16_t)(s.angle_bam16 + matrix_angle);
    sh.distance_q8 = text_scale_i16_q8(s.distance_q8, scale);
    sh.blur_q8 = text_scale_u16_q8(s.blur_q8, scale);
    sh.grow_q8 = text_scale_i16_q8(s.grow_q8, scale);
  }
  if (band_weight > 0) {
    int64_t w = ((int64_t)band_weight * (int64_t)scale + LK_XFORM_HALF) /
                (int64_t)LK_XFORM_ONE;
    if (w < 0) w = 0;
    if (w > GFX_DOMAIN_STYLE_TEXT_STROKE_WEIGHT_MAX) {
      w = GFX_DOMAIN_STYLE_TEXT_STROKE_WEIGHT_MAX;
    }
    band_weight = (int)w;
  }
  c_op_begin(c);
  for (i = 0; i < count; ++i) {
    sepia_run_t run;
    int64_t px, py;
    if (glyph[i] == 0) continue; /* invalid/unmapped: advance, draw nothing */
    if (advance[i] == 0) {
      /* The origin IS the aligned anchor: one map, no second rounding. */
      px = mapped_anchor_x;
      py = mapped_anchor_y;
    } else {
      int64_t base_x = anchor_x + (advance[i] * (int64_t)cos_q16) /
                                  LK_XFORM_ONE;
      int64_t base_y = anchor_y + (advance[i] * (int64_t)sin_q16) /
                                  LK_XFORM_ONE;
      lk_xform_map_q16(m, base_x, base_y, &px, &py);
    }
    run.atlas_index = glyph[i]->atlas_index;
    run.x = sat16(px >> 16);
    run.y = sat16(py >> 16);
    run.angle_bam16 = run_angle;
    run.em_q8 = draw_em;
    run.color = 0U;
    run.flags = (uint8_t)((flags & GFX_DOMAIN_TEXT_FLAG_NO_OPTICAL) != 0
                              ? SEPIA_RUN_NO_OPTICAL : 0U);
    run.frac_x = (uint8_t)((px >> 8) & 0xFFU);
    run.frac_y = (uint8_t)((py >> 8) & 0xFFU);
    box.x0 = -1; box.y0 = -1; box.x1 = -1; box.y1 = -1;
    box.face_on = face_on; box.band_on = band_on;
    for (size_t k = 0; k < sizeof(g_text_cov); ++k) {
      g_text_cov[k] = 0U;
      g_text_cov_byte[k] = 0U;
    }
    sepia_draw_run_stroked(&ctx, &view->face, &run, &sh,
                           band_on ? (uint8_t)band_weight : 0U,
                           row, text_row, &box);
    if (box.x0 < 0 || box.y0 < 0) continue;
    for (int yy = box.y0; yy <= box.y1; ++yy) {
      for (int xx = box.x0; xx <= box.x1; ++xx) {
        uint8_t code = g_text_cov[(size_t)yy * LK_COLOR_W + (size_t)xx];
        lk_rgba ink;
        if (code == 0U) continue;
        if (code == GFX_DOMAIN_TEXT_COVERAGE_FACE) ink = face;
        else if (code == GFX_DOMAIN_TEXT_COVERAGE_BAND) ink = band;
        else ink = shadow_ink;
        ink = scaled_ink(ink,
              g_text_cov_byte[(size_t)yy * LK_COLOR_W + (size_t)xx]);
        c_plot(c, xx, yy, ink);
      }
    }
  }
}

int gfx_text_msdf_res(lk_ccanvas *c, const gfx_res_store *store, int x, int y,
                      int font, uint16_t angle_bam16, uint16_t em_q8, int align,
                      const char *text, int n, int tracking_q8, int word_q8,
                      int flags, lk_rgba face, lk_rgba band,
                      int face_on, int band_on, int band_weight,
                      const char **why) {
  gfx_msdf_face_view view;
  lk_text_shadow s = c_pen_text_shadow(c);
  lk_rgba shadow_ink;
  uint16_t scaled_em;
  /* The executor names the exact similarity failure first. This second gate
   * is the domain half: a similarity with a scale too large or too small to
   * keep the Q8 em in its generated range is refused, not silently clamped.
   */
  if (!lk_xform_is_similarity(c_xform(c))) {
    *why = "text: the transform matrix is not a similarity";
    return 0;
  }
  if (!text_scale_em(em_q8, lk_xform_scale_q16(c_xform(c)), &scaled_em)) {
    *why = "text: the transform scales em outside the Q8 domain";
    return 0;
  }
  if (!gfx_res_view_msdf_face(store, (uint8_t)font, &view)) {
    *why = "text: no MSDF face bound for this font (FONT_FACE HAS_MSDF + a "
           "committed MSDF resource are required)";
    return 0;
  }
  if (s.colour > 2U || s.reserved != 0U) {
    *why = "text: the text_shadow state is outside its generated domain";
    return 0;
  }
  shadow_ink = face;
  if (s.colour == 1U) shadow_ink = c_pen_stroke_rgba(c);
  else if (s.colour == 2U) shadow_ink = c_pen_text_rgba(c);
  shadow_ink.a = (uint8_t)(((unsigned)shadow_ink.a * (unsigned)s.opacity + 127U) / 255U);
  c_text_msdf(c, &view, x, y, angle_bam16, em_q8, align, text, n,
              tracking_q8, word_q8, flags, face, band, shadow_ink,
              face_on, band_on, band_weight);
  return 1;
}
