/* test_pen_rgb888.c — gate `pen-rgb888-state`, restated for wire v6.
 *
 * v6 no longer has pen_rgb888: exact 8-bit channels live in the style's RGBA
 * fields, so half-covering inks survive the 565 bottleneck that used to move
 * panel bytes. This gate checks the exact token reaches each ink and the
 * retired opcode is a named refusal.
 */
#include <string.h>
#include "gate.h"
#include "gyrfalcon_ops.h"
#undef gfx_emit_fill
#undef gfx_emit_stroke
#undef gfx_emit_pen_rgb888
#undef gfx_emit_fill_rect
#undef gfx_emit_line
#undef gfx_emit_circle

#define CAP 4096U
static uint8_t frame[CAP], work[LK_COLOR_WORK_BYTES], ref[LK_COLOR_WORK_BYTES];

static size_t close_frame(gfx_op_writer *w) {
  CHECK(gfx_op_end(w) == GFX_OP_OK, "frame closes");
  return gfx_op_frame_len(w);
}

static void test_exact_channels(void) {
  lk_ccanvas c, direct;
  gfx_op_writer w;
  gfx_exec_result r;
  static const lk_rgba token = {80U, 140U, 255U, 173U};

  memset(work, 0, sizeof(work));
  memset(ref, 0, sizeof(ref));
  c_init(&c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  c_init(&direct, ref, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 81U) == GFX_OP_OK, "frame opens");
  CHECK(gfx_emit_style(&w, 0x03U, token.r, token.g, token.b, token.a,
                       token.r, token.g, token.b, token.a, 0, 0, 0, 255,
                       1, 0, 0, 0, 1) == GFX_OP_OK,
        "exact 8-bit fill and stroke with alpha 173 in the style record");
  CHECK(gfx_emit_rect(&w, 10, 10, 40, 40, 0U) == GFX_OP_OK &&
        gfx_emit_line(&w, 20, 20, 200, 20) == GFX_OP_OK,
        "fill and stroke draws are emitted");
  r = gfx_exec_frame(&c, frame, close_frame(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 3,
        "both draws consume the exact ink");
  CHECK(c_pen_fill_rgba(&c).r == 80 && c_pen_fill_rgba(&c).g == 140 &&
            c_pen_fill_rgba(&c).b == 255 && c_pen_fill_rgba(&c).a == 173,
        "the 8-bit token is stored bit for bit");
  c_rect(&direct, 10, 10, 40, 40, lk_cpaint_solid(token));
  c_line(&direct, 20, 20, 200, 20, lk_cpaint_solid(token));
  CHECK(memcmp(work, ref, sizeof(work)) == 0,
        "the panel sees the exact token, not its RGB565 approximation");
}

static void test_retired(void) {
  CHECK(gfx_op_retired_name((uint8_t)GFX_RETIRED_OP_PEN_RGB888) != NULL &&
            strcmp(gfx_op_retired_name((uint8_t)GFX_RETIRED_OP_PEN_RGB888),
                   "pen_rgb888") == 0,
        "the retired op is named, not unallocated");
  CHECK(strcmp(gfx_op_retired_replacement((uint8_t)GFX_RETIRED_OP_PEN_RGB888),
               "style") == 0,
        "its replacement is the v6 style record");
  CHECK(gfx_op_supported((uint8_t)GFX_RETIRED_OP_PEN_RGB888) == 0,
        "a retired opcode is never a supported op");
}

int main(void) {
  test_exact_channels();
  test_retired();
  return gate_finish("pen-rgb888-state");
}
