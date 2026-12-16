/* test_pen_alpha.c — gate `pen-alpha-state`, restated for wire v6.
 *
 * v6 has no shared pen_alpha op: each ink carries its own alpha byte in the
 * one style record. The legacy property — a half-covered pen reaches every
 * pen-consuming draw through one paint path — is now proved with alpha in
 * the style's RGBA fields.
 */
#include <string.h>
#include "gate.h"
#include "gyrfalcon_ops.h"
#undef gfx_emit_fill
#undef gfx_emit_stroke
#undef gfx_emit_fill_rect
#undef gfx_emit_circle

#define CAP 4096U
static uint8_t frame[CAP], work[LK_COLOR_WORK_BYTES], ref[LK_COLOR_WORK_BYTES];

static size_t close_frame(gfx_op_writer *w) {
  CHECK(gfx_op_end(w) == GFX_OP_OK, "frame closes");
  return gfx_op_frame_len(w);
}

static void test_alpha_per_ink(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;

  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 41U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x01U, 255, 0, 0, 128, 0, 0, 255, 64, 0, 0, 0,
                       255, 0, 0, 0, 0, 1) == GFX_OP_OK,
        "style carries a half-alpha fill and a quarter-alpha stroke");
  CHECK(gfx_emit_rect(&w, 40, 40, 60, 50, 0U) == GFX_OP_OK &&
        gfx_emit_ellipse(&w, 120, 120, 30, 30) == GFX_OP_OK,
        "two fill-driven draws are emitted");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 3,
        "both draws consume the style's fill alpha");
  CHECK(c_pen_fill_rgba(&c).a == 128 && c_pen_stroke_rgba(&c).a == 64,
        "the two inks keep DIFFERENT alphas — there is no shared alpha field");

  memset(ref, 0, sizeof(ref));
  {
    lk_ccanvas direct;
    c_init(&direct, ref, NULL, LK_COLOR_W, LK_COLOR_H);
    c_rect(&direct, 40, 40, 60, 50,
           lk_cpaint_solid((lk_rgba){255, 0, 0, 128}));
    c_disc(&direct, 120, 120, 30,
           lk_cpaint_solid((lk_rgba){255, 0, 0, 128}));
  }
  CHECK(memcmp(work, ref, sizeof(work)) == 0,
        "half-alpha style draws are byte-identical to the direct verbs");
}

static void test_scope_and_zero(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;

  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 42U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x01U, 0, 0, 0, 128, 0, 0, 0, 255, 0, 0, 0, 255,
                       0, 0, 0, 0, 1) == GFX_OP_OK, "alpha 128 style");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "scope opens");
  CHECK(gfx_emit_style(&w, 0x01U, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255,
                       0, 0, 0, 0, 1) == GFX_OP_OK, "inner alpha 255");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "scope closes");
  CHECK(gfx_emit_rect(&w, 10, 10, 20, 20, 0U) == GFX_OP_OK, "probe draw");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "scope round trip executes cleanly");
  CHECK(c_pen_fill_rgba(&c).a == 128, "pop restored the ink's own alpha");
}

int main(void) {
  test_alpha_per_ink();
  test_scope_and_zero();
  return gate_finish("pen-alpha-state");
}
