/* test_backend.c — gate `backend-seam`.
 *
 * Claims gated here, quoted from docs/BACKEND_SEAM.md and gfx_backend.h:
 *
 *  1. "the per-op contract between the decoder and a pixel backend" is ONE
 *     function call: an explicit backend receives each validated op and can
 *     delegate it to the software reference without reimplementing a pixel
 *     rule. A counting backend proves the call crossed the seam, that the
 *     delegated op reached the reference, and that its pixels are byte-identical
 *     to the default entry point (differential golden on the host reference).
 *  2. "the decoder is never collapsed into a backend": a backend that silently
 *     declines an op changes the picture, so the seam cannot be a second
 *     grammar or a silent no-op.
 *  3. "gfx_exec_frame and gfx_exec_frame_res are the software-reference
 *     entries": the unchanged default entry points must NOT call a substitute
 *     backend — an implicit backend would make the wire behave differently
 *     depending on which caller executed it.
 *  4. "a NULL backend is refused by name": no silent default, so a caller that
 *     forgot to supply a backend cannot pass a green frame it did not prove.
 *
 * Hosted test code: the gate harness lives in tests/gate.h.
 */
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"
#include "gfx_backend.h"

static uint8_t g_frame[512];
static uint8_t g_work_ref[LK_COLOR_WORK_BYTES];
static uint8_t g_work_sub[LK_COLOR_WORK_BYTES];
static uint8_t g_work_skip[LK_COLOR_WORK_BYTES];
static int g_calls;
static uint8_t g_seen[16];

/* A substitute backend that owns no pixel rule of its own: it counts the call
 * and delegates. This is exactly what a nemaGFX candidate must do for every op
 * it has not been admitted to. */
static int counting_draw(gfx_backend_exec_t *state, uint8_t opcode,
                         const uint8_t *payload, size_t payload_size,
                         const char **why) {
  ++g_calls;
  if (g_calls <= (int)(sizeof(g_seen) / sizeof(g_seen[0]))) g_seen[g_calls - 1] = opcode;
  return gfx_backend_reference_draw_op(state, opcode, payload, payload_size,
                                       why);
}

static const gfx_backend_t g_counting = {
  "counting-test", GFX_BACKEND_REFERENCE, counting_draw
};

/* A backend that refuses every op: no pixel may be drawn through it, which
 * proves the decoder called THIS backend rather than bypassing the seam. */
static int declining_draw(gfx_backend_exec_t *state, uint8_t opcode,
                          const uint8_t *payload, size_t payload_size,
                          const char **why) {
  (void)state; (void)opcode; (void)payload; (void)payload_size;
  *why = "GFX_BACKEND_TEST_DECLINED";
  return 0;
}

static const gfx_backend_t g_declining = {
  "declining-test", GFX_BACKEND_GPU, declining_draw
};

static const gfx_backend_t g_no_fn = {
  "no-draw-op-test", GFX_BACKEND_GPU, NULL
};

static size_t build_frame(void) {
  gfx_op_writer writer;
  CHECK(gfx_op_begin(&writer, g_frame, sizeof(g_frame), 1U) == GFX_OP_OK,
        "a frame writer begins");
  CHECK(gfx_emit_clear(&writer, 0xffffU) == GFX_OP_OK,
        "clear is emitted through the KDP authority");
  CHECK(gfx_emit_style(&writer, 0x01U, 0, 0, 255, 255,
                       0, 0, 0, 255, 0, 0, 0, 255,
                       0, 0, 0, 0, 1) == GFX_OP_OK,
        "the 18-byte style state op is emitted");
  CHECK(gfx_emit_rect(&writer, 20, 20, 80, 60, 0U) == GFX_OP_OK,
        "a rect draw op is emitted");
  CHECK(gfx_emit_rect(&writer, 100, 100, 40, 40, 8U) == GFX_OP_OK,
        "a rounded rect draw op is emitted");
  CHECK(gfx_op_end(&writer) == GFX_OP_OK, "the frame closes with END_FRAME + CRC");
  return gfx_op_frame_len(&writer);
}

int main(void) {
  lk_ccanvas canvas;
  gfx_exec_result ref, sub, skip;
  size_t len = build_frame();
  size_t i;

  memset(g_work_ref, 0, sizeof(g_work_ref));
  c_init(&canvas, g_work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
  ref = gfx_exec_frame(&canvas, g_frame, len);
  CHECK(ref.status == GFX_EXEC_OK, "the reference entry executes a valid frame");
  CHECK(ref.ops_drawn >= 4, "the frame drew real ops");

  g_calls = 0;
  memset(g_seen, 0, sizeof(g_seen));
  memset(g_work_sub, 0, sizeof(g_work_sub));
  c_init(&canvas, g_work_sub, NULL, LK_COLOR_W, LK_COLOR_H);
  sub = gfx_exec_frame_backend(&canvas, NULL, g_frame, len, &g_counting);
  CHECK(sub.status == GFX_EXEC_OK, "an explicit backend executes a valid frame");
  CHECK(g_calls == (int)ref.ops_drawn,
        "the substitute backend received one per-op call for every drawn op");
  CHECK(g_seen[0] == GFX_OP_CLEAR && g_seen[1] == GFX_OP_STYLE &&
        g_seen[2] == GFX_OP_RECT,
        "the backend received the decoded op sequence, not the wire header");
  CHECK(sub.ops_drawn == ref.ops_drawn && sub.ops_skipped == ref.ops_skipped,
        "delegation preserves the executor's op accounting");
  for (i = 0; i < sizeof(g_work_ref); ++i) {
    if (g_work_ref[i] != g_work_sub[i]) break;
  }
  CHECK(i == sizeof(g_work_ref),
        "delegated backend output is byte-identical to the software reference");

  memset(g_work_skip, 0, sizeof(g_work_skip));
  c_init(&canvas, g_work_skip, NULL, LK_COLOR_W, LK_COLOR_H);
  skip = gfx_exec_frame_backend(&canvas, NULL, g_frame, len, &g_declining);
  CHECK(skip.status == GFX_EXEC_OK && skip.ops_drawn == 0,
        "a non-delegating backend draws nothing through this seam");
  for (i = 0; i < sizeof(g_work_ref); ++i) {
    if (g_work_ref[i] != g_work_skip[i]) break;
  }
  CHECK(i < sizeof(g_work_ref),
        "declining the backend visibly changes the picture — the decoder did not bypass the seam");

  g_calls = 0;
  memset(g_work_sub, 0, sizeof(g_work_sub));
  c_init(&canvas, g_work_sub, NULL, LK_COLOR_W, LK_COLOR_H);
  ref = gfx_exec_frame(&canvas, g_frame, len);
  CHECK(ref.status == GFX_EXEC_OK, "the default entry point still works");
  CHECK(g_calls == 0, "the default entry uses the reference, not a substitute");

  ref = gfx_exec_frame_backend(&canvas, NULL, g_frame, len, NULL);
  CHECK(ref.status == GFX_EXEC_BAD_BACKEND, "a NULL backend is refused by name");
  ref = gfx_exec_frame_backend(&canvas, NULL, g_frame, len, &g_no_fn);
  CHECK(ref.status == GFX_EXEC_BAD_BACKEND,
        "a backend with no draw_op is refused by name");

  return gate_finish("backend-seam");
}
