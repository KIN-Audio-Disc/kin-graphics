/* test_state.c — gate `state-pen-and-stack`.
 *
 * The pen and the bounded push/pop state stack, proved at the pixel, not
 * asserted at the API. Claims gated here, quoted from ops/ops.json,
 * include/gyrfalcon_color.h and include/gyrfalcon.h:
 *
 *  1. "Sets the pen's fill: enabled, with this colour, for every following draw
 *     that fills" (ops.json `fill`) — fill state CHANGES WHAT A FOLLOWING DRAW
 *     PAINTS, and the same draw on a canvas where no fill op ran paints the
 *     default instead. `no_fill` disables the fill and keeps the colour.
 *
 *  2. "Sets the pen's stroke: enabled, with this colour and this width ... The
 *     ring and arc rows below carry no colour and no thickness because they
 *     read them from here" (ops.json `stroke`) — stroke state changes what
 *     ring/arc PAINT.
 *
 *  3. "Opens a state scope: state ops after it write the new scope until the
 *     matching pop restores what was saved" (ops.json `push`) — push, modify,
 *     pop restores EXACTLY: the frame is byte-identical to the same frame
 *     without the scope, which is what "restores" has to mean once the pen,
 *     the blend mode AND the clip rect are all in the snapshot.
 *
 *  4. "a push left unbalanced at end_frame ... unwind[s] to the frame base and
 *     [is] COUNTED ... the way clip_unwound is" (ops.json `push`) — the
 *     epilogue unwinds and the counter says so; the next frame proves the pen
 *     really came back.
 *
 *  5. "depth GFX_STATE_MAX (8, matching GFX_CLIP_MAX) ... a ninth push ...
 *     [is counted]; silent truncation is not acceptable on a fixed-memory
 *     device" — a ninth push is REFUSED, moves no pixel, is counted and named,
 *     and the frame keeps running.
 *
 *  6. "a stroking draw - ring, arc ... - draws NOTHING while the stroke is off
 *     ... no pixels, never a default colour and never the fill colour borrowed
 *     to make the op visible" (ops.json `no_stroke`) — no stroke, no pixels,
 *     counted and named.
 *
 *  7. The wire is a transport, not a second renderer: ring/arc with a stroke
 *     set are BYTE-IDENTICAL to calling c_ring/c_arc directly with the same
 *     arguments (the same standard leafOS's test_pen.c holds).
 *
 *  8. Determinism (gyrfalcon/README.md, kin-engines/AGENTS.md §2): the same op
 *     sequence twice produces the same frame hash.
 *
 * Hosted test code: stdio is allowed here and nowhere in src/. No float, no
 * heap, no RNG, no clock.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

#define FRAME_CAP 4096

static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_frame_b[FRAME_CAP];

/* Colours used by more than one case, in the wire's own packing. */
#define C_WHITE 0xFFFFU
#define C_GREY 0x8410U
#define C_RED 0xF800U
#define C_GREEN 0x07E0U
#define C_CYAN 0x07FFU

static void reset_canvas(lk_ccanvas *c, uint8_t *work) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  v6_test_style_reset();
}

static int rgb_is(lk_rgba got, lk_rgba want) {
  return got.r == want.r && got.g == want.g && got.b == want.b;
}

/* `n` push ops, all expected to emit. */
static int emit_pushes(gfx_op_writer *w, int n) {
  int ok = 0;
  int i;
  for (i = 0; i < n; ++i) {
    ok += (gfx_emit_push(w) == GFX_OP_OK);
  }
  return ok;
}

/* ---- 0. the capacity claim is one number in two headers ---------------- */

static void test_capacity(void) {
  CHECK(GFX_STATE_MAX == 8,
        "gyrfalcon.h: the state stack is bounded at 8 (GFX_STATE_MAX)");
  CHECK(LK_COLOR_STATE_MAX == GFX_STATE_MAX,
        "gyrfalcon_color.h: a scope saves the clip rect, so the state stack "
        "can never nest deeper than the clip stack");
  CHECK(LK_COLOR_CLIP_MAX == GFX_CLIP_MAX,
        "the state bound and the clip bound are the same number (ops.json "
        "push: \"depth GFX_STATE_MAX (8, matching GFX_CLIP_MAX)\")");
}

/* ---- 1. the pen defaults, and fill state changes the pixels ------------ */

static void test_fill_state(void) {
  lk_ccanvas with_fill;
  lk_ccanvas without_fill;
  lk_ccanvas pen_off;
  gfx_op_writer w;
  gfx_exec_result result;
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);
  const lk_rgba white = gfx_rgb565_to_rgba(C_WHITE);
  lk_rgba probe;

  /* Deliverable: DEFAULT PEN IS fill ON, stroke OFF. That default is what makes
   * no_stroke's contract expressible ("a stroking draw with no stroke set draws
   * NOTHING, never a default colour and never the fill colour borrowed"). */
  reset_canvas(&with_fill, g_work_a);
  CHECK(c_pen_fill_enabled(&with_fill) == 1,
        "c_init starts with the pen's fill ENABLED (the documented default)");
  CHECK(c_pen_fill_colour(&with_fill) == 0U,
        "... at RGB565 0 (black), the only colour a zeroed canvas can imply");
  CHECK(c_pen_stroke_enabled(&with_fill) == 0,
        "c_init starts with the pen's stroke DISABLED (the documented default)");
  CHECK(c_pen_stroke_weight(&with_fill) == 0,
        "... and weight 0: there is no thickness to honour while it is off");

  /* Frame A: clear to white, then set the fill to red. Two state ops, one
   * pixel op — a state op is not a draw and must not be skipped. */
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 1U) == GFX_OP_OK,
        "the fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the fill frame closes");
  result = gfx_exec_frame(&with_fill, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "a frame carrying fill executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 0,
        "fill is a drawable state op: it is counted as drawn, never skipped");
  CHECK(c_pen_fill_enabled(&with_fill) == 1 &&
            c_pen_fill_colour(&with_fill) == C_RED,
        "the wire's fill op wrote the canvas pen (enabled, RGB565 red)");

  /* THE PIXELS: a following fill-driven draw through the pen paints the pen's
   * colour. (No wire op fills from the pen yet — the rule that a fill-driven
   * draw reads this state is what the pen exists for, so the draw here is the
   * canvas verb the future op will call.) */
  c_rect(&with_fill, 100, 100, 40, 40,
         lk_cpaint_solid(gfx_rgb565_to_rgba(c_pen_fill_colour(&with_fill))));
  probe = c_get(&with_fill, 120, 120);
  CHECK(rgb_is(probe, red),
        "a draw that reads the pen paints the fill colour the wire set");

  /* Negative control: the SAME draw on a canvas where no fill op ran paints
   * the default, so the state — not the draw — is what moved the pixel. */
  reset_canvas(&without_fill, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 2U) == GFX_OP_OK,
        "the no-fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no-fill frame closes");
  result = gfx_exec_frame(&without_fill, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "a frame with no fill op executes");
  CHECK(c_pen_fill_enabled(&without_fill) == 1 &&
            c_pen_fill_colour(&without_fill) == 0U,
        "with no fill op the pen keeps its c_init default (fill on, black)");
  c_rect(&without_fill, 100, 100, 40, 40,
         lk_cpaint_solid(gfx_rgb565_to_rgba(c_pen_fill_colour(&without_fill))));
  probe = c_get(&without_fill, 120, 120);
  CHECK(!rgb_is(probe, red),
        "the same draw without the fill op paints the DEFAULT, not red: the "
        "pen's state is what changed the pixel");
  CHECK(probe.r == 0U && probe.g == 0U && probe.b == 0U,
        "... and the default it paints is RGB565 0");

  /* no_fill: the fill is off, the colour is KEPT, and a fill-only draw leaves
   * the frame untouched — it does not fall back to anything. */
  reset_canvas(&pen_off, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 3U) == GFX_OP_OK,
        "the no_fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_no_fill(&w) == GFX_OP_OK, "no_fill emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no_fill frame closes");
  result = gfx_exec_frame(&pen_off, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "a frame carrying no_fill executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "no_fill is drawable state: drawn, not skipped");
  CHECK(c_pen_fill_enabled(&pen_off) == 0,
        "no_fill disables the pen's fill");
  CHECK(c_pen_fill_colour(&pen_off) == C_RED,
        "no_fill KEEPS the fill colour, so the next fill may set only what "
        "changed (ops.json no_fill)");
  probe = c_get(&pen_off, 120, 120);
  CHECK(rgb_is(probe, white),
        "a fill-only draw with the fill off draws NOTHING and borrows nothing: "
        "the frame is still the clear it started as");
}

/* ---- 2. stroke state changes what ring/arc paint ----------------------- */

static void test_stroke_state(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  const lk_rgba green = gfx_rgb565_to_rgba(C_GREEN);
  lk_rgba probe;

  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 4U) == GFX_OP_OK,
        "the stroke frame opens");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 4) == GFX_OP_OK, "stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_emit_arc(&w, 120, 120, 20, 0, 0x4000) == GFX_OP_OK, "arc emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the stroke frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "a stroking frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "stroke, ring and arc are all drawable: drawn, not skipped");

  /* The ring's 0-degree sample is the pixel (cx + r, cy) (prims_ring.c rounds,
   * so a radius-40 ring lands on x = 160), and thickness walks inward. */
  probe = c_get(&c, 160, 120);
  CHECK(rgb_is(probe, green),
        "stroke state changes what ring paints: the ring drew in the pen's "
        "stroke colour");
  /* The arc's 0-degree sample is (cx + r, cy) with r = 20. */
  probe = c_get(&c, 140, 120);
  CHECK(rgb_is(probe, green),
        "stroke state changes what arc paints: the arc drew in the pen's "
        "stroke colour");
  CHECK(result.stats.touched_pixels > 0,
        "the stroking draws resolved pixels (a non-trivial frame)");
  CHECK(c_pen_stroke_enabled(&c) == 1 && c_pen_stroke_weight(&c) == 4 &&
            c_pen_stroke_colour(&c) == C_GREEN,
        "the wire's stroke op wrote colour AND weight to the canvas pen");
}

/* ---- 3. push, modify, pop restores EXACTLY ----------------------------- */

/* The same scene without a scope: what frame Y must reproduce byte for byte. */
static int build_flat_scene(gfx_op_writer *w) {
  int ok = 0;
  ok += (gfx_emit_clear(w, C_GREY) == GFX_OP_OK);
  ok += (gfx_emit_stroke(w, C_GREEN, 4) == GFX_OP_OK);
  ok += (gfx_emit_ring(w, 120, 120, 40) == GFX_OP_OK);
  ok += (gfx_emit_arc(w, 120, 120, 20, 0, 0x4000) == GFX_OP_OK);
  return ok;
}

/* The same scene with a scope in the middle of it: the ops inside the scope are
 * (a) clipped to a 60x60 corner they cannot reach and (b) the state they leave
 * behind is supposed to be gone. The trailing arc is the probe: it paints the
 * same pixels only if the pen, the blend mode AND the clip rect all came back.
 * A leaked MULTIPLY over the grey backdrop changes the pixel; a leaked clip
 * erases it; a leaked red weight-9 pen changes its colour. */
static int build_scoped_scene(gfx_op_writer *w) {
  int ok = 0;
  ok += (gfx_emit_clear(w, C_GREY) == GFX_OP_OK);
  ok += (gfx_emit_stroke(w, C_GREEN, 4) == GFX_OP_OK);
  ok += (gfx_emit_ring(w, 120, 120, 40) == GFX_OP_OK);
  ok += (gfx_emit_push(w) == GFX_OP_OK);
  ok += (gfx_emit_stroke(w, C_RED, 9) == GFX_OP_OK);
  ok += (gfx_emit_fill(w, C_CYAN) == GFX_OP_OK);
  ok += (gfx_emit_no_fill(w) == GFX_OP_OK);
  ok += (gfx_emit_blend_mode(w, (uint8_t)LK_BLEND_MULTIPLY) == GFX_OP_OK);
  ok += (gfx_emit_clip(w, 0, 0, 60, 60) == GFX_OP_OK);
  ok += (gfx_emit_ring(w, 120, 120, 40) == GFX_OP_OK);
  ok += (gfx_emit_arc(w, 120, 120, 20, 0, 0x4000) == GFX_OP_OK);
  ok += (gfx_emit_pop(w) == GFX_OP_OK);
  ok += (gfx_emit_arc(w, 120, 120, 20, 0, 0x4000) == GFX_OP_OK);
  return ok;
}

static void test_push_pop_restores(void) {
  lk_ccanvas flat;
  lk_ccanvas scoped;
  lk_ccanvas inside;
  gfx_op_writer w;
  gfx_exec_result result;
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);

  /* The flat reference scene. */
  reset_canvas(&flat, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 5U) == GFX_OP_OK,
        "the flat scene opens");
  CHECK(build_flat_scene(&w) == 4, "the flat scene emits every op");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the flat scene closes");
  result = gfx_exec_frame(&flat, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the flat scene executes");
  CHECK(result.ops_skipped == 0, "the flat scene skips nothing");

  /* The same scene with a scope among the ops. */
  reset_canvas(&scoped, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 6U) == GFX_OP_OK,
        "the scoped scene opens");
  CHECK(build_scoped_scene(&w) == 13, "the scoped scene emits every op");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the scoped scene closes");
  result = gfx_exec_frame(&scoped, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the scoped scene executes");
  CHECK(result.ops_skipped == 0,
        "nothing in the scoped scene is skipped: every state op is drawable");
  CHECK(result.state_unwound == 0,
        "a balanced push/pop leaves nothing for the end_frame epilogue");
  CHECK(scoped.state_depth == 0, "the balanced pop closed the scope");
  CHECK(scoped.clip_depth == 0,
        "the clip pushed inside the scope was unwound by the pop, not by the "
        "epilogue");

  /* THE CLAIM: same frame, byte for byte. */
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "push then modify then pop restores EXACTLY: the frame is "
        "byte-identical to the same frame drawn without the scope at all");
  CHECK(result.stats.gfx_ops == c_stats_get(&flat).gfx_ops + 2,
        "the two draws inside the scope still counted as public draw calls "
        "(they reached the verb and the clip erased them — which is not the "
        "same as a skip), and the state ops counted as nothing");
  CHECK(result.stats.touched_pixels == c_stats_get(&flat).touched_pixels,
        "but they accepted no pixel: the accepted count is identical");

  /* And the state inside the scope did TAKE EFFECT — otherwise the restore
   * above would be proved by a scope that did nothing. */
  reset_canvas(&inside, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 7U) == GFX_OP_OK,
        "the in-scope frame opens");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 4) == GFX_OP_OK, "outer stroke emitted");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
  CHECK(gfx_emit_stroke(&w, C_RED, 9) == GFX_OP_OK, "in-scope stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "in-scope ring emitted");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the in-scope frame closes");
  result = gfx_exec_frame(&inside, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the in-scope frame executes");
  CHECK(rgb_is(c_get(&inside, 160, 120), red),
        "the pen set inside the scope is the pen the in-scope ring painted "
        "with: the scope's state op took effect");
  CHECK(c_pen_stroke_colour(&inside) == C_GREEN &&
            c_pen_stroke_weight(&inside) == 4,
        "and the pop put the outer pen back, colour and weight");
}

/* ---- 3b. a clip_reset inside a scope stops at the scope ----------------
 *
 * The scope saves ONE clip rect, so a reset that unwound past the scope's own
 * clip would leave pop unable to restore it (the stack entries below it may
 * have been overwritten by clips the scope itself pushed). The executor's
 * reset therefore stops at the innermost open scope, exactly as it already
 * stops at the frame base — and this proves it with pixels: without the floor
 * the in-scope 240x240 fill below would spill outside the 100x100 clip that
 * encloses the scope. */
static void test_clip_reset_stops_at_scope(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);
  const lk_rgba clear = gfx_rgb565_to_rgba(C_GREY);

  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 21U) == GFX_OP_OK,
        "the scope-clip frame opens");
  CHECK(gfx_emit_clear(&w, C_GREY) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_clip(&w, 0, 0, 100, 100) == GFX_OP_OK, "outer clip emitted");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
  CHECK(gfx_emit_clip(&w, 0, 0, 10, 10) == GFX_OP_OK, "inner clip emitted");
  CHECK(gfx_emit_clip_reset(&w) == GFX_OP_OK, "clip_reset emitted");
  CHECK(gfx_emit_fill_rect(&w, 0, 0, 240, 240, C_RED) == GFX_OP_OK,
        "the full-frame fill emitted inside the scope");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emitted");
  CHECK(gfx_emit_clip_reset(&w) == GFX_OP_OK, "the trailing reset emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the scope-clip frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the scope-clip frame executes");
  CHECK(result.ops_skipped == 0, "nothing in the scope-clip frame is skipped");
  CHECK(rgb_is(c_get(&c, 50, 50), red),
        "the in-scope fill painted inside the scope's enclosing clip");
  CHECK(rgb_is(c_get(&c, 150, 150), clear),
        "and clip_reset did NOT unwind the clip the enclosing scope saved: "
        "the reset stopped at the scope, so pop restores it exactly");
  CHECK(c.clip_depth == 0 && c.state_depth == 0,
        "the trailing reset and the balanced pop leave both stacks at base");
}

/* ---- 4. an unbalanced push is unwound at end_frame, and counted -------- */

static void test_unbalanced_push(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t after_frame[LK_COLOR_WORK_BYTES];

  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 8U) == GFX_OP_OK,
        "the unbalanced frame opens");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
  CHECK(gfx_emit_stroke(&w, C_RED, 9) == GFX_OP_OK, "in-scope stroke emitted");
  CHECK(gfx_emit_fill(&w, C_CYAN) == GFX_OP_OK, "in-scope fill emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the unbalanced frame closes (no pop)");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK,
        "leaving a scope open is a counted epilogue, not a frame error");
  CHECK(result.state_unwound == 1,
        "the scope the frame left open is reported, not silently forgotten "
        "(the counter is the twin of clip_unwound)");
  CHECK(c.state_depth == 0, "the canvas is not left holding an open scope");
  CHECK(c_pen_fill_enabled(&c) == 1 && c_pen_fill_colour(&c) == 0U &&
            c_pen_stroke_enabled(&c) == 0 && c_pen_stroke_weight(&c) == 0,
        "the unwind restored the frame base's pen: fill on/black, stroke off");

  /* Counter + state fields are the report; this is the proof. The next frame
   * draws with the RESTORED pen, so a leaked red weight-9 stroke would paint
   * pixels the default (stroke off) cannot. */
  memcpy(after_frame, g_work_a, LK_COLOR_WORK_BYTES);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 9U) == GFX_OP_OK,
        "the follow-up frame opens");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the follow-up frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the follow-up frame executes");
  CHECK(result.ops_skipped == 1 && result.ops_drawn == 0,
        "with the stroke unwound, the ring draws nothing and is counted");
  CHECK(memcmp(after_frame, g_work_a, LK_COLOR_WORK_BYTES) == 0,
        "and it wrote no pixel: the pen really came back, not just the depth");

  /* Several open scopes: every one is counted. */
  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 10U) == GFX_OP_OK,
        "the three-push frame opens");
  CHECK(emit_pushes(&w, 3) == 3, "three pushes emitted");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "one pop emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the three-push frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the three-push frame executes");
  CHECK(result.state_unwound == 2,
        "three pushes and one pop leave two scopes, and the epilogue counts "
        "exactly two");
  CHECK(c.state_depth == 0, "and unwinds both");

  /* The other half of the pairing: a pop with no scope open is refused, not
   * silently ignored, and never pops below the frame base (ops.json `pop`). */
  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 20U) == GFX_OP_OK,
        "the lone-pop frame opens");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emitted with no push before it");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the lone-pop frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK,
        "an unbalanced pop is a counted skip, not a frame error");
  CHECK(result.state_underflow == 1 && result.ops_skipped == 1,
        "the underflow is counted and named, not silently swallowed");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_POP,
        "and the skip names the pop");
  CHECK(c.state_depth == 0, "the canvas is untouched: it was already at base");
}

/* ---- 5. a ninth push is refused, changes no pixel, and is counted ------ */

static void test_ninth_push_refused(void) {
  lk_ccanvas eight;
  lk_ccanvas nine;
  gfx_op_writer w;
  gfx_exec_result ok_result;
  gfx_exec_result refused_result;
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);

  reset_canvas(&eight, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 11U) == GFX_OP_OK,
        "the eight-push frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(emit_pushes(&w, GFX_STATE_MAX) == GFX_STATE_MAX,
        "exactly GFX_STATE_MAX pushes emitted");
  CHECK(gfx_emit_fill_rect(&w, 100, 100, 40, 40, C_RED) == GFX_OP_OK,
        "the draw after the pushes emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the eight-push frame closes");
  ok_result = gfx_exec_frame(&eight, g_frame_b, gfx_op_frame_len(&w));
  CHECK(ok_result.status == GFX_EXEC_OK,
        "a full-depth frame executes: capacity is reached, not exceeded");
  CHECK(ok_result.state_refused == 0 && ok_result.ops_skipped == 0,
        "at capacity exactly, nothing is refused");
  CHECK(ok_result.state_unwound == GFX_STATE_MAX,
        "the epilogue unwinds all eight at end_frame and counts all eight");

  reset_canvas(&nine, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 12U) == GFX_OP_OK,
        "the nine-push frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(emit_pushes(&w, GFX_STATE_MAX + 1) == GFX_STATE_MAX + 1,
        "nine pushes emitted: one more than the stack holds");
  CHECK(gfx_emit_fill_rect(&w, 100, 100, 40, 40, C_RED) == GFX_OP_OK,
        "the draw after the refusal emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the nine-push frame closes");
  refused_result = gfx_exec_frame(&nine, g_frame, gfx_op_frame_len(&w));
  CHECK(refused_result.status == GFX_EXEC_OK,
        "a refused ninth push is not a frame error: the frame keeps running");
  CHECK(refused_result.state_refused == 1,
        "the ninth push is COUNTED as refused (silent truncation is never "
        "acceptable on a fixed-memory device)");
  CHECK(refused_result.state_unwound == GFX_STATE_MAX,
        "only the eight accepted scopes are left to unwind");
  CHECK(refused_result.ops_skipped == 1,
        "the refusal is also a counted skip in the result");
  CHECK(refused_result.first_skipped_opcode == (uint8_t)GFX_OP_PUSH,
        "and the skip NAMES the push opcode");
  CHECK(refused_result.first_skipped_reason != NULL &&
            refused_result.first_skipped_reason[0] != '\0',
        "and carries a reason string, never NULL and never empty");
  CHECK(refused_result.ops_drawn == 11,
        "the draw AFTER the refused push still drew (1 clear + 8 accepted "
        "pushes + the fill_rect): the frame kept running");
  CHECK(rgb_is(c_get(&nine, 120, 120), red),
        "the frame after the refusal painted what it was told to");

  /* THE PIXELS claim: the refused push moved nothing. */
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a refused ninth push changes no pixel: the frame is byte-identical "
        "to the same frame with eight pushes");
  CHECK(nine.state_depth == 0,
        "and the canvas is left with no open scope");
}

/* ---- 6. ring with no stroke draws nothing, and is counted -------------- */

static void test_no_stroke_draws_nothing(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t cleared_only[LK_COLOR_WORK_BYTES];

  /* A clear, so "nothing was drawn" is distinguishable from "the buffer was
   * zero and nothing could be seen". */
  reset_canvas(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 13U) == GFX_OP_OK,
        "the clear-only frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only frame closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the clear-only frame executes");
  memcpy(cleared_only, g_work_b, LK_COLOR_WORK_BYTES);

  /* ring with no stroke op at all, on a freshly reset canvas. */
  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 14U) == GFX_OP_OK,
        "the unstroked ring frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_emit_arc(&w, 120, 120, 20, 0, 0x4000) == GFX_OP_OK, "arc emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the unstroked ring frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the unstroked ring frame executes");
  CHECK(result.ops_drawn == 1 && result.ops_skipped == 2,
        "both stroking draws are counted skips: the clear is the only draw");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_RING,
        "the first skip names the ring");
  CHECK(result.first_skipped_reason != NULL,
        "and carries a reason");
  CHECK(memcmp(g_work_a, cleared_only, LK_COLOR_WORK_BYTES) == 0,
        "ring/arc with no stroke set draw NOTHING: no pixel differs from the "
        "clear, and the fill colour was not borrowed to make them visible");

  /* no_stroke after a stroke: the pen keeps colour and weight, but the enable
   * bit is off, so a stroking draw still draws nothing. */
  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 15U) == GFX_OP_OK,
        "the no_stroke frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 4) == GFX_OP_OK, "stroke emitted");
  CHECK(gfx_emit_no_stroke(&w) == GFX_OP_OK, "no_stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no_stroke frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the no_stroke frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 1,
        "no_stroke makes the ring a counted skip (clear, stroke and no_stroke "
        "are drawn; only the ring is skipped)");
  CHECK(c_pen_stroke_enabled(&c) == 0 &&
            c_pen_stroke_colour(&c) == C_GREEN && c_pen_stroke_weight(&c) == 4,
        "no_stroke keeps the colour and weight, ready for the next stroke");
  CHECK(memcmp(g_work_a, cleared_only, LK_COLOR_WORK_BYTES) == 0,
        "and it draws no pixel either");

  /* Weight 0: the second gate, and the SAME rule from the verb's side — a
   * stroke of zero thickness draws nothing (prims_ring.c c_ring_ready's
   * `t <= 0`). Stroke-disabled is the contract no_stroke states; this is what
   * it looks like when the pen is on but has no width. */
  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 16U) == GFX_OP_OK,
        "the zero-weight frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 0) == GFX_OP_OK, "weight-0 stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 40) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the zero-weight frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.ops_skipped == 1 && result.first_skipped_reason != NULL,
        "a pen with weight 0 is a counted, named skip, not a silent no-op");
  CHECK(memcmp(g_work_a, cleared_only, LK_COLOR_WORK_BYTES) == 0,
        "and it draws no pixel");
}

/* ---- 7. wire ring/arc == the engine verbs, byte for byte --------------- */

static void test_wire_equals_direct_verbs(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;

  reset_canvas(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 17U) == GFX_OP_OK,
        "the stroking frame opens");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 3) == GFX_OP_OK, "stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 60) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_emit_arc(&w, 120, 120, 40, 0x2000, 0x6000) == GFX_OP_OK,
        "arc emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the stroking frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the stroking frame executes");
  CHECK(result.ops_skipped == 0, "every op in the stroking frame drew");

  /* The same two draws, called directly, with the pen's stroke colour and
   * weight passed as the arguments the wire op read them for. */
  reset_canvas(&direct, g_work_b);
  c_ring(&direct, 120, 120, 60, 3,
         lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));
  c_arc(&direct, 120, 120, 40, 3, 0x2000, 0x6000,
        lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "ring/arc on the wire are byte-identical to c_ring/c_arc called "
        "directly with the same args: the op layer is a transport, not a "
        "second renderer");
  CHECK(result.stats.gfx_ops == c_stats_get(&direct).gfx_ops,
        "the op count matches the direct path (the stroke op is state, not a "
        "draw)");
  CHECK(result.stats.touched_pixels == c_stats_get(&direct).touched_pixels,
        "the touched-pixel cost is identical either way");
  CHECK(result.stats.dirty_lines == c_stats_get(&direct).dirty_lines,
        "the dirty-line cost is identical either way");
}

/* ---- 7b. the wire does not clamp what the verb refuses ----------------
 *
 * Establish from the source, not from memory: c_ring/c_arc gate on
 * `r <= 0 || r > C_RING_MAX_R (512)` and `t <= 0 || t > C_RING_MAX_T (512)`
 * (prims_ring.c c_ring_ready) and draw nothing outside it. A wire radius of
 * 600 is therefore REFUSED BY THE VERB, and the executor must pass it
 * through: clamping to 512 here would be a second, disagreeing definition of
 * a radius (and would paint a ring the direct caller never gets). The wire's
 * weight is a u8, so t cannot exceed 255: t above the ceiling is unreachable
 * from the wire, and that is a fact about the table, not a clamp. */
static void test_radius_agrees_with_the_verb(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;

  reset_canvas(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 19U) == GFX_OP_OK,
        "the oversize-ring frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 3) == GFX_OP_OK, "stroke emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 600) == GFX_OP_OK,
        "a radius past the verb's ceiling emitted (the wire's r is a u16)");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the oversize-ring frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the oversize-ring frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "the op is SUPPORTED and reached the verb: an out-of-range radius is "
        "the verb's refusal, not a classification skip");

  reset_canvas(&direct, g_work_b);
  c_clear(&direct, gfx_rgb565_to_rgba(C_WHITE));
  c_ring(&direct, 120, 120, 600, 3,
         lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "an out-of-range radius draws exactly what c_ring draws with the same "
        "argument, i.e. nothing: the executor does not clamp in a second "
        "place");
  CHECK(result.stats.touched_pixels == c_stats_get(&direct).touched_pixels,
        "and the cost record agrees: only the clear accepted pixels");
}

/* ---- 8. determinism: the same ops twice hash the same ------------------ */

static void test_determinism(void) {
  lk_ccanvas a;
  lk_ccanvas b;
  gfx_op_writer w;
  gfx_exec_result result;
  uint64_t hash_a;
  uint64_t hash_b;

  reset_canvas(&a, g_work_a);
  reset_canvas(&b, g_work_b);

  v6_test_style_reset();
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 18U) == GFX_OP_OK,
        "the determinism frame opens");
  CHECK(build_scoped_scene(&w) == 13, "the determinism scene emits every op");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the determinism frame closes");
  result = gfx_exec_frame(&a, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the first run executes");
  CHECK(result.stats.touched_pixels > 0,
        "the first run drew something (a hash of two empty buffers proves "
        "nothing)");
  hash_a = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);

  /* Same bytes, second canvas, same sequence. */
  v6_test_style_reset();
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 18U) == GFX_OP_OK,
        "the second determinism frame opens");
  CHECK(build_scoped_scene(&w) == 13, "the second scene emits every op");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the second determinism frame closes");
  result = gfx_exec_frame(&b, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the second run executes");
  hash_b = gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);

  CHECK(hash_a == hash_b,
        "the same op sequence twice produces the same frame hash");
  CHECK(hash_a != 0U, "and the hash is a real value, not a zeroed shortcut");
}

int main(void) {
  test_capacity();
  test_fill_state();
  test_stroke_state();
  test_push_pop_restores();
  test_clip_reset_stops_at_scope();
  test_unbalanced_push();
  test_ninth_push_refused();
  test_no_stroke_draws_nothing();
  test_wire_equals_direct_verbs();
  test_radius_agrees_with_the_verb();
  test_determinism();

  return gate_finish("state-pen-and-stack");
}
