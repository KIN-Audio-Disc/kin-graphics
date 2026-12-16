/* test_wire_rgbaops.c — gate `wire-rgbaops-byte-identity`.
 *
 * Claim (ops/ops.json line_rgba 0xC5, rect_outline_rgba 0xC6, point_rgba
 * 0xC7, coverage_blit 0xC8): each new op is an ADDITIVE native wire op whose
 * executor calls the engine verb its table row names — c_line,
 * c_rect_outline, c_point and c_blit_a8 — and whose work bytes, cost record
 * and op counters are BYTE-for-byte what the direct call produces. The four
 * colour/coverage channels are u8 fields: a token like (80,140,255) must not
 * come back out as its RGB565 approximation (82,142,255).
 *
 * No new rasteriser is involved: the references below are the engine verbs
 * themselves, not a second implementation of a line, a bar, a plot or a mask.
 * Hosted test code: stdio/string are allowed here and nowhere in src/.
 */
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

#define FRAME_CAP 4096
#define COV_W 12
#define COV_H 9
#define COV_STRIDE 16
#define COV_BYTES (COV_STRIDE * COV_H)

/* Deliberately NOT RGB565-round-trippable, with a non-solid alpha. */
static const lk_rgba k_line_ink = {80U, 140U, 255U, 173U};
static const lk_rgba k_rect_ink = {211U, 17U, 93U, 128U};
static const lk_rgba k_point_ink = {255U, 7U, 199U, 64U};
static const lk_rgba k_cov_ink = {34U, 202U, 119U, 200U};

static uint8_t g_work_wire[LK_COLOR_WORK_BYTES];
static uint8_t g_work_direct[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_cov[COV_BYTES];

enum { OP_LINE = 0, OP_RECT_OUTLINE, OP_POINT, OP_COVERAGE, OP_COUNT };

static void make_coverage(void) {
  int i;
  for (i = 0; i < COV_BYTES; ++i) {
    /* Some zero cells, so the source-skip path is exercised as well as the
     * partial-coverage path; the direct call reads the same array. */
    g_cov[i] = (i % 5 == 0) ? 0U : (uint8_t)((i * 37u + 11u) & 0xFFu);
  }
}

static int emit_op(gfx_op_writer *w, int op) {
  switch (op) {
  case OP_LINE:
    return gfx_emit_line_rgba(w, 14, -5, 200, 120, k_line_ink.r, k_line_ink.g,
                              k_line_ink.b, k_line_ink.a);
  case OP_RECT_OUTLINE:
    return gfx_emit_rect_outline_rgba(w, 30, 30, 120, 100, 7, k_rect_ink.r,
                                      k_rect_ink.g, k_rect_ink.b, k_rect_ink.a);
  case OP_POINT:
    return gfx_emit_point_rgba(w, 120, 120, k_point_ink.r, k_point_ink.g,
                               k_point_ink.b, k_point_ink.a);
  case OP_COVERAGE:
    return gfx_emit_coverage_blit(w, 60, 70, COV_W, COV_H, COV_STRIDE,
                                  (uint16_t)COV_BYTES, k_cov_ink.r, k_cov_ink.g,
                                  k_cov_ink.b, k_cov_ink.a, g_cov);
  default:
    return GFX_OP_BAD_ARG;
  }
}

static void draw_op_direct(lk_ccanvas *c, int op) {
  switch (op) {
  case OP_LINE: {
    /* Wire v7's line is the ONE native thick-line raster, not the legacy
     * one-pixel c_line verb; the style row supplies weight 1 and BUTT. */
    lk_shape_style st;
    st.fill = lk_cpaint_solid(k_line_ink);
    st.stroke = lk_cpaint_solid(k_line_ink);
    st.fill_on = 0; st.stroke_on = 1; st.weight = 1;
    st.cap = LK_CAP_BUTT; st.join = LK_JOIN_MITER;
    c_shape_line(c, 14, -5, 200, 120, st);
    break;
  }
  case OP_RECT_OUTLINE: {
    lk_shape_style st;
    st.fill = lk_cpaint_solid(k_point_ink);
    st.stroke = lk_cpaint_solid(k_rect_ink);
    st.fill_on = 0; st.stroke_on = 1; st.weight = 7;
    st.cap = LK_CAP_BUTT; st.join = LK_JOIN_MITER;
    c_shape_rect(c, 30, 30, 120, 100, 0, st);
    break;
  }
  case OP_POINT: {
    lk_shape_style st;
    st.fill = lk_cpaint_solid(k_point_ink);
    st.stroke = lk_cpaint_solid(k_point_ink);
    st.fill_on = 0; st.stroke_on = 1; st.weight = 1;
    st.cap = LK_CAP_BUTT; st.join = LK_JOIN_MITER;
    c_shape_point(c, 120, 120, st);
    break;
  }
  case OP_COVERAGE:
    c_blit_a8(c, 60, 70, COV_W, COV_H, g_cov, COV_STRIDE,
              lk_cpaint_solid(k_cov_ink));
    break;
  default:
    break;
  }
}

static void reset_canvas(lk_ccanvas *c, uint8_t *work) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
}

static void compare_cost(const gfx_exec_result *result,
                         const lk_ccanvas *direct) {
  const gfx_stats want = c_stats_get(direct);

  CHECK(result->stats.dirty_lines == want.dirty_lines,
        "the dirty-line cost of the wire op equals the direct verb");
  CHECK(result->stats.panel_bytes == want.panel_bytes,
        "the panel-byte cost of the wire op equals the direct verb");
  CHECK(result->stats.gfx_ops == want.gfx_ops,
        "the public-verb count of the wire op equals the direct verb");
  CHECK(result->stats.touched_pixels == want.touched_pixels,
        "the touched-pixel count of the wire op equals the direct verb");
}

/* One op per frame, so a mis-implementation cannot hide behind another op's
 * pixels or counters. */
static void test_one(const char *name, int op) {
  lk_ccanvas wire;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;
  size_t len;

  printf("wire-rgbaops case: %s\n", name);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 17U) == GFX_OP_OK,
        "the frame opens");
  CHECK(emit_op(&w, op) == GFX_OP_OK, "the emitter accepts the op");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the frame closes");
  len = gfx_op_frame_len(&w);

  reset_canvas(&wire, g_work_wire);
  reset_canvas(&direct, g_work_direct);
  result = gfx_exec_frame(&wire, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the frame executes");
  CHECK(result.ops_seen == 2 && result.ops_drawn == 2 && result.ops_skipped == 0,
        "the style row and the geometry op are seen and drawn, never skipped");

  draw_op_direct(&direct, op);
  CHECK(memcmp(g_work_wire, g_work_direct, LK_COLOR_WORK_BYTES) == 0,
        "writer+executor paints BYTE-IDENTICAL work pixels to the direct "
        "engine call");
  compare_cost(&result, &direct);
  CHECK(c_stats_get(&direct).touched_pixels > 0,
        "the reference actually drew pixels (two empty buffers pass memcmp)");
}

/* All four in one frame, in z-order, including a mask between two inks: the
 * op layer is a transport for the engine, so a sequence must compose exactly
 * as the same verb sequence does. */
static void test_combined(void) {
  lk_ccanvas wire;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;
  int op;

  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 19U) == GFX_OP_OK,
        "the combined frame opens");
  CHECK(gfx_emit_clear(&w, 0x0000) == GFX_OP_OK, "the backdrop is emitted");
  for (op = 0; op < OP_COUNT; ++op) {
    CHECK(emit_op(&w, op) == GFX_OP_OK, "each native op is emitted in order");
  }
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the combined frame closes");

  reset_canvas(&wire, g_work_wire);
  reset_canvas(&direct, g_work_direct);
  result = gfx_exec_frame(&wire, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the combined frame executes");
  CHECK(result.ops_seen == OP_COUNT * 2 + 1 &&
            result.ops_drawn == OP_COUNT * 2 + 1 && result.ops_skipped == 0,
        "every style row and geometry op in the combined frame is drawn");

  c_clear(&direct, gfx_rgb565_to_rgba(0x0000));
  for (op = 0; op < OP_COUNT; ++op) {
    draw_op_direct(&direct, op);
  }
  CHECK(memcmp(g_work_wire, g_work_direct, LK_COLOR_WORK_BYTES) == 0,
        "a four-op frame is byte-identical to the same c_* calls in order");
  compare_cost(&result, &direct);
}

/* The wire itself carries the channels; if the executor widened through 565
 * before emitting, these bytes would be 82,142 instead of 80,140. */
static void test_wire_channels(void) {
  static const struct {
    int op;
    uint8_t opcode;
    uint16_t payload;
    uint8_t r_off;
  } rows[] = {
      {OP_LINE, (uint8_t)GFX_OP_LINE, GFX_OP_LINE_PAYLOAD,
       GFX_OP_STYLE_STROKE_R_OFF},
      {OP_RECT_OUTLINE, (uint8_t)GFX_OP_RECT, GFX_OP_RECT_PAYLOAD,
       GFX_OP_STYLE_STROKE_R_OFF},
      {OP_POINT, (uint8_t)GFX_OP_POINT, GFX_OP_POINT_PAYLOAD,
       GFX_OP_STYLE_STROKE_R_OFF},
      {OP_COVERAGE, (uint8_t)GFX_OP_COVERAGE_BLIT,
       GFX_OP_COVERAGE_BLIT_PAYLOAD, GFX_OP_STYLE_FILL_R_OFF},
  };
  static const lk_rgba *inks[OP_COUNT];
  gfx_op_writer w;
  const uint8_t *p;
  const gfx_op_layout *layout;
  size_t i;
  uint8_t probe[64];

  inks[OP_LINE] = &k_line_ink;
  inks[OP_RECT_OUTLINE] = &k_rect_ink;
  inks[OP_POINT] = &k_point_ink;
  inks[OP_COVERAGE] = &k_cov_ink;

  CHECK((uint8_t)GFX_OP_LINE == 0x10U &&
            (uint8_t)GFX_OP_RECT == 0x13U &&
            (uint8_t)GFX_OP_POINT == 0xD2U &&
            (uint8_t)GFX_OP_COVERAGE_BLIT == 0xD3U,
        "v6 geometry rows are fresh; the v5 RGBA numbers are reserved");
  CHECK((uint8_t)GFX_OP_IMAGE != (uint8_t)GFX_RETIRED_OP_SPRITE &&
            GFX_OP_IMAGE_PAYLOAD == 15U,
        "image keeps its sampler fields at a fresh opcode");
  CHECK(GFX_OP_LINE_PAYLOAD == 8U && GFX_OP_RECT_PAYLOAD == 9U &&
            GFX_OP_POINT_PAYLOAD == 4U &&
            GFX_OP_COVERAGE_BLIT_PAYLOAD == 13U,
        "the geometry payloads are the published v6 widths");

  for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
    layout = gfx_op_layout_find(rows[i].opcode);
    CHECK(layout != NULL && layout->fixed == rows[i].payload,
          "the runtime layout agrees with the generated payload macro");
    CHECK(gfx_op_supported(rows[i].opcode) != 0 &&
              gfx_op_unsupported_reason(rows[i].opcode) == NULL,
          "the op is classified supported with no reason");

    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 23U) == GFX_OP_OK,
          "a single-op wire frame opens");
    CHECK(emit_op(&w, rows[i].op) == GFX_OP_OK, "the op is emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the wire frame closes");
    p = g_frame + GFX_WIRE_HEADER_BYTES;
    CHECK(p[0] == (uint8_t)GFX_OP_STYLE, "style is emitted first");
    ++p;
    CHECK(gfxi_get_u8(p + rows[i].r_off) == inks[rows[i].op]->r &&
              gfxi_get_u8(p + rows[i].r_off + 1U) == inks[rows[i].op]->g &&
              gfxi_get_u8(p + rows[i].r_off + 2U) == inks[rows[i].op]->b &&
              gfxi_get_u8(p + rows[i].r_off + 3U) == inks[rows[i].op]->a,
          "r,g,b,a are four exact u8 fields in the style row — no 565 trip");
  }

  memset(probe, 0, sizeof(probe));
  probe[GFX_OP_COVERAGE_BLIT_N_OFF] = 7U;
  CHECK(gfx_op_payload_size(gfx_op_layout_find(GFX_OP_COVERAGE_BLIT), probe,
                            sizeof(probe)) ==
            (size_t)GFX_OP_COVERAGE_BLIT_PAYLOAD + 7U,
        "coverage_blit's payload is 13 + n bytes, computed from n alone");
  CHECK(gfx_op_layout_find(GFX_OP_COVERAGE_BLIT)->blob == GFX_BLOB_LEN16 &&
            gfx_op_layout_find(GFX_OP_COVERAGE_BLIT)->len_off ==
                GFX_OP_COVERAGE_BLIT_N_OFF,
        "the blob kind and length offset come from the row's blob spec");
}

/* A short blob is a named, counted skip, not an out-of-blob read: c_blit_a8
 * has no length and would walk the rows past the bytes this op owns. */
static void test_short_coverage_blob(void) {
  static uint8_t short_frame[FRAME_CAP];
  static uint8_t before[LK_COLOR_WORK_BYTES];
  static const uint8_t tiny[4] = {255U, 128U, 64U, 0U};
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;

  CHECK(gfx_op_begin(&w, short_frame, FRAME_CAP, 29U) == GFX_OP_OK,
        "the short-blob frame opens");
  CHECK(gfx_emit_coverage_blit(&w, 10, 10, 4, 4, 8, 4U, 1U, 2U, 3U, 4U,
                               tiny) == GFX_OP_OK,
        "a blob shorter than the box's rows can be emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the short-blob frame closes");
  reset_canvas(&c, g_work_wire);
  memcpy(before, g_work_wire, LK_COLOR_WORK_BYTES);
  result = gfx_exec_frame(&c, short_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "a short blob is a skip, not an error");
  CHECK(result.ops_skipped == 1 && result.ops_drawn == 1,
        "the short blob is counted as skipped");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_COVERAGE_BLIT &&
            result.first_skipped_reason != NULL &&
            strstr(result.first_skipped_reason, "coverage blob") != NULL,
        "the skip NAMES coverage_blit's missing bytes");
  CHECK(memcmp(before, g_work_wire, LK_COLOR_WORK_BYTES) == 0,
        "the refused op wrote no pixel");
}

int main(void) {
  int op;

  make_coverage();
  test_wire_channels();
  for (op = 0; op < OP_COUNT; ++op) {
    test_one(op == OP_LINE               ? "line_rgba"
             : op == OP_RECT_OUTLINE     ? "rect_outline_rgba"
             : op == OP_POINT            ? "point_rgba"
                                         : "coverage_blit",
             op);
  }
  test_combined();
  test_short_coverage_blob();
  return gate_finish("wire-rgbaops-byte-identity");
}
