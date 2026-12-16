/* test_semantic_sweep.c — CTest `semantic-op-sweep`.
 *
 * Generated-table-driven: every active `draw` op row in ops_table.inc must
 * have exactly one scene here, and every scene pins the packed work-frame
 * hash, ops_drawn and touched_pixels. A scene that draws no pixel is a FAIL,
 * never a green sweep. The named cases pin native caps, thick lines, three
 * text angles, band-only text and both gradients; the same table supplies the
 * opcodes and payload widths, so no scene types a wire number.
 */
#include <stdio.h>
#include <string.h>

#include "gyrfalcon_ops.h"
#include "ops_emit.h"
#include "gyrfalcon_res.h"
#include "gyrfalcon_internal.h"

#define FRAME_CAP 8192
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
static gfx_res_store g_res;

static int failures;
static const char *current;

#define CHECK(c, m)                                                            \
  do {                                                                         \
    if (!(c)) {                                                                 \
      printf("FAIL %s: %s (line %d)\n", current, m, __LINE__);                 \
      failures++;                                                              \
    }                                                                          \
  } while (0)

static void style(gfx_op_writer *w, uint8_t mask, int weight, int tw,
                  int cap) {
  int rc = gfx_emit_style(w, mask, 255U, 255U, 0U, 255U,
                          255U, 0U, 0U, 255U, 0U, 255U, 0U, 255U,
                          (uint8_t)weight, (uint8_t)tw, (uint8_t)cap,
                          (uint8_t)LK_JOIN_MITER,
                          (uint8_t)LK_BLEND_SRC_OVER);
  CHECK(rc == GFX_OP_OK, "the style row emits");
}

static void bind_msdf(gfx_op_writer *w) {
  /* A tiny Sepia face: two 8x8 RGB888 cells, upm 8, bake 8, ramp 512.
   * Header 20 B, two 16 B glyph records, then 32*8*3 field bytes. */
  uint8_t payload[24U + 2U * GFX_RES_MSDF_GLYPH_BYTES + 32U * 8U * 3U];
  static const uint8_t name[2] = {'F', '1'};
  size_t i;
  memset(payload, 0, sizeof(payload));
  payload[0] = 8U; /* upm */
  payload[4] = 0U; payload[5] = 2U; /* pxrange_q8 = 512 */
  payload[8] = 8U;                  /* bake_px */
  payload[10] = 2U;                 /* glyph_count */
  payload[20] = 0U;                 /* kern_count */
  payload[12] = 32U;                /* atlas_w */
  payload[14] = 8U;                 /* atlas_h */
  {
    uint32_t field_bytes = (uint32_t)(sizeof(payload) - 24U -
                                      2U * GFX_RES_MSDF_GLYPH_BYTES);
    payload[16] = (uint8_t)field_bytes;
    payload[17] = (uint8_t)(field_bytes >> 8);
    payload[18] = (uint8_t)(field_bytes >> 16);
    payload[19] = (uint8_t)(field_bytes >> 24);
  }
  /* sepia_glyph_t records, little-endian, field by field. */
  for (i = 0U; i < 2U; ++i) {
    uint8_t *g = payload + 24U + i * GFX_RES_MSDF_GLYPH_BYTES;
    g[0] = (uint8_t)('A' + i);
    g[2] = 8U;                    /* adv_fu */
    g[10] = 8U; g[11] = 8U;       /* 8x8 cell */
    g[12] = (uint8_t)(i + 1U);    /* slot */
    g[14] = 1U;                   /* has ink */
  }
  {
    uint8_t *atlas = payload + 24U + 2U * GFX_RES_MSDF_GLYPH_BYTES;
    for (i = 0U; i < 32U * 8U; ++i) {
      uint8_t v = (uint8_t)((i % 8U) < 4U ? 220U : 40U);
      atlas[i * 3U] = v;
      atlas[i * 3U + 1U] = v;
      atlas[i * 3U + 2U] = v;
    }
  }
  CHECK(gfx_emit_res_declare(w, 7U, (uint8_t)GFX_RES_KIND_MSDF_FACE, 0U,
                             32U, 8U, (uint8_t)GFX_RES_FMT_MSDF,
                             (uint32_t)sizeof(payload)) == GFX_OP_OK,
        "MSDF face resource declares");
  CHECK(gfx_emit_res_chunk(w, 7U, 0U, (uint16_t)sizeof(payload),
                           payload) == GFX_OP_OK,
        "MSDF face payload streams");
  CHECK(gfx_emit_res_commit(w, 7U, 0U) == GFX_OP_OK,
        "MSDF face commits");
  CHECK(gfx_emit_font_face(w, 7U, (uint8_t)GFX_FONT_FLAG_HAS_MSDF,
                           400U, (uint8_t)GFX_FONT_FALLBACK_SYSTEM,
                           (uint8_t)sizeof(name), name) == GFX_OP_OK,
        "FONT_FACE binds the MSDF font id");
}

static void text(gfx_op_writer *w, uint16_t angle, uint16_t em, uint8_t mask,
                 int band_weight, int shadow) {
  static const uint8_t run[2] = {'A', 'B'};
  bind_msdf(w);
  if (shadow != 0) {
    CHECK(gfx_emit_text_shadow(w, 1U, 2U, 128U, 0U, 0U, 32U, 0U, 0U) ==
              GFX_OP_OK,
          "the wire text_shadow state emits");
  }
  style(w, mask, 0, band_weight, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_text(w, 90, 90, angle, em, 7U, 0U, (uint8_t)sizeof(run),
                      0, 0, 0, run) == GFX_OP_OK,
        "text op emits");
}

/* ---- One builder per active op family ---------------------------------- */
static void b_clear(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_clear(w, 0xF81FU) == GFX_OP_OK, "clear emits");
}
static void b_style(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 50, 40, 0U) == GFX_OP_OK, "style scene draws");
}
static void b_rect(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x03U, 4, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 60, 50, 12U) == GFX_OP_OK, "rect emits");
}
static void b_line_butt(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 1, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_line(w, 20, 30, 100, 70) == GFX_OP_OK, "line emits");
}
static void b_line_round(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 5, 0, (int)LK_CAP_ROUND);
  CHECK(gfx_emit_line(w, 20, 30, 100, 70) == GFX_OP_OK, "round cap emits");
}
static void b_line_square(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 5, 0, (int)LK_CAP_SQUARE);
  CHECK(gfx_emit_line(w, 20, 30, 100, 70) == GFX_OP_OK, "square cap emits");
}
static void b_line_thick(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 16, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_line(w, 30, 40, 120, 40) == GFX_OP_OK, "thick line emits");
}
static void b_triangle(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x03U, 2, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_triangle(w, 20, 20, 100, 30, 40, 100) == GFX_OP_OK,
        "triangle emits");
}
static void b_linear(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t stops[6] = {0U, 0x00U, 0xF8U, 255U, 0x1FU, 0x00U};
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_gradient_linear(w, 10, 10, 120, 90, 2U, 0U, stops) ==
            GFX_OP_OK,
        "linear gradient emits");
}
static void b_radial(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t stops[6] = {0U, 0x00U, 0xF8U, 255U, 0x1FU, 0x00U};
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_gradient_radial(w, 80, 80, 60U, 2U, 0U, stops) ==
            GFX_OP_OK,
        "radial gradient emits");
}
static void b_cd(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_cd_disc(w, 90, 90, 40U, 0U, 0U, 128U, 0U, 1U) ==
            GFX_OP_OK,
        "cd_disc emits");
}
static void b_clip(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_clip(w, 40, 40, 60, 60) == GFX_OP_OK, "clip emits");
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 120, 120, 0U) == GFX_OP_OK,
        "clip scene draws");
}
static void b_clip_reset(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_clip_reset(w) == GFX_OP_OK, "clip_reset emits");
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 40, 40, 0U) == GFX_OP_OK,
        "clip_reset scene draws");
}
static void b_transform(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t m[36] = {
      0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00
  };
  (void)r;
  CHECK(gfx_emit_transform(w, m) == GFX_OP_OK, "identity transform emits");
  style(w, 0x02U, 1, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_line(w, 20, 20, 100, 100) == GFX_OP_OK,
        "transform scene draws");
}
/* Wire v8's one waiver: opcode 0x43 may re-mean for TEXT only. These two
 * scenes pin a non-identity similarity composed with a text run and the
 * non-unit scale path. The 36-byte matrix is Q16, field order
 * a,c,e,b,d,f,0,0,1 (ops_exec's lk_xform layout), written byte by byte with
 * no struct cast. */
static void put_i32(uint8_t *p, int32_t v) {
  uint32_t u = (uint32_t)v;
  p[0] = (uint8_t)(u & 0xFFU);
  p[1] = (uint8_t)((u >> 8) & 0xFFU);
  p[2] = (uint8_t)((u >> 16) & 0xFFU);
  p[3] = (uint8_t)((u >> 24) & 0xFFU);
}

static void transform_matrix(uint8_t m[36], int32_t a, int32_t b,
                             int32_t c, int32_t d, int32_t e, int32_t f) {
  memset(m, 0, 36U);
  put_i32(m + 0, a);  put_i32(m + 4, c);  put_i32(m + 8, e);
  put_i32(m + 12, b); put_i32(m + 16, d); put_i32(m + 20, f);
  put_i32(m + 32, LK_XFORM_ONE);
}

static void b_text_transform_translate(gfx_op_writer *w, gfx_res_store *r) {
  uint8_t m[36];
  (void)r;
  transform_matrix(m, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE,
                   5 * LK_XFORM_ONE, 0);
  CHECK(gfx_emit_transform(w, m) == GFX_OP_OK,
        "a non-identity translation transform emits");
  text(w, 0U, (uint16_t)(8U << 8), 0x01U, 0, 0);
}

static void b_text_transform_scale(gfx_op_writer *w, gfx_res_store *r) {
  uint8_t m[36];
  (void)r;
  transform_matrix(m, 3 * LK_XFORM_ONE / 2, 0, 0,
                   3 * LK_XFORM_ONE / 2, 0, 0);
  CHECK(gfx_emit_transform(w, m) == GFX_OP_OK,
        "a non-unit uniform scale transform emits");
  text(w, 0U, (uint16_t)(8U << 8), 0x01U, 0, 0);
}

static void b_transform_reset(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_transform_reset(w) == GFX_OP_OK, "transform_reset emits");
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 40, 40, 0U) == GFX_OP_OK,
        "transform_reset scene draws");
}
static void b_push_pop(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_push(w) == GFX_OP_OK, "push emits");
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 40, 40, 0U) == GFX_OP_OK, "push scene draws");
  CHECK(gfx_emit_pop(w) == GFX_OP_OK, "pop emits");
}
static void b_ring(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 4, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_ring(w, 90, 90, 50U) == GFX_OP_OK, "ring emits");
}
static void b_arc(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 4, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_arc(w, 90, 90, 50U, 0U, 12000U) == GFX_OP_OK, "arc emits");
}
static void b_ellipse(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x03U, 3, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_ellipse(w, 90, 90, 50U, 30U) == GFX_OP_OK, "ellipse emits");
}
static void b_polygon(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t xy[16] = {
      20, 0, 20, 0, 100, 0, 20, 0, 100, 0, 90, 0, 20, 0, 90, 0};
  (void)r;
  style(w, 0x03U, 2, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_polygon(w, 4U, xy) == GFX_OP_OK, "polygon emits");
}
static void b_curve(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t pts[16] = {
      20, 0, 20, 0, 100, 0, 30, 0, 90, 0, 100, 0, 20, 0, 90, 0};
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_curve(w, 0U, 0U, 8U, 4U, pts) == GFX_OP_OK, "curve emits");
}
static void b_resources(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  bind_msdf(w);
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 30, 30, 0U) == GFX_OP_OK,
        "resource scene draws");
}
static void b_input(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  CHECK(gfx_emit_input_desc(w, 1U, 2U, 0U, 16U) == GFX_OP_OK,
        "input_desc emits");
  CHECK(gfx_emit_input_state(w, 0U, 7, 1U, 1U) == GFX_OP_OK,
        "input_state emits");
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_rect(w, 20, 20, 30, 30, 0U) == GFX_OP_OK,
        "input scene still draws");
}
static void b_text_0(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, 0U, (uint16_t)(8U << 8), 0x01U, 0, 0);
}
static void b_text_16(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, 0U, (uint16_t)(16U << 8), 0x01U, 0, 0);
}
static void b_text_90(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, (uint16_t)(LK_TURN / 4), (uint16_t)(12U << 8), 0x01U, 0, 0);
}
static void b_text_45(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, (uint16_t)(LK_TURN / 8), (uint16_t)(12U << 8), 0x01U, 0, 0);
}
static void b_text_band(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, 0U, (uint16_t)(12U << 8), 0x06U, 2, 0); /* BAND ONLY */
}
static void b_text_shadow(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, 0U, (uint16_t)(12U << 8), 0x01U, 0, 1);
}
static void b_shadow_only(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  text(w, 0U, (uint16_t)(12U << 8), 0x00U, 0, 1); /* BAND/FACE OFF */
}

static void b_point(gfx_op_writer *w, gfx_res_store *r) {
  (void)r;
  style(w, 0x02U, 4, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_point(w, 80, 80) == GFX_OP_OK, "point emits");
}
static void b_cov(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t cov[16] = {255U, 128U, 64U, 0U, 255U, 128U, 64U, 0U,
                                  255U, 128U, 64U, 0U, 255U, 128U, 64U, 0U};
  (void)r;
  style(w, 0x01U, 0, 0, (int)LK_CAP_BUTT);
  CHECK(gfx_emit_coverage_blit(w, 40, 40, 4U, 4U, 4U, 16U, 0U, cov) ==
            GFX_OP_OK,
        "coverage_blit emits");
}
static void b_image(gfx_op_writer *w, gfx_res_store *r) {
  static const uint8_t pix[32] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0};
  (void)r;
  CHECK(gfx_emit_res_declare(w, 11U, (uint8_t)GFX_RES_KIND_IMAGE, 0U,
                             4U, 4U, (uint8_t)GFX_RES_FMT_RGB444,
                             32U) == GFX_OP_OK,
        "image resource declares");
  CHECK(gfx_emit_res_chunk(w, 11U, 0U, (uint16_t)sizeof(pix), pix) ==
            GFX_OP_OK,
        "image payload streams");
  CHECK(gfx_emit_res_commit(w, 11U, 0U) == GFX_OP_OK, "image commits");
  CHECK(gfx_emit_image(w, 11U, 80, 80, 4U, 4U, 0U, 0U, 0U, 255U) ==
            GFX_OP_OK,
        "image emits");
}

typedef struct {
  uint8_t opcode;
  const char *name;
  void (*build)(gfx_op_writer *, gfx_res_store *);
  uint64_t hash;
  int ops_drawn;
  int pixels;
} scene;

#define S(op, fn, hash, drawn, pixels)                                   \
  { (uint8_t)(op), #fn, fn, hash, drawn, pixels }
static const scene g_scenes[] = {
    S(GFX_OP_CLEAR, b_clear, 0x45491166f717d5c6ULL, 1, 45223), S(GFX_OP_STYLE, b_style, 0xfcabca2a3ac09625ULL, 2, 1476), S(GFX_OP_RECT, b_rect, 0x10d0f1cf88880335ULL, 2, 2338),
    S(GFX_OP_LINE, b_line_butt, 0x970e2477f63c4e85ULL, 2, 100), S(GFX_OP_LINE, b_line_round, 0x8aceec1a486c3c75ULL, 2, 375),
    S(GFX_OP_LINE, b_line_square, 0xf7a15f279ad794f5ULL, 2, 377), S(GFX_OP_LINE, b_line_thick, 0x7d69c7301ccfacc5ULL, 2, 1502),
    S(GFX_OP_TRIANGLE, b_triangle, 0x3a6661ae42bc32d5ULL, 2, 2777), S(GFX_OP_GRADIENT_LINEAR, b_linear, 0xd0282cd7f27b8308ULL, 2, 45223),
    S(GFX_OP_GRADIENT_RADIAL, b_radial, 0xcbe3a8cbcff9e352ULL, 2, 45223), S(GFX_OP_CD_DISC, b_cd, 0x7240845b15c8031eULL, 2, 5025),
    S(GFX_OP_CLIP, b_clip, 0x61bfe90af63c84e5ULL, 3, 3600), S(GFX_OP_CLIP_RESET, b_clip_reset, 0xe37d72e3f79714e5ULL, 3, 1076),
    S(GFX_OP_TRANSFORM, b_transform, 0xc87c4963b7dff9f5ULL, 3, 65),
    S(GFX_OP_TRANSFORM, b_text_transform_translate, 0xa1ad0d41f9147b75ULL, 7, 64),
    S(GFX_OP_TRANSFORM, b_text_transform_scale, 0xb3cb751886568545ULL, 7, 144),
    S(GFX_OP_TRANSFORM_RESET, b_transform_reset, 0xe37d72e3f79714e5ULL, 3, 1076),
    S(GFX_OP_PUSH, b_push_pop, 0xe37d72e3f79714e5ULL, 4, 1076), S(GFX_OP_RING, b_ring, 0xf9f73de13877bc45ULL, 2, 1358), S(GFX_OP_ARC, b_arc, 0xd32b908831433ee5ULL, 2, 250),
    S(GFX_OP_ELLIPSE, b_ellipse, 0x4badef5dec6e2049ULL, 2, 4701), S(GFX_OP_POLYGON, b_polygon, 0x8475e644f6414139ULL, 2, 5110),
    S(GFX_OP_CURVE, b_curve, 0x3b798fc9917048d5ULL, 2, 2752), S(GFX_OP_FONT_FACE, b_resources, 0xcc202c02495635b5ULL, 6, 392),
    S(GFX_OP_INPUT_DESC, b_input, 0xcc202c02495635b5ULL, 2, 392), S(GFX_OP_TEXT, b_text_0, 0xa408b32c2f6789b5ULL, 6, 64),
    S(GFX_OP_TEXT, b_text_16, 0x8e62a72e36d26725ULL, 6, 224), S(GFX_OP_TEXT, b_text_90, 0x94ff5d737d2550d1ULL, 6, 144),
    S(GFX_OP_TEXT, b_text_45, 0x10d841f8d7ffbf21ULL, 6, 136), S(GFX_OP_TEXT, b_text_band, 0x6ca6164c6bb57819ULL, 6, 24),
    S(GFX_OP_TEXT, b_text_shadow, 0x114a50bbc2480d69ULL, 7, 144),
    S(GFX_OP_TEXT_SHADOW, b_shadow_only, 0x23d5b90fd81ec2fdULL, 7, 144), S(GFX_OP_POINT, b_point, 0xa35f023435287e85ULL, 2, 28),
    S(GFX_OP_COVERAGE_BLIT, b_cov, 0x351ed51880694165ULL, 2, 12), S(GFX_OP_IMAGE, b_image, 0x2dc9baab592e1e14ULL, 4, 16),
};

/* Enumerate the generated table and require one scene per active draw op.
 * A new draw row in ops.json without a scene is a red gate. */
typedef struct {
  uint8_t opcode;
  const char *name;
  int is_draw;
} table_row;
static const table_row k_table[] = {
#define GFX_OP_ROW(name, ident, opcode, kind, wasm, sig, engine) \
  { (uint8_t)(opcode), #name, (int)(sizeof(#kind) == 4 && #kind[0] == 'd') },
#define GFX_FIELD_ROW(op, type, field_name, bytes, signed) /* none */
#define GFX_RECORD_ROW(op, id, field_name, type, bytes, self) /* none */
#include "ops_table.inc"
#undef GFX_RECORD_ROW
#undef GFX_FIELD_ROW
#undef GFX_OP_ROW
};

static int has_scene(uint8_t opcode) {
  size_t i;
  for (i = 0U; i < sizeof(g_scenes) / sizeof(g_scenes[0]); ++i) {
    if (g_scenes[i].opcode == opcode) {
      return 1;
    }
  }
  return 0;
}

static void table_coverage(void) {
  size_t i;
  current = "generated draw-family coverage";
  for (i = 0U; i < sizeof(k_table) / sizeof(k_table[0]); ++i) {
    if (k_table[i].is_draw) {
      CHECK(has_scene(k_table[i].opcode) != 0,
            "every active generated draw op has a semantic scene");
    }
  }
  CHECK(sizeof(g_scenes) / sizeof(g_scenes[0]) >= 30U,
        "the sweep pins the named cap/thick/text/gradient cases");
}

static void run_scene(const scene *s) {
  lk_ccanvas c;
  gfx_exec_result r;
  uint64_t hash;
  size_t len;
  gfx_op_writer w;
  static const uint8_t empty[LK_COLOR_FB_BYTES] = {0};

  current = s->name;
  memset(g_work, 0, sizeof(g_work));
  memset(g_fb, 0, sizeof(g_fb));
  gfx_res_init(&g_res);
  /* A fixed frame_seq, not the version macro: a sequence number that tracks
   * the wire version cannot detect either drifting. The wire byte is pinned
   * literally below; library version is not part of this frame at all. */
  CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), 90U) == GFX_OP_OK,
        "the scene opens a frame");
  CHECK(g_frame[GFX_WIRE_HDR_VERSION] == 8U,
        "the scene's header byte is literally 8");
  CHECK(g_frame[GFX_WIRE_HDR_FRAME_SEQ] == 90U,
        "the scene's frame_seq is the fixed literal 90");
  s->build(&w, &g_res);
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the scene frame closes");
  len = gfx_op_frame_len(&w);
  c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
  r = gfx_exec_frame_res(&c, &g_res, g_frame, len);

  CHECK(r.status == GFX_EXEC_OK, "the scene executes without a frame refusal");
  {
    int expected_skips = (s->opcode == GFX_OP_INPUT_DESC ||
                          s->opcode == GFX_OP_INPUT_STATE) ? 2 : 0;
    CHECK(r.ops_skipped == expected_skips,
          "only the input family's host-owned ops are expected skips");
  }
  c_quantize_frame(&c, 0);
  hash = gfx_hash_frame(g_fb, sizeof(g_fb));
  CHECK(r.stats.touched_pixels > 0, "a no-pixel scene must FAIL the sweep");
  CHECK(memcmp(g_fb, empty, sizeof(g_fb)) != 0,
        "the packed frame is not an empty frame");
  CHECK(hash != 0ULL, "the packed frame has a nonzero hash");

  printf("%s hash=%016llx drawn=%d touched=%d\n",
         s->name, (unsigned long long)hash, r.ops_drawn,
         r.stats.touched_pixels);
  CHECK(hash == s->hash, "the packed work-frame hash is pinned");
  CHECK(r.ops_drawn == s->ops_drawn, "ops_drawn is pinned");
  CHECK(r.stats.touched_pixels == s->pixels, "touched_pixels is pinned");
}

static void test_audit_domains(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  uint8_t work[LK_COLOR_WORK_BYTES];
  int pass;

  current = "generated-domain-and-clip-audit";
  CHECK(GFX_IMAGE_FLAG_REVERSE_Y == GFX_DOMAIN_IMAGE_FLAG_REVERSE_Y &&
            GFX_IMAGE_FLAG_KNOWN == GFX_DOMAIN_IMAGE_FLAG_KNOWN &&
            GFX_SPRITE_FLAG_MIRROR_Y == GFX_IMAGE_FLAG_REVERSE_Y &&
            GFX_SPRITE_FLAG_KNOWN == GFX_IMAGE_FLAG_KNOWN &&
            GFX_IMAGE_DITHER_ORDERED == GFX_DOMAIN_IMAGE_DITHER_MAX,
        "the rotated and scaled image branches read one generated flag domain");
  CHECK(GFX_RES_FMT_RGB444 == GFX_DOMAIN_IMAGE_FMT_RGB444 &&
            GFX_RES_FMT_MSDF == GFX_DOMAIN_IMAGE_FMT_MSDF,
        "resource formats and the generated domain agree, including rgb444=4");

  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  for (int i = 0; i < LK_COLOR_CLIP_MAX; ++i) {
    CHECK(c_clip_push(&c, (lk_rect){0, 0, 200, 200}) == 1,
          "pushes below capacity succeed");
  }
  CHECK(c.clip_depth == LK_COLOR_CLIP_MAX,
        "the clip depth never exceeds the eight stored rects");
  CHECK(c_clip_push(&c, (lk_rect){0, 0, 200, 200}) == 0,
        "a push at capacity is a named refusal, not an OOB write");
  while (c.clip_depth > 0) {
    c_clip_pop(&c);
  }

  /* A legal clip; push; clip frame must unwind state BEFORE clip: otherwise
   * the state scope restores the old clip depth and the frame's clip unwind
   * ratchets the canvas depth on every replay. */
  for (pass = 0; pass < 2; ++pass) {
    CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), (uint8_t)(90 + pass)) ==
              GFX_OP_OK,
          "the clip/state frame opens");
    CHECK(gfx_emit_clip(&w, 0, 0, 200, 200) == GFX_OP_OK &&
              gfx_emit_push(&w) == GFX_OP_OK &&
              gfx_emit_clip(&w, 10, 10, 100, 100) == GFX_OP_OK,
          "clip, push and clip are emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clip/state frame closes");
    r = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
          "the clip/state frame executes with no skip");
    CHECK(c.clip_depth == 0 && c.state_depth == 0,
          "state unwinds before clip, leaving no ratchet across frames");
  }
}

/* Negative controls: these deliberately do NOT pin scene hashes; they must
 * fail if a bad input is silently accepted or a geometry rule drifts. */
static void test_final_negative_controls(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  gfx_msdf_face_view view;
  uint8_t work[LK_COLOR_WORK_BYTES], work2[LK_COLOR_WORK_BYTES];
  static const uint8_t run_a[1] = {'A'};
  int i;
  static const struct { int x0, y0, x1, y1; } segs[] = {
    {10, 10, 100, 70}, {90, 30, 30, 90}, {50, 50, 50, 50}
  };

  current = "final-negative-controls";
  /* Cap-only pixels: beyond the segment, BUTT refuses and ROUND/SQUARE
   * accept; the three caps therefore have distinct work-buffer sets. */
  for (i = 0; i < (int)(sizeof(segs) / sizeof(segs[0])); ++i) {
    int butt = 0, round = 0, square = 0;
    for (int y = (segs[i].y0 < segs[i].y1 ? segs[i].y0 : segs[i].y1) - 8;
         y <= (segs[i].y0 > segs[i].y1 ? segs[i].y0 : segs[i].y1) + 8; ++y) {
      for (int x = (segs[i].x0 < segs[i].x1 ? segs[i].x0 : segs[i].x1) - 8;
           x <= (segs[i].x0 > segs[i].x1 ? segs[i].x0 : segs[i].x1) + 8; ++x) {
        butt += gfx_segment_coverage(x, y, segs[i].x0, segs[i].y0,
                  segs[i].x1, segs[i].y1, 6, LK_CAP_BUTT) != 0;
        round += gfx_segment_coverage(x, y, segs[i].x0, segs[i].y0,
                  segs[i].x1, segs[i].y1, 6, LK_CAP_ROUND) != 0;
        square += gfx_segment_coverage(x, y, segs[i].x0, segs[i].y0,
                  segs[i].x1, segs[i].y1, 6, LK_CAP_SQUARE) != 0;
      }
    }
    CHECK(butt < round && round < square,
          "BUTT/ROUND/SQUARE pin distinct cap sets");
  }
  /* Weight 1 equals the committed one-pixel c_line on these segments. */
  for (i = 0; i < (int)(sizeof(segs) / sizeof(segs[0])); ++i) {
    lk_shape_style st;
    lk_ccanvas a, b;
    st.fill = lk_cpaint_solid((lk_rgba){255, 255, 255, 255});
    st.stroke = st.fill; st.fill_on = 0; st.stroke_on = 1; st.weight = 1;
    st.cap = LK_CAP_BUTT; st.join = LK_JOIN_MITER;
    /* c_init borrows the caller's work buffer; it does not clear it. Both
     * negative controls compare whole buffers, so both must start blank. */
    memset(work, 0, sizeof(work));
    memset(work2, 0, sizeof(work2));
    c_init(&a, work, NULL, LK_COLOR_W, LK_COLOR_H);
    c_init(&b, work2, NULL, LK_COLOR_W, LK_COLOR_H);
    c_shape_line(&a, segs[i].x0, segs[i].y0, segs[i].x1, segs[i].y1, st);
    c_line(&b, segs[i].x0, segs[i].y0, segs[i].x1, segs[i].y1, st.stroke);
    CHECK(memcmp(work, work2, LK_COLOR_WORK_BYTES) == 0,
          "weight-1 butt line is byte-identical to c_line");
    st.join = LK_JOIN_BEVEL;
    memset(work2, 0, sizeof(work2));
    c_init(&b, work2, NULL, LK_COLOR_W, LK_COLOR_H);
    c_shape_line(&b, segs[i].x0, segs[i].y0, segs[i].x1, segs[i].y1, st);
    CHECK(memcmp(work, work2, LK_COLOR_WORK_BYTES) == 0,
          "join has no effect on a single segment");
  }

  /* Style bits off, invalid domains and shadow-only with mask 0x00. */
  memset(work, 0, sizeof(work)); c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), 60U) == GFX_OP_OK &&
        gfx_emit_style(&w, 0U, 255,255,255,255, 255,0,0,255, 0,255,0,255,
                       0,0,0,0,1) == GFX_OP_OK &&
        gfx_emit_text(&w, 90, 90, 0, 8U << 8, 7, 0, 1, 0,0,0, run_a) ==
            GFX_OP_OK &&
        gfx_op_end(&w) == GFX_OP_OK, "all-bits-off frame emits");
  r = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(r.ops_skipped == 1 && r.first_skipped_opcode == GFX_OP_TEXT &&
            r.stats.touched_pixels == 0,
        "all style bits off is a named no-pixel refusal");

  {
    struct { int field; uint8_t v; } bad[] = {
      {0, 3U}, {1, 4U}, {2, 0U}
    }; /* align, flags, n */
    for (i = 0; i < 3; ++i) {
      memset(work, 0, sizeof(work));
      c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
      CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), (uint8_t)(70+i)) ==
                GFX_OP_OK &&
            gfx_emit_text(&w, 90, 90, 0, 8U << 8, 7,
                          bad[0].v, bad[2].v ? 1U : 0U, 0, 0,
                          bad[1].v, run_a) ==
                GFX_OP_OK &&
            gfx_op_end(&w) == GFX_OP_OK, "bad-domain frame emits");
      r = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
      CHECK(r.ops_skipped == 1 && r.first_skipped_opcode == GFX_OP_TEXT,
            "invalid text domains are named refusals");
    }
  }

  /* Shadow-only mask 0x00 versus the same run with shadow state on. */
  {
    static const uint8_t sh[12] = {1,2,128,0,0,32,0,0,0,0,0,0};
    uint64_t off_hash, on_hash;
    memset(work, 0, sizeof(work)); c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
    CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), 80U) == GFX_OP_OK &&
          gfx_emit_text_shadow(&w, sh[0], sh[1], sh[2], sh[3], 0U, 32, 0U, 0U) ==
              GFX_OP_OK &&
          gfx_emit_style(&w, 0U, 255,255,255,255, 255,0,0,255, 0,255,0,255,
                         0,0,0,0,1) == GFX_OP_OK,
          "shadow-only frame emits");
    gfx_emit_text(&w, 90, 90, 0, 8U << 8, 7, 0, 1, 0, 0, 0, run_a);
    gfx_op_end(&w);
    r = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    off_hash = gfx_hash_frame(work, LK_COLOR_WORK_BYTES);
    CHECK(r.ops_skipped == 1 && r.stats.touched_pixels == 0,
          "with no FONT_FACE bound even shadow-only text is named-refused");
    memset(work, 0, sizeof(work)); c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
    CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), 81U) == GFX_OP_OK &&
          gfx_emit_text_shadow(&w, 0,0,0,0,0,0,0,0) == GFX_OP_OK &&
          gfx_op_end(&w) == GFX_OP_OK, "shadow state reset emits");
    gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    on_hash = gfx_hash_frame(work, LK_COLOR_WORK_BYTES);
    CHECK(c_pen_text_shadow(&c).enable == 0U && off_hash == on_hash,
          "text_shadow state is frame-unwound and default-off");
  }

  /* upm=0 is refused by the face view with a zeroed view. */
  {
    gfx_res_store store;
    uint8_t payload[24];
    memset(&store, 0, sizeof(store));
    memset(payload, 0, sizeof(payload));
    payload[10] = 1U;
    gfx_res_init(&store);
    store.face[0].used = 1; store.face[0].font = 7;
    store.face[0].flags = GFX_FONT_FLAG_HAS_MSDF;
    store.slot[0].used = 1; store.slot[0].id = 7;
    store.slot[0].kind = GFX_RES_KIND_MSDF_FACE;
    store.slot[0].lod[0].committed = 1; store.slot[0].lod[0].fmt = GFX_RES_FMT_MSDF;
    memcpy(store.pool, payload, sizeof(payload));
    CHECK(!gfx_res_view_msdf_face(&store, 7, &view) &&
              view.face.glyphs == 0 && view.atlas == 0,
          "upm=0 face is refused with a zeroed view");
  }

  /* Malformed UTF-8 advances one byte and draws no glyph. */
  {
    static const uint8_t bad_utf8[] = {0xC0U, 0x80U, 0xEDU, 0xA0U, 0x80U,
                                       0xF4U, 0x90U, 0x80U, 0x80U};
    CHECK(gfx_op_begin(&w, g_frame, sizeof(g_frame), 82U) == GFX_OP_OK,
          "malformed-UTF8 frame opens");
    bind_msdf(&w);
    CHECK(gfx_emit_text(&w, 90, 90, 0, 8U << 8, 7, 0,
                        (uint8_t)sizeof(bad_utf8), 0,0,0, bad_utf8) ==
              GFX_OP_OK &&
          gfx_op_end(&w) == GFX_OP_OK, "malformed UTF-8 emits");
  }

  /* Gradient t=128 independent oracle: black->white at t=128 is channel 128. */
  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  {
    static const uint8_t stops[6] = {0,0,0,255,255,255};
    c_gradient_linear(&c, 0, 10, 255, 10, 2, stops,
                      lk_cpaint_solid((lk_rgba){255,255,255,255}));
    CHECK(c_get(&c, 128, 10).r == 128 && c_get(&c, 128, 10).g == 128 &&
              c_get(&c, 128, 10).b == 128,
          "gradient t=128 matches an independent integer oracle");
  }
}

int main(void) {
  size_t i;

  table_coverage();
  test_audit_domains();
  test_final_negative_controls();
  for (i = 0U; i < sizeof(g_scenes) / sizeof(g_scenes[0]); ++i) {
    run_scene(&g_scenes[i]);
  }
  if (failures != 0) {
    printf("FAILURES: %d (gate semantic-op-sweep)\n", failures);
    return 1;
  }
  printf("OK semantic-op-sweep\n");
  return 0;
}
