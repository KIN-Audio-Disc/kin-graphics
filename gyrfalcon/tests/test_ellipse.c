/* test_ellipse.c — gate `ellipse-fill-and-disc-parity` (opcode 77).
 *
 * Claims gated here, quoted from ops/ops.json `ellipse`, `no_fill` and
 * include/gyrfalcon_color.h c_ellipse:
 *
 *  1. "Divide through and it is (dx/rx)^2 + (dy/ry)^2 <= 1, so at rx == ry == r
 *     it IS the circle rule and c_ellipse(r, r) is byte-identical to c_disc(r)
 *     for every r >= 1: there is no second circle rule in this rasteriser."
 *     THE HARD REQUIREMENT: r = 1, 2, 37 and 120 (= LK_COLOR_R, a full-width
 *     disc) are each drawn through both verbs and the WORK BUFFERS are
 *     compared with memcmp, not hashes alone — plus the cost record
 *     (gfx_ops, touched_pixels, dirty_lines), because a verb that reached the
 *     same pixels by visiting different ones is not the same rule.
 *
 *  2. "an ellipse with independent radii ... THE scaled lattice
 *     predicate" — a WIDE ellipse (rx = 40, ry = 1) and a TALL one (rx = 1,
 *     ry = 40) are pinned by golden work-buffer hashes, and their accepted
 *     pixel count is asserted to be exactly 83 (81 in the centre row + 1 in
 *     each of the two rows the 1-px axis allows). A formula that divides by a
 *     radius, or a span walk that cannot advance when one axis is 1, fails
 *     here; the exact count is what makes the failure arithmetical instead of
 *     visual.
 *
 *  3. "rx 0 or ry 0 draws nothing (an ellipse with no extent has no interior)"
 *     — the degenerate axes write NO byte, mark nothing dirty and count no
 *     touched pixel, and do not crash under the host preset's UBSan.
 *
 *  4. "the FIRST draw that consumes the pen's FILL state: the row carries NO
 *     colour, the executor reads c_pen_fill_enabled / c_pen_fill_colour, and
 *     with the fill off the op draws NOTHING, is counted, and is named"
 *     (ops.json `ellipse`, `no_fill`) — a frame with `fill` set paints the
 *     pen's colour; a frame with `no_fill` leaves the frame byte-identical to
 *     its clear, skips exactly one op and NAMES it with a non-empty reason.
 *     The negative control is the fill-ON frame drawn on the same geometry: it
 *     DID move the pixel, so the state — not the geometry — is what moved it.
 *
 *  5. "the op layer is a transport, not a second renderer" — the wire path
 *     (clear + fill + ellipse) is byte-identical to c_clear + c_ellipse called
 *     directly with the pen's colour, cost record included.
 *
 *  6. Determinism (gyrfalcon/README.md, kin-engines/AGENTS.md §2): the same op
 *     sequence twice produces the same frame hash, and the hash is not the
 *     empty-canvas one (a hash of two blank buffers proves nothing).
 *
 * The golden hashes below are work-buffer FNV-1a (gfx_hash_frame), the same
 * measure tests/test_prims.c pins — NOT a quantised panel frame, so no
 * committed golden in colour-goldens moves or can move because of this file.
 *
 * Hosted test code: stdio is allowed here and nowhere in src/. No float, no
 * heap, no RNG, no clock.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

#define FRAME_CAP 1024

static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_frame_b[FRAME_CAP];

/* The wire's own colour packing; 0x07E0 is pure green in RGB565. */
#define C_WHITE 0xFFFFU
#define C_RED 0xF800U
#define C_GREEN 0x07E0U
#define C_BACKDROP 0x8410U /* mid grey: neither an ellipse colour nor the clear */

/* Committed goldens for the 1-px-axis extremes, drawn at (120, 120) in
 * RGB565 0x07E0 on a zeroed 240x240 canvas. A moved value here is a changed
 * RASTERISER (a deliberate version bump), never a test fix
 * (kin-engines/docs/VERSIONING.md). */
#define GOLDEN_WIDE_ELLIPSE 0x0d4da9a58bf926f0ULL /* rx = 40, ry = 1  */
#define GOLDEN_TALL_ELLIPSE 0xab34e324262ea21cULL /* rx = 1,  ry = 40 */
/* The 81 + 1 + 1 pixels those two rows cover. Exact, not a threshold: it is
 * the predicate evaluated by hand (dx = 40 at dy = 0, dx = 0 at dy = +-1). */
#define AXIS_EXTREME_PIXELS 83

static void fresh(lk_ccanvas *c, uint8_t *work) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
}

static uint64_t hash_of(const uint8_t *work) {
  return gfx_hash_frame(work, LK_COLOR_WORK_BYTES);
}

static int rgb_is(lk_rgba got, lk_rgba want) {
  return got.r == want.r && got.g == want.g && got.b == want.b;
}

/* ---- 0. the wire row exists, is supported, and carries no colour ------- */

static void test_wire_row(void) {
  const gfx_op_layout *layout = gfx_op_layout_find((uint8_t)GFX_OP_ELLIPSE);

  /* ops.json pins opcode 77; the generated header is the authority the
   * executor compiles against. */
  CHECK((unsigned)GFX_OP_ELLIPSE == 77U, "ellipse is wire opcode 77");
  CHECK(layout != NULL, "the generated layout table carries the ellipse row");
  CHECK((unsigned)GFX_OP_ELLIPSE_PAYLOAD == 8U,
        "the row is cx, cy, rx, ry - four 2-byte fields, and NO colour field: "
        "an ellipse that took its own colour would be a legacy-style op "
        "wearing a new opcode, leaving the pen's fill unused");
  CHECK((unsigned)GFX_OP_ELLIPSE_CX_OFF == 0U &&
            (unsigned)GFX_OP_ELLIPSE_CY_OFF == 2U &&
            (unsigned)GFX_OP_ELLIPSE_RX_OFF == 4U &&
            (unsigned)GFX_OP_ELLIPSE_RY_OFF == 6U,
        "the decoder's field offsets follow the table (cx, cy, rx, ry)");

  /* The g_class row: supported, with a NULL reason (the claim is that this op
   * is DRAWABLE, not merely present). */
  CHECK(gfx_op_supported((uint8_t)GFX_OP_ELLIPSE) == 1,
        "the executor classifies ellipse as SUPPORTED: the verb is wired");
  CHECK(gfx_op_unsupported_reason((uint8_t)GFX_OP_ELLIPSE) == NULL,
        "a supported opcode carries no reason string");
}

/* ---- 1. rx == ry is byte-identical to c_disc -------------------------- */

static void test_disc_parity(void) {
  /* 1 and 2 are the smallest radii the lattice distinguishes; 37 is a mid
   * radius off any axis; 120 is LK_COLOR_R, i.e. a disc as wide as the panel
   * (clipped by the round aperture, which is exactly the interesting case: the
   * two verbs must clip identically too). */
  static const int radii[] = {1, 2, 37, 120};
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);
  size_t k;

  for (k = 0U; k < sizeof(radii) / sizeof(radii[0]); ++k) {
    lk_ccanvas via_disc;
    lk_ccanvas via_ellipse;
    gfx_stats disc_stats;
    gfx_stats ellipse_stats;
    int r = radii[k];

    fresh(&via_disc, g_work_a);
    c_disc(&via_disc, 120, 120, r, lk_cpaint_solid(ink));
    disc_stats = c_stats_get(&via_disc);

    fresh(&via_ellipse, g_work_b);
    c_ellipse(&via_ellipse, 120, 120, r, r, lk_cpaint_solid(ink));
    ellipse_stats = c_stats_get(&via_ellipse);

    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "c_ellipse(cx, cy, r, r) and c_disc(cx, cy, r) write the SAME bytes: "
          "the ellipse is the lattice rule with the axes scaled apart, not a "
          "second circle rule");
    CHECK(hash_of(g_work_a) == hash_of(g_work_b),
          "a circle drawn through the new path and one drawn through c_disc "
          "have the same frame hash");
    CHECK(disc_stats.touched_pixels == ellipse_stats.touched_pixels,
          "and they accept the same number of pixels (a verb that reached the "
          "same bytes by visiting different ones is not the same rule)");
    CHECK(disc_stats.dirty_lines == ellipse_stats.dirty_lines,
          "and they mark the same gate lines dirty");
    CHECK(disc_stats.gfx_ops == ellipse_stats.gfx_ops,
          "and they count the same public draw calls");
    CHECK(disc_stats.touched_pixels > 0,
          "the parity case is a non-trivial draw (two empty buffers are "
          "byte-identical for the wrong reason)");
  }
}

/* ---- 2. the 1-px-axis extremes: wide and tall, exact pixels ----------- */

static void test_axis_extremes(void) {
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);
  lk_ccanvas wide;
  lk_ccanvas tall;
  gfx_stats wide_stats;

  /* WIDE: rx = 40, ry = 1. The centre row spans 81 pixels (dx = -40..40) and
   * each of the two rows the 1-px axis allows spans exactly one (dx = 0), so
   * the accepted count is 83. A half-span formula that divides by a radius
   * blows up here; a span walk that cannot advance either draws nothing or
   * draws the whole row. */
  fresh(&wide, g_work_a);
  c_ellipse(&wide, 120, 120, 40, 1, lk_cpaint_solid(ink));
  wide_stats = c_stats_get(&wide);
  CHECK(hash_of(g_work_a) == GOLDEN_WIDE_ELLIPSE,
        "the wide ellipse (rx 40, ry 1) matches its committed golden hash");
  CHECK(wide_stats.touched_pixels == AXIS_EXTREME_PIXELS,
        "the wide ellipse accepts exactly 83 pixels: 81 in the centre row plus "
        "one in each of the two rows a ry of 1 allows");
  CHECK(rgb_is(c_get(&wide, 160, 120), ink),
        "the wide ellipse reaches (cx + rx, cy) = (160, 120)");
  CHECK(!rgb_is(c_get(&wide, 161, 120), ink),
        "and not (161, 120): the span is the lattice, not one pixel wider");
  CHECK(rgb_is(c_get(&wide, 120, 119), ink) && rgb_is(c_get(&wide, 120, 121), ink),
        "and the two rows a ry of 1 allows are painted at the centre column");
  CHECK(!rgb_is(c_get(&wide, 159, 119), ink),
        "but only at the centre column: (159, 119) is outside the ellipse");

  /* TALL: the same shape transposed. The engine's lattice must be symmetric
   * in the two axes, so the count is the same 83 and the golden differs. */
  fresh(&tall, g_work_b);
  c_ellipse(&tall, 120, 120, 1, 40, lk_cpaint_solid(ink));
  CHECK(hash_of(g_work_b) == GOLDEN_TALL_ELLIPSE,
        "the tall ellipse (rx 1, ry 40) matches its committed golden hash");
  CHECK(c_stats_get(&tall).touched_pixels == AXIS_EXTREME_PIXELS,
        "the tall ellipse accepts exactly 83 pixels too (the axes are "
        "symmetric)");
  CHECK(rgb_is(c_get(&tall, 120, 160), ink),
        "the tall ellipse reaches (cx, cy + ry) = (120, 160)");
  CHECK(!rgb_is(c_get(&tall, 120, 161), ink),
        "and not (120, 161)");
  CHECK(rgb_is(c_get(&tall, 119, 120), ink) && rgb_is(c_get(&tall, 121, 120), ink),
        "and the two columns an rx of 1 allows are painted on the centre row");
  CHECK(!rgb_is(c_get(&tall, 119, 159), ink),
        "but only on the centre row: (119, 159) is outside the ellipse");
}

/* ---- 3. a zero radius draws NOTHING, and does not crash --------------- */

static void test_degenerate_axes(void) {
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);
  static uint8_t untouched[LK_COLOR_WORK_BYTES];
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;

  /* The reference: a canvas nothing ever drew on. */
  memset(untouched, 0, LK_COLOR_WORK_BYTES);

  fresh(&c, g_work_a);
  c_ellipse(&c, 120, 120, 0, 40, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 0,
        "rx = 0 accepts no pixel at all: the right-hand side of the predicate "
        "is 0 and the dy term vanishes with it, so an unguarded half-span walk "
        "would run away");
  CHECK(memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
        "rx = 0 writes no byte of work");
  CHECK(c_stats_get(&c).gfx_ops == 1,
        "but the call was made and counted: a refused draw is still a draw "
        "call, exactly as c_disc counts a radius past its ceiling");

  fresh(&c, g_work_a);
  c_ellipse(&c, 120, 120, 40, 0, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 0,
        "ry = 0 accepts no pixel either (the mirrored degeneracy)");
  CHECK(memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
        "ry = 0 writes no byte of work");

  fresh(&c, g_work_a);
  c_ellipse(&c, 120, 120, 0, 0, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 0 &&
            memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
        "rx = ry = 0 draws nothing (an ellipse with no extent has no "
        "interior)");

  /* The documented exception, asserted so it cannot drift into a surprise: a
   * radius-0 DISC draws the lattice's unit pixel. This is the one place the
   * two verbs differ, and it is a sentence in ops.json `ellipse`, not an
   * accident. */
  fresh(&c, g_work_a);
  c_disc(&c, 120, 120, 0, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 1,
        "the documented exception: c_disc at r = 0 draws the lattice's one "
        "pixel, while an ellipse with a zero axis draws none");

  /* Negative radii and radii past the shared ceiling are refused the same
   * way (the verb owns the bound; the executor never clamps). */
  fresh(&c, g_work_a);
  c_ellipse(&c, 120, 120, -1, 40, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 0 && 
            memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
        "a negative radius draws nothing");
  fresh(&c, g_work_a);
  c_ellipse(&c, 120, 120, 600, 600, lk_cpaint_solid(ink));
  CHECK(c_stats_get(&c).touched_pixels == 0 &&
            memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
        "a radius past the ceiling (512, the disc's) draws nothing");

  /* Through the wire: a zero axis is the VERB's refusal, not a classification
   * skip - the op is supported and it reached c_ellipse. The reference is a
   * clear-only frame, so "the refused axis moved no pixel" is exact. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 29U) == GFX_OP_OK,
        "the clear-only reference frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only reference closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the clear-only reference executes");

  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 30U) == GFX_OP_OK,
        "the zero-axis frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 0, 40) == GFX_OP_OK,
        "the zero-rx ellipse emitted (its radii are u16, so 0 is on the wire)");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the zero-axis frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the zero-axis frame executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 0,
        "the zero-axis ellipse is SUPPORTED and drew: it was the verb that "
        "refused the radius, not the classification");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "and the frame is byte-identical to the clear-only one: the refused "
        "axis moved no pixel");
}

/* ---- 4. the FILL pen: the first draw that reads it ------------------- */

static void test_fill_pen(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t clear_only[LK_COLOR_WORK_BYTES];
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);
  const lk_rgba white = gfx_rgb565_to_rgba(C_WHITE);
  const lk_rgba black = gfx_rgb565_to_rgba(0U);

  /* A clear-only reference frame: "nothing was drawn" has to be
   * distinguishable from "the buffer was zero and nothing could be seen". */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 31U) == GFX_OP_OK,
        "the clear-only frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only frame closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the clear-only frame executes");
  memcpy(clear_only, g_work_b, LK_COLOR_WORK_BYTES);

  /* (a) fill ON, set through the wire: the ellipse paints the PEN'S colour,
   * and the frame carries no colour on the op itself. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 32U) == GFX_OP_OK,
        "the fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 40, 10) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the fill frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the fill frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "clear, fill and ellipse all drew: the ellipse is the first draw that "
        "consumes the pen's fill");
  CHECK(result.stats.touched_pixels > 0,
        "and it resolved pixels (a non-trivial frame)");
  CHECK(rgb_is(c_get(&c, 120, 120), red),
        "the ellipse painted the pen's FILL colour (the colour the fill op "
        "set), not a colour of its own");
  CHECK(rgb_is(c_get(&c, 160, 120), red),
        "out to (cx + rx, cy) = (160, 120)");
  CHECK(rgb_is(c_get(&c, 120, 130), red),
        "and to (cx, cy + ry) = (120, 130)");
  CHECK(!rgb_is(c_get(&c, 161, 130), red),
        "and not past the independent radii");
  CHECK(rgb_is(c_get(&c, 200, 200), white),
        "and outside the ellipse the clear is untouched: the op painted the "
        "pen's colour where the lattice says, and nowhere else");

  /* (b) fill OFF (no_fill): the op draws NOTHING, is counted and is named. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 33U) == GFX_OP_OK,
        "the no_fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_no_fill(&w) == GFX_OP_OK, "no_fill emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 40, 10) == GFX_OP_OK,
        "the unfilled ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no_fill frame closes");
  result = gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the no_fill frame executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 1,
        "with the fill OFF the ellipse is a counted SKIP: clear and no_fill "
        "drew, the ellipse did not");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_ELLIPSE,
        "the skip NAMES the ellipse opcode");
  CHECK(result.first_skipped_reason != NULL &&
            result.first_skipped_reason[0] != '\0',
        "and carries a non-empty reason, never NULL and never a silent no-op");
  CHECK(memcmp(g_work_b, clear_only, LK_COLOR_WORK_BYTES) == 0,
        "fill OFF means the op draws NOTHING: no byte differs from the clear, "
        "and it does not borrow the stroke colour or a default");

  /* (c) the default: with no fill op at all the pen is fill ON, black. The
   * ellipse therefore paints black over the white clear - the default is real,
   * not a special case in the executor. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 34U) == GFX_OP_OK,
        "the default-pen frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 20, 20) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the default-pen frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the default-pen frame executes");
  CHECK(result.ops_skipped == 0,
        "with the default pen (fill ON) the ellipse draws");
  CHECK(rgb_is(c_get(&c, 120, 120), black),
        "and it paints the pen's c_init fill colour, RGB565 0");
  CHECK(rgb_is(c_get(&c, 130, 120), black) &&
            !rgb_is(c_get(&c, 141, 120), black),
        "a radius-20 ellipse covers (130, 120) and not (141, 120)");
}

/* ---- 5. the wire is a transport: same bytes as the direct verbs ------- */

static void test_wire_equals_direct_verbs(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;

  fresh(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 35U) == GFX_OP_OK,
        "the ellipse frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 60, 30) == GFX_OP_OK,
        "the wide-ish ellipse emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 30, 60) == GFX_OP_OK,
        "the tall-ish ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the ellipse frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the ellipse frame executes");
  CHECK(result.ops_skipped == 0, "every op in the ellipse frame drew");

  fresh(&direct, g_work_b);
  c_clear(&direct, gfx_rgb565_to_rgba(C_BACKDROP));
  c_ellipse(&direct, 120, 120, 60, 30,
            lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));
  c_ellipse(&direct, 120, 120, 30, 60,
            lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "ellipse on the wire is byte-identical to c_ellipse called directly "
        "with the pen's fill colour: the op layer is a transport, not a second "
        "renderer");
  CHECK(result.stats.gfx_ops == c_stats_get(&direct).gfx_ops,
        "the draw-call count matches the direct path (fill is state, not a "
        "draw)");
  CHECK(result.stats.touched_pixels == c_stats_get(&direct).touched_pixels,
        "the touched-pixel cost is identical either way");
  CHECK(result.stats.dirty_lines == c_stats_get(&direct).dirty_lines,
        "the dirty-line cost is identical either way");
}

/* ---- 6. determinism --------------------------------------------------- */

static void test_determinism(void) {
  lk_ccanvas a;
  lk_ccanvas b;
  gfx_op_writer w;
  gfx_exec_result result;
  uint64_t hash_a;
  uint64_t hash_b;
  uint64_t empty;

  memset(g_work_a, 0, LK_COLOR_WORK_BYTES);
  empty = hash_of(g_work_a);

  fresh(&a, g_work_a);
  fresh(&b, g_work_b);

  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 36U) == GFX_OP_OK,
        "the determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 60, 30) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 30, 60) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the determinism frame closes");
  result = gfx_exec_frame(&a, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the first run executes");
  CHECK(result.stats.touched_pixels > 0,
        "the first run drew something (a hash of two empty buffers proves "
        "nothing)");
  hash_a = hash_of(g_work_a);
  CHECK(hash_a != empty, "and the hash is not the empty-canvas one");

  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 36U) == GFX_OP_OK,
        "the second determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 60, 30) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_emit_ellipse(&w, 120, 120, 30, 60) == GFX_OP_OK, "ellipse emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the second determinism frame closes");
  result = gfx_exec_frame(&b, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the second run executes");
  hash_b = hash_of(g_work_b);

  CHECK(hash_a == hash_b,
        "the same ellipse op sequence twice produces the same frame hash");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "... and the same bytes, not merely the same hash");
}

int main(void) {
  test_wire_row();
  test_disc_parity();
  test_axis_extremes();
  test_degenerate_axes();
  test_fill_pen();
  test_wire_equals_direct_verbs();
  test_determinism();

  return gate_finish("ellipse-fill-and-disc-parity");
}
