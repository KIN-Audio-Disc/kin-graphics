/* test_pen_draw.c — gate `pen-draw-rect-and-disc`, restated for wire v6.
 *
 * The two geometry-only draws take their ink, alpha and blend from the one
 * style record. Their coverage rule is still the engine's c_rect/c_disc, so
 * the same style must produce byte-identical work pixels to the direct verbs.
 */
#include <string.h>
#include "gate.h"
#include "gyrfalcon_ops.h"
#undef gfx_emit_fill
#undef gfx_emit_fill_rect
#undef gfx_emit_circle

#define CAP 4096U
static uint8_t frame[CAP], work[LK_COLOR_WORK_BYTES], ref[LK_COLOR_WORK_BYTES];

static size_t close_frame(gfx_op_writer *w) {
  CHECK(gfx_op_end(w) == GFX_OP_OK, "frame closes");
  return gfx_op_frame_len(w);
}

static void test_shapes(void) {
  lk_ccanvas c, direct;
  gfx_op_writer w;
  gfx_exec_result r;

  memset(work, 0, sizeof(work));
  memset(ref, 0, sizeof(ref));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  c_init(&direct, ref, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 51U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x01U, 7, 14, 21, 128, 0, 0, 0, 255, 0, 0, 0,
                       255, 0, 0, 0, 0, 1) == GFX_OP_OK, "exact 8-bit ink, alpha 128");
  CHECK(gfx_emit_rect(&w, 10, 20, 60, 40, 0U) == GFX_OP_OK &&
        gfx_emit_ellipse(&w, 120, 120, 40, 40) == GFX_OP_OK &&
        gfx_emit_ellipse(&w, 190, 190, 0, 0) == GFX_OP_OK,
        "rect, disc and the verb-owned r=0 case are emitted");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_drawn == 4 && r.ops_skipped == 0,
        "the style and three draws are named-accepted");

  c_rect(&direct, 10, 20, 60, 40,
         lk_cpaint_solid((lk_rgba){7, 14, 21, 128}));
  c_disc(&direct, 120, 120, 40,
         lk_cpaint_solid((lk_rgba){7, 14, 21, 128}));
  c_disc(&direct, 190, 190, 0,
         lk_cpaint_solid((lk_rgba){7, 14, 21, 128}));
  CHECK(memcmp(work, ref, sizeof(work)) == 0,
        "byte-identical to the direct verbs, including the lattice's r=0 pixel");
}

static void test_enable_bits(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  size_t before;

  memset(work, 0, sizeof(work));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 52U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x00U, 255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 0,
                       255, 0, 0, 0, 0, 1) == GFX_OP_OK, "both inks off");
  CHECK(gfx_emit_rect(&w, 20, 20, 40, 40, 0U) == GFX_OP_OK, "draw emitted");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_FILL_RECT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "both off") != NULL,
        "a style with neither ink bit refuses the draw by name");
  before = 0;
  for (size_t i = 0; i < sizeof(work); ++i) { before += work[i]; }
  CHECK(before == 0U, "the refused draw moved no pixel");
}

int main(void) {
  test_shapes();
  test_enable_bits();
  return gate_finish("pen-draw-rect-and-disc");
}
