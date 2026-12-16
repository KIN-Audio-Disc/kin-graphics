/* test_stroke_style.c — gate `stroke-style-state`, restated for wire v6.
 *
 * v6 has no per-stroke blend and no separate stroke_style op. cap, join,
 * weight and the ONE blend live in the style record; this gate proves they
 * reach the stroke verb and that a scoped style restores all of them.
 */
#include <string.h>
#include "gate.h"
#include "gyrfalcon_ops.h"
#undef gfx_emit_fill
#undef gfx_emit_stroke
#undef gfx_emit_no_stroke
#undef gfx_emit_stroke_style
#undef gfx_emit_blend_mode

#define CAP 4096U
static uint8_t frame[CAP], work[LK_COLOR_WORK_BYTES];

static size_t close_frame(gfx_op_writer *w) {
  CHECK(gfx_op_end(w) == GFX_OP_OK, "frame closes");
  return gfx_op_frame_len(w);
}

static void test_style_and_scope(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;

  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 61U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x02U, 0, 0, 0, 255, 200, 10, 20, 255, 0, 0, 0,
                       255, 4, 0, (uint8_t)LK_CAP_SQUARE,
                       (uint8_t)LK_JOIN_ROUND,
                       (uint8_t)LK_BLEND_SCREEN) == GFX_OP_OK,
        "stroke style, weight 4, cap SQUARE, join ROUND, blend SCREEN");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "scope opens");
  CHECK(gfx_emit_style(&w, 0x02U, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255,
                       1, 0, 0, 0, 1) == GFX_OP_OK, "inner style");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "scope closes");
  CHECK(gfx_emit_ring(&w, 120, 120, 50) == GFX_OP_OK, "stroke draw emitted");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.stats.touched_pixels > 0,
        "the scoped stroke draws");
  CHECK(c_pen_stroke_cap(&c) == LK_CAP_SQUARE &&
            c_pen_stroke_join(&c) == LK_JOIN_ROUND &&
            c_pen_stroke_weight(&c) == 4 && c.blend == LK_BLEND_SCREEN,
        "pop restored the whole style, including the one blend");
}

static void test_reserved_blends(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  size_t i;
  static const uint8_t bad[] = {LK_BLEND_SRC, LK_BLEND_SRC_IN, 255U};

  for (i = 0U; i < sizeof(bad); ++i) {
    memset(work, 0, sizeof(work));
    c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
    CHECK(gfx_op_begin(&w, frame, CAP, (uint8_t)(70U + i)) == GFX_OP_OK,
          "frame opens");
    CHECK(gfx_emit_style(&w, 0x02U, 0, 0, 0, 255, 1, 2, 3, 255, 0, 0, 0,
                         255, 1, 0, 0, 0, bad[i]) == GFX_OP_OK,
          "the invalid blend is encodable");
    r = gfx_exec_frame(&c, frame, close_frame(&w));
    CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
              r.first_skipped_opcode == (uint8_t)GFX_OP_STYLE &&
              r.first_skipped_reason != NULL &&
              strstr(r.first_skipped_reason, "blend") != NULL,
          "reserved and unknown blends are named refusals");
    CHECK(c_pen_stroke_weight(&c) == 0 && c.blend == LK_BLEND_SRC_OVER,
          "a refused blend changed nothing");
  }
}

int main(void) {
  test_style_and_scope();
  test_reserved_blends();
  return gate_finish("stroke-style-state");
}
