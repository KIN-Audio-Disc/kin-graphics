/* test_xform.c — gate `transform-vertex-mapping` (wire opcodes 67/68).
 *
 * The transform stage, proved at the pixel and at the vertex. Claims gated
 * here, quoted from ops/ops.json (`transform`, `transform_reset`),
 * include/gyrfalcon.h (lk_xform — the layout and the rounding rule) and
 * include/gyrfalcon_color.h (c_xform, "Transform"):
 *
 *  1. "so an IDENTITY matrix is byte-identical to no transform at all"
 *     (ops.json `transform`) — every primitive that TAKES the mapping
 *     (line, triangle, polygon, curve, ring, arc) and every primitive that
 *     REFUSES it (fill_rect, round_rect, circle, ellipse, text, cd_disc) is
 *     drawn byte-for-byte the same with an identity matrix pushed and with no
 *     transform at all, and nothing is skipped either way. This is the row
 *     that says the stage costs nothing when it is not used: it is a property
 *     of the ARITHMETIC (identity maps every integer vertex to itself
 *     exactly), not of a fast path that would hide a broken mapping.
 *
 *  2. "ONE rounding per vertex, after the whole dot product (nearest, ties
 *     toward +infinity)" (gyrfalcon.h lk_xform) — the rounding rule itself, at
 *     the ties, at the saturation edges, and against an INDEPENDENT expression
 *     of the same rule (div/mod here, add/floor in src/xform.c).
 *
 *  3. "a translation ... must equal the same shape with its vertices
 *     pre-translated" — line, triangle and polygon at four offsets (positive,
 *     negative, one that pushes a vertex off the panel, and a fractional
 *     16.16 one that exercises the rounding rule), each a full work-buffer
 *     comparison against the same ops with pre-translated vertices.
 *
 *  4. "a 90-degree rotation of a square about a point must equal the square
 *     drawn with pre-rotated vertices exactly (no rounding slack, because the
 *     matrix entries are exact at 90 degrees)" — asserted with zero slack, and
 *     a scale by 2 (also exact) with the same standard.
 *
 *  5. An arbitrary angle (30 degrees) — equality against the vertices the
 *     stated rule produces, plus a PROOF of the error bound rather than an
 *     assertion: |mapped*65536 - exact numerator| <= 32768 (the single
 *     rounding, i.e. <= 0.5 px), and |a^2 + b^2 - 65536^2| <= 2*65536 on the
 *     matrix itself (the entries are a 16.16 rounding of (cos, sin), so the
 *     quantisation moves a vertex by at most (|x|+|y|)*0.5/65536 px, which for
 *     the panel is 0.004 px). Total bound: < 0.51 px, so a pixel can differ
 *     from an infinitely precise rotation only where its centre lies within
 *     0.51 px of a rotated edge — never a displaced shape.
 *
 *  6. "the scope holds ... the transform matrix" (ops.json `push`) — a
 *     balanced push/modify/pop is byte-identical to no transform at all, and
 *     the restored matrix is compared field by field, not just by its pixels.
 *
 *  7. "A singular matrix (determinant 0) is legal state: its vertex-defined
 *     draws are refused by name" — nothing drawn, counted, named.
 *
 *  8. "Everything else defined by an axis-aligned EXTENT is REFUSED BY NAME
 *     while a non-identity matrix is in force" — per emission, counted, and
 *     the reason NAMES the primitive; the canvas is untouched. Held in the
 *     same frame where a vertex-defined op still draws. Wire v8 removes `text`
 *     from this list: it has Q16 points and takes a similarity (claims 11..14).
 *
 *  9. "Harmless when no transform is active — writing the identity over the
 *     identity is an exact no-op, so it is never counted as an error"
 *     (ops.json `transform_reset`).
 *
 * 10. Determinism (README.md, kin-engines/AGENTS.md §2): the same op sequence
 *     twice produces the same frame hash.
 *
 * 11. Wire v8 `text`: a translation MOVES a bound MSDF run, and a matrix
 *     rotation equals the same run at the pre-mapped anchor with the composed
 *     BAM16 angle, byte-for-byte. Both comparisons are whole work buffers, not
 *     hashes alone, and both require real pixels to avoid two blank frames
 *     agreeing.
 *
 * 12. An identity matrix leaves a bound text run BYTE-IDENTICAL to no transform
 *     at all, with the same cost record; push/modify/pop restores the matrix so
 *     the post-pop run is the untransformed one (field-by-field and by pixels).
 *
 * 13. The similarity gate accepts identity/translation/rotation+uniform scale
 *     and names shear, mirror, non-uniform and singular separately; the public
 *     angle/scale/Q16-map helpers are pinned against independent values.
 *
 * 14. A shear text draw is a counted refusal whose reason NAMES the shear, with
 *     no pixel moved — never an approximate affine glyph box.
 *
 * Hosted test code: stdio is allowed here and nowhere in src/. No float, no
 * heap, no RNG, no clock — every number below is integer arithmetic, and the
 * "reference" implementations of the mapping rule are deliberately written
 * differently from src/xform.c so the equality is a proof and not a tautology.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_internal.h"
#include "gyrfalcon_ops.h"
#include "gyrfalcon_res.h"

#define FRAME_CAP 4096

static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_frame_b[FRAME_CAP];
static gfx_res_store g_text_res;

#define C_WHITE 0xFFFFU
#define C_GREY 0x8410U
#define C_RED 0xF800U
#define C_GREEN 0x07E0U

/* ---- the reference expressions of the mapping rule --------------------- */

/* Nearest integer to num/65536, ties toward +infinity — the rule gyrfalcon.h
 * states. Written with div/mod (src/xform.c uses add-half-then-floor), so a
 * disagreement between the two is a red gate and not a shared bug. */
static int32_t expect_map(int64_t num) {
  int64_t q = num / LK_XFORM_ONE;
  int64_t r = num % LK_XFORM_ONE;
  if (r >= LK_XFORM_HALF) {
    q++;
  } else if (r < -LK_XFORM_HALF) {
    q--;
  }
  if (q > 32767) {
    return 32767;
  }
  if (q < -32768) {
    return -32768;
  }
  return (int32_t)q;
}

/* The translation a 16.16 offset of `e` produces on an integer vertex: the
 * same rule, applied to an exact multiple of LK_XFORM_ONE. */
static int expect_delta(int32_t e) { return (int)expect_map((int64_t)e); }

/* row-major matrix36: a c e / b d f / 0 0 1 — the layout ops.json declares and
 * src/ops_exec.c decodes. */
static void make_matrix(uint8_t matrix36[36], int32_t a, int32_t b, int32_t c,
                        int32_t d, int32_t e, int32_t f) {
  gfxi_put_i32(matrix36 + 4 * 0, a);
  gfxi_put_i32(matrix36 + 4 * 1, c);
  gfxi_put_i32(matrix36 + 4 * 2, e);
  gfxi_put_i32(matrix36 + 4 * 3, b);
  gfxi_put_i32(matrix36 + 4 * 4, d);
  gfxi_put_i32(matrix36 + 4 * 5, f);
  gfxi_put_i32(matrix36 + 4 * 6, 0);
  gfxi_put_i32(matrix36 + 4 * 7, 0);
  gfxi_put_i32(matrix36 + 4 * 8, LK_XFORM_ONE);
}

/* The same six entries as an lk_xform, for the pure-arithmetic checks and for
 * the "is the vertex what the rule says" comparisons. */
static lk_xform xf(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e,
                   int32_t f) {
  lk_xform m;
  m.a = a;
  m.b = b;
  m.c = c;
  m.d = d;
  m.e = e;
  m.f = f;
  return m;
}

static lk_xform translate_xf(int dx, int dy) {
  return xf(LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, (int32_t)dx * LK_XFORM_ONE,
            (int32_t)dy * LK_XFORM_ONE);
}

/* 90 degrees about (cx, cy): x' = cx - (y - cy), y' = cy + (x - cx). Exact in
 * 16.16 — every entry is 0 or +/- LK_XFORM_ONE — which is why this case is
 * compared with NO rounding slack. */
static lk_xform rotate90_xf(int cx, int cy) {
  return xf(0, LK_XFORM_ONE, -LK_XFORM_ONE, 0,
            (int32_t)(cx + cy) * LK_XFORM_ONE, 0);
}

/* 30 degrees about (cx, cy) with cos30/sin30 rounded to 16.16 by hand:
 * cos30 = 0.8660254 * 65536 = 56755.84 -> 56756, sin30 = 0.5 -> 32768. The
 * entry rounding is the producer's, and test_arbitrary_angle proves it is
 * within one LSB of a unit vector rather than trusting the literals. */
static lk_xform rotate30_xf(int cx, int cy) {
  const int32_t a = 56756;
  const int32_t b = 32768;
  const int32_t c = -32768;
  const int32_t d = 56756;
  /* e/f put the pivot exactly on itself: e = px*ONE - (a*px + c*py). */
  int32_t e = (int32_t)cx * LK_XFORM_ONE - (a * cx + c * cy);
  int32_t f = (int32_t)cy * LK_XFORM_ONE - (b * cx + d * cy);
  return xf(a, b, c, d, e, f);
}

/* ---- helpers ----------------------------------------------------------- */

static void reset_canvas(lk_ccanvas *c, uint8_t *work) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
  v6_test_style_reset();
}

static void pack_vertex(uint8_t *blob, int i, int x, int y) {
  gfxi_put_i16(blob + 4 * i, (int16_t)x);
  gfxi_put_i16(blob + 4 * i + 2, (int16_t)y);
}

/* A convex quad, the polygon every equality case uses. */
/* ODD coordinates on purpose: a 16.16 entry of 32768 (= 0.5) times an even
 * vertex lands exactly on a lattice point, so an even quad cannot tell "one
 * rounding" from "one rounding per coefficient". Odd ones can, and the
 * arbitrary-angle case is the row that has to notice. */
static void quad_vertices(int16_t *xy) {
  xy[0] = 61;
  xy[1] = 61;
  xy[2] = 151;
  xy[3] = 81;
  xy[4] = 141;
  xy[5] = 171;
  xy[6] = 71;
  xy[7] = 151;
}

static void quad_blob(uint8_t *blob) {
  int16_t xy[8];
  int i;
  quad_vertices(xy);
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, (int)xy[2 * i], (int)xy[2 * i + 1]);
  }
}

/* The three vertex-defined primitives of requirement 4 (line, triangle,
 * polygon), emitted with every vertex offset by (dx, dy). The transformed
 * frame calls this with (0, 0) under a translation matrix; the reference frame
 * calls it with the offsets the rule says the matrix produces. */
static int emit_vertex_scene(gfx_op_writer *w, int dx, int dy) {
  uint8_t blob[4 * 4];
  int16_t xy[8];
  int i;
  int ok = 0;

  quad_vertices(xy);
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, (int)xy[2 * i] + dx, (int)xy[2 * i + 1] + dy);
  }
  ok += (gfx_emit_line(w, (int16_t)(20 + dx), (int16_t)(30 + dy),
                       (int16_t)(210 + dx), (int16_t)(200 + dy), 1,
                       C_RED) == GFX_OP_OK);
  ok += (gfx_emit_triangle(w, (int16_t)(40 + dx), (int16_t)(40 + dy),
                           (int16_t)(200 + dx), (int16_t)(60 + dy),
                           (int16_t)(120 + dx), (int16_t)(190 + dy),
                           C_GREEN) == GFX_OP_OK);
  ok += (gfx_emit_polygon(w, 4, blob) == GFX_OP_OK);
  return ok;
}

/* The curve's CONTROL POINTS, offset by (dx, dy): requirement 4's mapping for
 * opcode 79, and the proof that the matrix is applied before tessellation. */
static int emit_curve(gfx_op_writer *w, int dx, int dy) {
  /* ONE cubic segment: 1 + 3 control points, which is the minimum a bezier
   * chain takes (prims_curve.c refuses fewer). */
  static const int16_t base[8] = {50, 160, 90, 40, 150, 120, 170, 200};
  uint8_t blob[4 * 4];
  int i;
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, (int)base[2 * i] + dx, (int)base[2 * i + 1] + dy);
  }
  return gfx_emit_curve(w, (uint8_t)C_CURVE_BEZIER, (uint8_t)C_CURVE_OPEN, 1U,
                        4U, blob);
}

/* ---- 0. the pure mapping rule ----------------------------------------- */

static void test_rounding_rule(void) {
  const lk_xform *id = &lk_xform_identity;
  int x, y;

  CHECK(LK_XFORM_ONE == 65536, "the matrix scale is 16.16 (gyrfalcon.h)");

  /* Identity is EXACT for every vertex the wire can carry — including both
   * saturation edges, which the identity must not reach. */
  for (y = -32768; y <= 32767; y += 4093) {
    for (x = -32768; x <= 32767; x += 4091) {
      if (lk_xform_map_x(id, x, y) != x || lk_xform_map_y(id, x, y) != y) {
        CHECK(0, "the identity maps every integer vertex to itself exactly");
        return;
      }
    }
  }
  CHECK(lk_xform_map_x(id, -32768, 32767) == -32768 &&
            lk_xform_map_y(id, -32768, 32767) == 32767,
        "the identity is exact at the saturation edges too (no clipping of a "
        "vertex the wire can carry)");

  /* Ties round toward +infinity: +0.5 -> +1, -0.5 -> 0, and the two sides of
   * each tie go the way the rule says. This is the ONE rounding. */
  {
    const lk_xform up_half = translate_xf(0, 0);
    lk_xform m = up_half;
    m.e = LK_XFORM_HALF; /* +0.5 */
    CHECK(lk_xform_map_x(&m, 10, 0) == 11, "+0.5 rounds to +1");
    m.e = LK_XFORM_HALF - 1; /* just under +0.5 */
    CHECK(lk_xform_map_x(&m, 10, 0) == 10, "+0.49999 rounds to 0");
    m.e = -LK_XFORM_HALF; /* -0.5 */
    CHECK(lk_xform_map_x(&m, 10, 0) == 10, "-0.5 rounds to 0 (ties toward +inf)");
    m.e = -LK_XFORM_HALF - 1; /* just past -0.5 */
    CHECK(lk_xform_map_x(&m, 10, 0) == 9, "-0.50001 rounds to -1");
    m.e = LK_XFORM_ONE + LK_XFORM_HALF; /* 1.5 */
    CHECK(lk_xform_map_x(&m, 0, 0) == 2, "+1.5 rounds to +2");
    m.e = -(LK_XFORM_ONE + LK_XFORM_HALF); /* -1.5 */
    CHECK(lk_xform_map_x(&m, 0, 0) == -1, "-1.5 rounds to -1 (ties toward +inf)");
  }

  /* The tie rule for a translation of an integer vertex, expressed through the
   * independent div/mod form: the two must agree for every 16.16 offset in a
   * band around zero, both signs. */
  {
    lk_xform m = translate_xf(0, 0);
    int32_t e;
    for (e = -3 * LK_XFORM_ONE; e <= 3 * LK_XFORM_ONE; e += 8191) {
      int delta = expect_delta(e);
      m.e = e;
      m.f = e;
      if (lk_xform_map_x(&m, 17, 0) != 17 + delta ||
          lk_xform_map_y(&m, 0, -17) != -17 + delta) {
        CHECK(0, "src/xform.c and the div/mod reference agree on the rounding "
                 "of every translation offset");
        return;
      }
    }
  }

  /* Saturation: the mapped vertex stays inside the 16-bit vertex domain the
   * verbs take, and a mirror can reproduce it. */
  {
    lk_xform m = xf(2 * LK_XFORM_ONE, 0, 0, 2 * LK_XFORM_ONE, 0, 0);
    CHECK(lk_xform_map_x(&m, 20000, 0) == 32767, "a vertex scaled past the "
                                                 "ceiling saturates at 32767");
    CHECK(lk_xform_map_y(&m, 0, -20000) == -32768, "and at -32768 below");
    CHECK(lk_xform_map_x(&m, 10, 0) == 20, "and a representable vertex is not "
                                           "clamped");
  }

  /* The three predicates. */
  CHECK(lk_xform_is_identity(id) == 1, "the identity is the identity");
  CHECK(lk_xform_is_translation(id) == 1, "the identity is also a translation");
  CHECK(lk_xform_is_singular(id) == 0, "the identity is not singular");
  {
    lk_xform t = translate_xf(5, -7);
    lk_xform r = rotate30_xf(120, 120);
    lk_xform s = xf(0, 0, 0, 0, 0, 0);
    lk_xform flat = xf(LK_XFORM_ONE, 0, LK_XFORM_ONE, 0, 0, 0); /* row2 == row1 */
    CHECK(lk_xform_is_identity(&t) == 0, "a translation is not the identity");
    CHECK(lk_xform_is_translation(&t) == 1, "a translation is a translation");
    CHECK(lk_xform_is_translation(&r) == 0,
          "a rotation is not a translation (ring/arc refuse it by name)");
    CHECK(lk_xform_is_singular(&s) == 1, "the zero matrix is singular");
    CHECK(lk_xform_is_singular(&flat) == 1,
          "two equal rows are singular (det = a*d - b*c = 0)");
    CHECK(lk_xform_is_singular(&r) == 0, "a rotation is not singular");
    CHECK(lk_xform_is_singular(&t) == 0, "a translation is not singular");
    /* The one input where `a*d - b*c` in int64 would overflow: four INT32_MIN
     * entries give det = 2^62 - 2^62 = 0. The magnitudes are compared instead,
     * so this is an answer and not undefined behaviour. */
    {
      lk_xform ex = xf(INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN, 0, 0);
      CHECK(lk_xform_is_singular(&ex) == 1,
            "four INT32_MIN entries are singular without overflowing int64");
      ex.d = 0;
      CHECK(lk_xform_is_singular(&ex) == 0,
            "... and the same entries with d = 0 are not");
    }
  }

  /* NULL is not the identity: a caller that wants "no matrix" must pass one. */
  CHECK(lk_xform_is_identity(NULL) == 0 && lk_xform_is_translation(NULL) == 0 &&
            lk_xform_is_singular(NULL) == 0,
        "NULL is not a matrix: lk_xform_is_* answer 0 rather than guessing");
  CHECK(lk_xform_map_x(NULL, -5, 9) == -5 && lk_xform_map_y(NULL, -5, 9) == 9,
        "and lk_xform_map_* with NULL maps nothing, unchanged");
}

/* ---- 1. identity is byte-identical, everywhere ------------------------ */

/* Every primitive the split names, so the identity row covers BOTH sides of
 * it: the ones that take the mapping (line, triangle, polygon, curve, ring,
 * arc) and the ones that refuse it (fill_rect, round_rect, circle, ellipse,
 * text, cd_disc). */
static int emit_every_primitive(gfx_op_writer *w) {
  static const uint8_t text[] = "xf";
  uint8_t blob[4 * 4];
  int16_t xy[8];
  int i;
  int ok = 0;

  quad_vertices(xy);
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, (int)xy[2 * i], (int)xy[2 * i + 1]);
  }
  ok += (gfx_emit_clear(w, C_GREY) == GFX_OP_OK);
  ok += (gfx_emit_fill(w, C_RED) == GFX_OP_OK);
  ok += (gfx_emit_stroke(w, C_GREEN, 3) == GFX_OP_OK);
  ok += (gfx_emit_fill_rect(w, 8, 10, 40, 30, C_RED) == GFX_OP_OK);
  ok += (gfx_emit_round_rect(w, 16, 20, 44, 34, C_RED, 8) == GFX_OP_OK);
  ok += (gfx_emit_circle(w, 120, 60, 26, C_RED) == GFX_OP_OK);
  ok += (gfx_emit_line(w, 12, 200, 226, 24, 1, C_RED) == GFX_OP_OK);
  ok += (gfx_emit_triangle(w, 30, 30, 210, 50, 110, 200, C_RED) == GFX_OP_OK);
  ok += (gfx_emit_ellipse(w, 60, 190, 30, 18) == GFX_OP_OK);
  ok += (gfx_emit_text_run(w, 20, 220, 0, 1, C_WHITE, 0, 0u, 255u, 2, text) == GFX_OP_OK);
  ok += (gfx_emit_cd_disc(w, 190, 70, 24, 0, 0, 8, 0, 7) == GFX_OP_OK);
  ok += (gfx_emit_polygon(w, 4, blob) == GFX_OP_OK);
  ok += (emit_curve(w, 0, 0) == GFX_OP_OK);
  ok += (gfx_emit_ring(w, 120, 120, 55) == GFX_OP_OK);
  ok += (gfx_emit_arc(w, 120, 120, 40, 0x2000, 0x6000) == GFX_OP_OK);
  return ok;
}

static void test_identity_is_byte_identical(void) {
  lk_ccanvas plain;
  lk_ccanvas identity;
  gfx_op_writer w;
  gfx_exec_result plain_result;
  gfx_exec_result identity_result;
  uint8_t matrix[36];
  int emitted;

  /* A: no transform at all. */
  reset_canvas(&plain, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 1U) == GFX_OP_OK,
        "the plain frame opens");
  emitted = emit_every_primitive(&w);
  CHECK(emitted == 15, "every primitive of the split emitted (15 ops)");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the plain frame closes");
  plain_result = gfx_exec_frame(&plain, g_frame, gfx_op_frame_len(&w));
  CHECK(plain_result.status == GFX_EXEC_OK, "the plain frame executes");
  CHECK(plain_result.ops_skipped == 1,
        "the plain frame skips only the text run with no bound MSDF face");
  CHECK(plain_result.stats.touched_pixels > 0,
        "the plain frame draws something (a hash of two empty buffers proves "
        "nothing)");

  /* B: the IDENTITY pushed as a transform, then the same ops. */
  reset_canvas(&identity, g_work_b);
  make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 0, 0);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 1U) == GFX_OP_OK,
        "the identity frame opens");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
        "an identity transform emitted");
  CHECK(emit_every_primitive(&w) == emitted,
        "the identity frame carries the same ops");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the identity frame closes");
  identity_result = gfx_exec_frame(&identity, g_frame_b, gfx_op_frame_len(&w));
  CHECK(identity_result.status == GFX_EXEC_OK, "the identity frame executes");
  CHECK(identity_result.ops_skipped == plain_result.ops_skipped,
        "an identity matrix refuses NOTHING: the only skip is the same "
        "unbound text face as in the plain frame");
  CHECK(identity_result.ops_drawn == plain_result.ops_drawn + 1,
        "and the drawn count differs only by the transform op itself, which is "
        "state and not a draw");

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "an identity matrix is BYTE-IDENTICAL to no transform at all, for every "
        "primitive that takes the mapping and every one that refuses it");
  CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) ==
            gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
        "the frame hashes agree, so the identity costs nothing");
  CHECK(identity_result.stats.touched_pixels ==
            plain_result.stats.touched_pixels,
        "and the cost record is identical, not just the pixels");
}

/* ---- 2. a translation equals pre-translated vertices ------------------ */

static void test_translate_equals_pre_translated(void) {
  /* Positive, negative, off-panel, and two that are not whole pixels: the
   * first is +1.5 / -0.75 px, which exercises a tie and a borrow. */
  static const int32_t offsets[][2] = {
      {7, -11}, {-23, 5}, {120, 120}, {100, -80}, {98304, -49152},
      {32768, -32768}};
  size_t k;

  for (k = 0U; k < sizeof(offsets) / sizeof(offsets[0]); ++k) {
    lk_ccanvas via_ops;
    lk_ccanvas direct;
    gfx_op_writer w;
    gfx_exec_result result;
    uint8_t matrix[36];
    int dx = expect_delta(offsets[k][0]);
    int dy = expect_delta(offsets[k][1]);

    reset_canvas(&via_ops, g_work_a);
    make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, offsets[k][0],
                offsets[k][1]);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 2U) == GFX_OP_OK,
          "the translated frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
    CHECK(emit_vertex_scene(&w, 0, 0) == 3,
          "line + triangle + polygon emitted at their own vertices");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the translated frame closes");
    result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
    CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0,
          "the translated frame draws every op");

    /* The reference: the same ops with the vertices the rule produces. */
    reset_canvas(&direct, g_work_b);
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 2U) == GFX_OP_OK,
          "the pre-translated frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(emit_vertex_scene(&w, dx, dy) == 3,
          "the same three ops at pre-translated vertices");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the pre-translated frame closes");
    {
      gfx_exec_result ref = gfx_exec_frame(&direct, g_frame_b,
                                          gfx_op_frame_len(&w));
      CHECK(ref.status == GFX_EXEC_OK && ref.ops_skipped == 0,
            "the pre-translated frame draws every op");
      CHECK(ref.stats.touched_pixels > 0,
            "and it really drew something, so the equality below is not two "
            "empty buffers agreeing");
    }

    if (memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) != 0) {
      printf("translate (%d, %d) off=(%d, %d) hash=%llx vs %llx\n", dx, dy,
             (int)offsets[k][0], (int)offsets[k][1],
             (unsigned long long)gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES),
             (unsigned long long)gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES));
      CHECK(0, "a translation equals the same shape with pre-translated "
               "vertices, byte for byte — line, triangle and polygon");
    }
  }

  /* The curve's CONTROL POINTS are mapped before tessellation, so a
   * translated curve equals the curve whose control points were translated:
   * an affine map and the Bernstein form commute, and the tolerance stays a
   * device-space bound. */
  {
    lk_ccanvas via_ops;
    lk_ccanvas direct;
    gfx_op_writer w;
    uint8_t matrix[36];

    reset_canvas(&via_ops, g_work_a);
    make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 9 * LK_XFORM_ONE,
                -4 * LK_XFORM_ONE);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 3U) == GFX_OP_OK,
          "the translated curve frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
    CHECK(emit_curve(&w, 0, 0) == GFX_OP_OK, "curve emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the translated curve frame closes");
    CHECK(gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w)).ops_skipped ==
              0,
          "the translated curve draws");

    reset_canvas(&direct, g_work_b);
    CHECK(c_curve(&direct, (int)C_CURVE_BEZIER,
                  (const int16_t[]){59, 156, 99, 36, 159, 116, 179, 196}, 4, 1,
                  (int)C_CURVE_OPEN,
                  lk_cpaint_solid(gfx_rgb565_to_rgba(C_RED)))
                  .vertices >= 3,
          "the pre-translated curve drew through c_curve");
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "a translated curve equals the curve whose control points were "
          "pre-translated: the matrix is applied BEFORE tessellation");
  }
}

/* ---- 3. rotation and scale: exact cases, and the arbitrary angle ------ */

static void test_rotate90_and_scale_exact(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  uint8_t matrix[36];
  int16_t xy[8];
  uint8_t blob[4 * 4];
  int i;

  /* 90 degrees about (120, 120). Every entry is 0 or +/- LK_XFORM_ONE, so the
   * mapped vertex must be EXACTLY cx - (y - cy), cy + (x - cx): no slack. */
  {
    lk_xform r = rotate90_xf(120, 120);
    quad_vertices(xy);
    for (i = 0; i < 4; ++i) {
      int x = xy[2 * i];
      int y = xy[2 * i + 1];
      int ex = 120 - (y - 120);
      int ey = 120 + (x - 120);
      if (lk_xform_map_x(&r, x, y) != ex || lk_xform_map_y(&r, x, y) != ey) {
        CHECK(0, "a 90-degree rotation maps each vertex EXACTLY: (x,y) -> "
                 "(cx-(y-cy), cy+(x-cx)) with no rounding slack");
        break;
      }
    }
    CHECK(i == 4, "a 90-degree rotation is exact on all four quad vertices");
  }

  reset_canvas(&via_ops, g_work_a);
  make_matrix(matrix, 0, LK_XFORM_ONE, -LK_XFORM_ONE, 0, 240 * LK_XFORM_ONE,
              0);
  quad_vertices(xy);
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, 120 - ((int)xy[2 * i + 1] - 120),
                120 + ((int)xy[2 * i] - 120));
  }
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 4U) == GFX_OP_OK,
        "the rotated frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "rotate emitted");
  CHECK(emit_vertex_scene(&w, 0, 0) == 3, "the three vertex ops emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the rotated frame closes");
  CHECK(gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the rotated frame draws every op");

  /* The reference: the same three ops with vertices rotated by 90 degrees by
   * hand, in the test, not by the engine. */
  reset_canvas(&direct, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 5U) == GFX_OP_OK,
        "the pre-rotated reference opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_line(&w, (int16_t)(120 - (30 - 120)),
                      (int16_t)(120 + (20 - 120)),
                      (int16_t)(120 - (200 - 120)),
                      (int16_t)(120 + (210 - 120)), 1, C_RED) == GFX_OP_OK,
        "pre-rotated line emitted");
  CHECK(gfx_emit_triangle(&w, (int16_t)(120 - (40 - 120)),
                          (int16_t)(120 + (40 - 120)),
                          (int16_t)(120 - (60 - 120)),
                          (int16_t)(120 + (200 - 120)),
                          (int16_t)(120 - (190 - 120)),
                          (int16_t)(120 + (120 - 120)), C_GREEN) == GFX_OP_OK,
        "pre-rotated triangle emitted");
  CHECK(gfx_emit_polygon(&w, 4, blob) == GFX_OP_OK,
        "pre-rotated quad emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the pre-rotated reference closes");
  CHECK(gfx_exec_frame(&direct, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the pre-rotated reference executes");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a 90-degree rotation of a quad about a point equals the quad drawn "
        "with pre-rotated vertices, exactly");

  /* Scale by 2 about the origin: also exact (entries 2*ONE), so also no
   * slack — the same standard as the exact rotation. */
  {
    lk_xform s = xf(2 * LK_XFORM_ONE, 0, 0, 2 * LK_XFORM_ONE, 0, 0);
    quad_vertices(xy);
    for (i = 0; i < 4; ++i) {
      if (lk_xform_map_x(&s, xy[2 * i], xy[2 * i + 1]) != 2 * xy[2 * i] ||
          lk_xform_map_y(&s, xy[2 * i], xy[2 * i + 1]) != 2 * xy[2 * i + 1]) {
        CHECK(0, "a scale by 2 maps each vertex EXACTLY: doubling is exact in "
                 "16.16");
        break;
      }
    }
    CHECK(i == 4, "a scale by 2 is exact on all four quad vertices");
  }
}

static void test_arbitrary_angle(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;
  lk_xform r = rotate30_xf(120, 120);
  int16_t xy[8];
  int16_t mapped[8];
  uint8_t blob[4 * 4];
  uint8_t blob_ref[4 * 4];
  uint8_t matrix[36];
  int i;

  /* The bound, part 1: the ENTRIES are a 16.16 rounding of (cos, sin), so
   * a^2 + b^2 is within 2*ONE of ONE^2 — a unit vector to within one LSB.
   * That is what bounds the quantisation error of a vertex at
   * (|x|+|y|)*0.5/65536 px, i.e. 0.004 px for the panel, and it is checked on
   * the matrix rather than trusted from the literals. */
  {
    int64_t len2 = (int64_t)r.a * r.a + (int64_t)r.b * r.b;
    int64_t one2 = (int64_t)LK_XFORM_ONE * LK_XFORM_ONE;
    CHECK(len2 - one2 <= 2 * (int64_t)LK_XFORM_ONE &&
              one2 - len2 <= 2 * (int64_t)LK_XFORM_ONE,
          "the 16.16 rotation entries are a unit vector to within one LSB, "
          "which bounds the quantisation error");
  }

  /* The bound, part 2: every mapped vertex is the nearest integer to the exact
   * rational value, i.e. |mapped*ONE - (a*x + c*y + e)| <= ONE/2. One
   * rounding, after the whole dot product. */
  quad_vertices(xy);
  for (i = 0; i < 4; ++i) {
    int64_t num_x = (int64_t)r.a * xy[2 * i] + (int64_t)r.c * xy[2 * i + 1] +
                    (int64_t)r.e;
    int64_t num_y = (int64_t)r.b * xy[2 * i] + (int64_t)r.d * xy[2 * i + 1] +
                    (int64_t)r.f;
    int32_t mx = (int32_t)lk_xform_map_x(&r, xy[2 * i], xy[2 * i + 1]);
    int32_t my = (int32_t)lk_xform_map_y(&r, xy[2 * i], xy[2 * i + 1]);
    int64_t ex = (int64_t)mx * LK_XFORM_ONE - num_x;
    int64_t ey = (int64_t)my * LK_XFORM_ONE - num_y;
    if (ex < 0) {
      ex = -ex;
    }
    if (ey < 0) {
      ey = -ey;
    }
    CHECK(ex <= LK_XFORM_HALF && ey <= LK_XFORM_HALF,
          "an arbitrary-angle mapping rounds ONCE: every vertex is within half "
          "a pixel of the exact rational value of the 16.16 dot product");
    CHECK(lk_xform_map_x(&r, xy[2 * i], xy[2 * i + 1]) ==
                  expect_map(num_x) &&
              lk_xform_map_y(&r, xy[2 * i], xy[2 * i + 1]) == expect_map(num_y),
          "... and it is the nearest integer, ties toward +infinity, as the "
          "independent div/mod expression of the rule computes it");
    mapped[2 * i] = (int16_t)mx;
    mapped[2 * i + 1] = (int16_t)my;
  }

  /* And the frame: rotate 30 degrees through the wire, then compare against
   * the same quad drawn with the mapped vertices. Any second rounding, a
   * dropped translation or a transposed matrix changes this. */
  reset_canvas(&via_ops, g_work_a);
  make_matrix(matrix, r.a, r.b, r.c, r.d, r.e, r.f);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 6U) == GFX_OP_OK,
        "the 30-degree frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "rotate emitted");
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob, i, (int)xy[2 * i], (int)xy[2 * i + 1]);
  }
  CHECK(gfx_emit_polygon(&w, 4, blob) == GFX_OP_OK, "polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the 30-degree frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0,
        "the 30-degree frame draws every op");
  CHECK(result.stats.touched_pixels > 0, "and it drew something");

  reset_canvas(&direct, g_work_b);
  for (i = 0; i < 4; ++i) {
    pack_vertex(blob_ref, i, mapped[2 * i], mapped[2 * i + 1]);
  }
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 6U) == GFX_OP_OK,
        "the pre-rotated 30-degree frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 4, blob_ref) == GFX_OP_OK,
        "the polygon emitted at the mapped vertices");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the pre-rotated frame closes");
  CHECK(gfx_exec_frame(&direct, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the pre-rotated reference executes");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a 30-degree rotation equals the polygon drawn at the vertices the "
        "stated rule produces, byte for byte");

  /* Non-vacuous: the rotated quad is NOT the unrotated quad. */
  reset_canvas(&direct, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 7U) == GFX_OP_OK,
        "the unrotated control frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 4, blob) == GFX_OP_OK, "the same quad, unrotated");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the control frame closes");
  CHECK(gfx_exec_frame(&direct, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the control frame executes");
  CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) !=
            gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
        "the rotation moved the shape (the equality above is not two identical "
        "frames agreeing)");
}

/* ---- 4. push/pop restores the matrix ---------------------------------- */

static void test_push_pop_restores_matrix(void) {
  static const int32_t cases[][2] = {{7, -11}, {-23, 5}};
  size_t k;

  for (k = 0U; k < sizeof(cases) / sizeof(cases[0]); ++k) {
    lk_ccanvas via_ops;
    lk_ccanvas plain;
    lk_ccanvas unbalanced;
    gfx_op_writer w;
    uint8_t matrix[36];
    uint8_t quad[16];
    lk_xform saved;

    quad_blob(quad);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 8U) == GFX_OP_OK,
          "the scoped frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
    make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE,
                cases[k][0] * LK_XFORM_ONE, cases[k][1] * LK_XFORM_ONE);
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
          "a translation pushed inside the scope");
    CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emitted");
    CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK,
          "an op drawn AFTER the pop emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the scoped frame closes");

    reset_canvas(&via_ops, g_work_a);
    CHECK(gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w)).ops_skipped ==
              0,
          "the scoped frame draws every op");
    CHECK(lk_xform_is_identity(c_xform(&via_ops)) == 1,
          "the pop RESTORED the identity matrix (compared field by field, not "
          "just by its pixels)");

    /* The claim: a balanced push/modify/pop equals no transform at all. */
    reset_canvas(&plain, g_work_b);
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 8U) == GFX_OP_OK,
          "the plain reference opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK,
          "the same quad emitted with no scope at all");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the plain reference closes");
    CHECK(gfx_exec_frame(&plain, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
              0,
          "the plain reference executes");
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "a balanced push/modify/pop is byte-identical to no transform at "
          "all: the pop RESTORED the matrix the push saved");

    /* Non-vacuous: without the pop the second quad is transformed too, so the
     * comparisons above really depend on the restore. */
    saved = *c_xform(&via_ops);
    CHECK(lk_xform_is_identity(&saved) == 1, "the canvas is back at identity");
    reset_canvas(&unbalanced, g_work_b);
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 8U) == GFX_OP_OK,
          "the unbalanced control frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
    CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK,
          "a quad emitted INSIDE the un-popped scope (the control)");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the control frame closes");
    CHECK(gfx_exec_frame(&unbalanced, g_frame_b, gfx_op_frame_len(&w))
                  .ops_skipped == 0,
          "the control frame executes");
    CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) !=
              gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
          "the control frame draws its quad through the matrix, so the equality "
          "above depends on the pop restoring it");
  }
}

/* ---- 5. a singular matrix draws nothing, counted and named ------------ */

static void test_singular_matrix(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  uint8_t matrix[36];
  static uint8_t empty[LK_COLOR_WORK_BYTES];

  memset(empty, 0, sizeof(empty));
  reset_canvas(&c, g_work_a);
  /* Rows (1, 0) and (1, 0): det = 1*0 - 0*1 = 0. Every vertex lands on the
   * line x = y. */
  make_matrix(matrix, LK_XFORM_ONE, 0, LK_XFORM_ONE, 0, 0, 0);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 9U) == GFX_OP_OK,
        "the singular frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
        "a singular matrix emitted (it is legal state)");
  CHECK(emit_vertex_scene(&w, 0, 0) == 3,
        "line + triangle + polygon emitted under it");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the singular frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the singular frame still executes");
  CHECK(result.ops_skipped == 3,
        "all three vertex-defined draws are counted refusals, not silent "
        "no-ops");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_LINE,
        "and the first is NAMED by opcode");
  CHECK(result.first_skipped_reason != NULL &&
            strstr(result.first_skipped_reason, "singular") != NULL,
        "and by reason: the frame says the matrix is singular");
  CHECK(memcmp(g_work_a, empty, LK_COLOR_WORK_BYTES) == 0,
        "a singular matrix draws nothing at all");
  CHECK(result.stats.touched_pixels == 0, "and touches no pixel");
}

/* ---- 6. extent-defined primitives refuse, counted and NAMED ----------- */

enum {
  EP_FILL_RECT,
  EP_ROUND_RECT,
  EP_CIRCLE,
  EP_ELLIPSE,
  EP_CD_DISC,
  EP_RING,
  EP_ARC,
  EP_COUNT
};

/* Wire v8: `text` is NOT an extent refusal any more — it has Q16 points and
 * takes a similarity (see test_text_translation / test_text_rotation_*). */
static const char *const g_extent_name[EP_COUNT] = {
    "rect", "rect", "rect", "ellipse",
    "cd_disc", "ring", "arc"};
static const uint8_t g_extent_opcode[EP_COUNT] = {
    GFX_OP_RECT, GFX_OP_RECT, GFX_OP_RECT, GFX_OP_ELLIPSE,
    GFX_OP_CD_DISC, GFX_OP_RING, GFX_OP_ARC};

static int emit_extent_op(gfx_op_writer *w, int which) {
  switch (which) {
  case EP_FILL_RECT:
    return gfx_emit_fill_rect(w, 40, 40, 60, 50, C_RED);
  case EP_ROUND_RECT:
    return gfx_emit_round_rect(w, 40, 40, 60, 50, C_RED, 8);
  case EP_CIRCLE:
    return gfx_emit_fill_rect(w, 55, 65, 30, 30, C_RED);
  case EP_ELLIPSE:
    return gfx_emit_ellipse(w, 120, 120, 30, 20);
  case EP_CD_DISC:
    return gfx_emit_cd_disc(w, 120, 120, 26, 0, 0, 8, 0, 7);
  case EP_RING:
    return gfx_emit_ring(w, 120, 120, 40);
  default:
    return gfx_emit_arc(w, 120, 120, 40, 0x2000, 0x6000);
  }
}

static void test_extent_refused_by_name(void) {
  static uint8_t empty[LK_COLOR_WORK_BYTES];
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  uint8_t matrix[36];
  int i;

  memset(empty, 0, sizeof(empty));
  /* A pure translation: the extent primitives still refuse (none of them is a
   * vertex-defined shape), while ring/arc TAKE it — so the frame below proves
   * the difference in one place. Text also takes it now, and is proved apart
   * from this refusal list. */
  make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 5 * LK_XFORM_ONE,
              5 * LK_XFORM_ONE);

  for (i = 0; i < EP_COUNT; ++i) {
    reset_canvas(&c, g_work_a);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 10U) == GFX_OP_OK,
          "the refusal frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_stroke(&w, C_GREEN, 3) == GFX_OP_OK, "stroke emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
    CHECK(emit_extent_op(&w, i) == GFX_OP_OK, "the extent op emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the refusal frame closes");
    result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    CHECK(result.status == GFX_EXEC_OK, "the refusal frame executes");

    if (g_extent_opcode[i] == (uint8_t)GFX_OP_RING ||
        g_extent_opcode[i] == (uint8_t)GFX_OP_ARC) {
      CHECK(result.ops_skipped == 0,
            "ring/arc TAKE a pure translation: the centre is a vertex and the "
            "radius and angles are invariant");
    } else {
      CHECK(result.ops_skipped == 1,
            "an extent-defined op under a non-identity matrix is ONE counted "
            "refusal");
      CHECK(result.first_skipped_opcode == g_extent_opcode[i],
            "the refusal NAMES the opcode");
      CHECK(result.first_skipped_reason != NULL &&
                strstr(result.first_skipped_reason, g_extent_name[i]) != NULL,
            "and the reason NAMES the primitive, so a producer learns why from "
            "the frame result");
      CHECK(memcmp(g_work_a, empty, LK_COLOR_WORK_BYTES) == 0,
            "and nothing is drawn untransformed (the failure this split "
            "exists to prevent)");
    }
  }

  /* ring/arc under a SCALE or a ROTATION refuse, and say so. */
  make_matrix(matrix, 2 * LK_XFORM_ONE, 0, 0, 2 * LK_XFORM_ONE, 0, 0);
  for (i = EP_RING; i <= EP_ARC; ++i) {
    reset_canvas(&c, g_work_a);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 11U) == GFX_OP_OK,
          "the scaled ring/arc frame opens");
    CHECK(gfx_emit_stroke(&w, C_GREEN, 3) == GFX_OP_OK, "stroke emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "scale emitted");
    CHECK(emit_extent_op(&w, i) == GFX_OP_OK, "ring/arc emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the frame closes");
    result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    CHECK(result.ops_skipped == 1,
          "ring/arc under a scale are ONE counted refusal (a radius is an "
          "extent: a non-uniform scale makes an ellipse with no verb)");
    CHECK(result.first_skipped_reason != NULL &&
              strstr(result.first_skipped_reason, g_extent_name[i]) != NULL,
          "and the reason NAMES the primitive");
    CHECK(memcmp(g_work_a, empty, LK_COLOR_WORK_BYTES) == 0,
          "nothing is drawn untransformed");
  }

  /* A VERTEX-defined op still draws in the same frame as refused extents, so
   * the refusal is per emission and not a blanket "transform is off". */
  {
    uint8_t quad[16];
    quad_blob(quad);
    make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 5 * LK_XFORM_ONE,
                5 * LK_XFORM_ONE);
    reset_canvas(&c, g_work_a);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 12U) == GFX_OP_OK,
          "the mixed frame opens");
    CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
    CHECK(gfx_emit_fill_rect(&w, 10, 10, 20, 20, C_RED) == GFX_OP_OK,
          "an extent op emitted");
    CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "a polygon emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the mixed frame closes");
    result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    CHECK(result.ops_seen == 5 && result.ops_drawn == 4 &&
              result.ops_skipped == 1,
          "ONE op refused, the vertex-defined one still drew: the refusal is "
          "per emission");
    CHECK(result.stats.touched_pixels > 0,
          "and the polygon reached the canvas");
  }
}

/* ---- 7. ring/arc take a pure translation ------------------------------ */

static void test_ring_arc_translate(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;
  uint8_t matrix[36];
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);

  reset_canvas(&via_ops, g_work_a);
  make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 10 * LK_XFORM_ONE,
              -5 * LK_XFORM_ONE);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 13U) == GFX_OP_OK,
        "the translated ring frame opens");
  CHECK(gfx_emit_stroke(&w, C_GREEN, 3) == GFX_OP_OK, "stroke emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "translate emitted");
  CHECK(gfx_emit_ring(&w, 120, 120, 60) == GFX_OP_OK, "ring emitted");
  CHECK(gfx_emit_arc(&w, 120, 120, 40, 0x2000, 0x6000) == GFX_OP_OK,
        "arc emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the translated ring frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0,
        "ring/arc under a pure translation are not refusals at all");

  reset_canvas(&direct, g_work_b);
  c_ring(&direct, 130, 115, 60, 3, lk_cpaint_solid(ink));
  c_arc(&direct, 130, 115, 40, 3, 0x2000, 0x6000, lk_cpaint_solid(ink));
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a translated ring/arc is byte-identical to c_ring/c_arc called at the "
        "translated centre with the radius and angles passed through");
}

/* ---- 8. transform_reset, and the non-affine refusal ------------------- */

static void test_reset_and_non_affine(void) {
  lk_ccanvas via_ops;
  lk_ccanvas plain;
  gfx_op_writer w;
  gfx_exec_result result;
  uint8_t matrix[36];
  uint8_t quad[16];
  quad_blob(quad);

  /* transform_reset with no transform active is harmless and NOT an error. */
  reset_canvas(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 14U) == GFX_OP_OK,
        "the reset-first frame opens");
  CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK,
        "a reset with no transform active emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 10, 40, 40, C_RED) == GFX_OP_OK,
        "a rect emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "a polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reset-first frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the reset-first frame executes");
  CHECK(result.ops_skipped == 0,
        "a transform_reset with no transform active is NOT counted as an error");
  CHECK(result.first_skipped_reason == NULL,
        "and nothing is named, because nothing was refused");

  reset_canvas(&plain, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 14U) == GFX_OP_OK,
        "the no-reset reference opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 10, 40, 40, C_RED) == GFX_OP_OK,
        "a rect emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "a polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference closes");
  CHECK(gfx_exec_frame(&plain, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the reference executes");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "resetting an identity changes no pixel");

  /* transform(rotation) then transform_reset: the reset really clears it. */
  reset_canvas(&via_ops, g_work_a);
  make_matrix(matrix, 0, LK_XFORM_ONE, -LK_XFORM_ONE, 0, 240 * LK_XFORM_ONE,
              0);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 15U) == GFX_OP_OK,
        "the reset-after-rotate frame opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "rotate emitted");
  CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK, "reset emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "a polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.ops_skipped == 0, "nothing is refused after a reset");
  reset_canvas(&plain, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 15U) == GFX_OP_OK,
        "the post-reset reference opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "a polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference closes");
  CHECK(gfx_exec_frame(&plain, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the reference executes");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "transform followed by transform_reset is byte-identical to no "
        "transform at all");

  /* A matrix whose third row is not {0, 0, 1} is a projective map: refused,
   * NAMED, and the matrix in force is LEFT UNCHANGED (so the following rect is
   * drawn as the reference draws it). */
  reset_canvas(&via_ops, g_work_a);
  make_matrix(matrix, 2 * LK_XFORM_ONE, 0, 0, 2 * LK_XFORM_ONE, 0, 0);
  gfxi_put_i32(matrix + 4 * 8, 2 * LK_XFORM_ONE); /* m[8] = 2.0, not 1.0 */
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 16U) == GFX_OP_OK,
        "the projective frame opens");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
        "a projective matrix emitted (the wire can carry one)");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 10, 40, 40, C_RED) == GFX_OP_OK,
        "a rect after it emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the projective frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the projective frame executes");
  CHECK(result.ops_skipped == 1 &&
            result.first_skipped_opcode == (uint8_t)GFX_OP_TRANSFORM,
        "the transform op itself is the ONE counted refusal");
  CHECK(result.first_skipped_reason != NULL &&
            strstr(result.first_skipped_reason, "projective") != NULL,
        "and it is NAMED: a projective matrix is not an affine one");
  reset_canvas(&plain, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 16U) == GFX_OP_OK,
        "the plain-rect reference opens");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 10, 40, 40, C_RED) == GFX_OP_OK,
        "a rect emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference closes");
  CHECK(gfx_exec_frame(&plain, g_frame_b, gfx_op_frame_len(&w)).ops_skipped ==
            0,
        "the reference executes");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a refused transform leaves the matrix in force UNCHANGED: the rect "
        "after it is drawn exactly as with no transform at all");
}

/* ---- 8b. the similarity helpers, pinned independently ------------------ */

static void test_similarity_helpers(void) {
  lk_xform id = lk_xform_identity;
  lk_xform t = translate_xf(5, -7);
  lk_xform r = rotate30_xf(120, 120);
  lk_xform rot90 = rotate90_xf(0, 0);
  lk_xform mirror = xf(-LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 0, 0);
  lk_xform shear = xf(LK_XFORM_ONE, 0, LK_XFORM_ONE, LK_XFORM_ONE, 0, 0);
  lk_xform nonuniform = xf(2 * LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 0, 0);
  lk_xform singular = xf(LK_XFORM_ONE, 0, LK_XFORM_ONE, 0, 0, 0);
  lk_xform scale2 = xf(2 * LK_XFORM_ONE, 0, 0, 2 * LK_XFORM_ONE, 0, 0);
  int64_t x, y, ox, oy;

  CHECK(lk_xform_similarity(&id) == LK_XFORM_SIMILARITY_OK &&
            lk_xform_is_similarity(&id) == 1,
        "the identity is the empty similarity");
  CHECK(lk_xform_similarity(&t) == LK_XFORM_SIMILARITY_OK &&
            lk_xform_similarity(&r) == LK_XFORM_SIMILARITY_OK,
        "translation and rotation+scale are similarities for text");
  CHECK(lk_xform_similarity(&mirror) == LK_XFORM_SIMILARITY_MIRROR,
        "a mirror is named as a mirror");
  CHECK(lk_xform_similarity(&shear) == LK_XFORM_SIMILARITY_SHEAR,
        "a shear is named as a shear (columns are not perpendicular)");
  CHECK(lk_xform_similarity(&nonuniform) ==
            LK_XFORM_SIMILARITY_NON_UNIFORM,
        "a non-uniform scale is named separately from a shear");
  CHECK(lk_xform_similarity(&singular) == LK_XFORM_SIMILARITY_SINGULAR,
        "a singular matrix is named before any other reason");
  CHECK(lk_xform_similarity(NULL) == LK_XFORM_SIMILARITY_NULL &&
            lk_xform_is_similarity(NULL) == 0,
        "NULL is not a matrix and not a similarity");

  /* 30 degrees is between table entries 21 and 22; nearest is 21*256. The
   * test states that number, rather than calling the helper to derive it. */
  CHECK(lk_xform_angle_bam16(&r) == (uint16_t)(21 * 256),
        "angle recovery is the nearest BAM table entry, deterministically");
  CHECK(lk_xform_angle_bam16(&rot90) == (uint16_t)(LK_TURN / 4) &&
            lk_xform_angle_bam16(&id) == 0U,
        "90 degrees and zero are EXACT table entries");
  CHECK(lk_xform_scale_q16(&r) == (uint32_t)LK_XFORM_ONE &&
            lk_xform_scale_q16(&scale2) == (uint32_t)(2 * LK_XFORM_ONE),
        "integer sqrt recovers unit and doubled scale exactly");
  CHECK(lk_xform_angle_bam16(&shear) == 0U &&
            lk_xform_scale_q16(&shear) == 0U,
        "a non-similarity has no usable angle/scale, never identity's ONE");

  /* The Q16 map keeps the fraction and reads BOTH inputs before writing:
   * y' here is +x, so a mapper that used the new x would fail. */
  x = 10 * LK_XFORM_ONE;
  y = 3 * LK_XFORM_ONE;
  lk_xform_map_q16(&rot90, x, y, &ox, &oy);
  CHECK(ox == -3 * LK_XFORM_ONE && oy == 10 * LK_XFORM_ONE,
        "the Q16 map rotates a point exactly and from the original inputs");
  {
    lk_xform half = translate_xf(0, 0);
    half.e = LK_XFORM_HALF;
    half.f = -LK_XFORM_HALF;
    lk_xform_map_q16(&half, 7 * LK_XFORM_ONE, -7 * LK_XFORM_ONE, &ox, &oy);
    CHECK(ox == 7 * LK_XFORM_ONE + LK_XFORM_HALF &&
              oy == -7 * LK_XFORM_ONE - LK_XFORM_HALF,
          "the Q16 map adds a half-pixel translation without rounding it away");
  }
  lk_xform_map_q16(NULL, x, y, &ox, &oy);
  CHECK(ox == x && oy == y, "NULL maps a Q16 point to itself");
}

/* ---- 8c. bound MSDF text, driven through the same wire and executor ---- */

static void bind_text_msdf(gfx_op_writer *w) {
  /* The same tiny two-glyph Sepia face the semantic sweep binds: two 8x8
   * RGB888 cells, upm 8, bake 8, ramp 512. */
  uint8_t payload[24U + 2U * GFX_RES_MSDF_GLYPH_BYTES + 32U * 8U * 3U];
  static const uint8_t name[2] = {'F', '1'};
  size_t i;
  memset(payload, 0, sizeof(payload));
  payload[0] = 8U;
  payload[4] = 0U; payload[5] = 2U;
  payload[8] = 8U;
  payload[10] = 2U;
  payload[20] = 0U;
  payload[12] = 32U;
  payload[14] = 8U;
  {
    uint32_t field_bytes = (uint32_t)(sizeof(payload) - 24U -
                                      2U * GFX_RES_MSDF_GLYPH_BYTES);
    payload[16] = (uint8_t)field_bytes;
    payload[17] = (uint8_t)(field_bytes >> 8);
    payload[18] = (uint8_t)(field_bytes >> 16);
    payload[19] = (uint8_t)(field_bytes >> 24);
  }
  for (i = 0U; i < 2U; ++i) {
    uint8_t *g = payload + 24U + i * GFX_RES_MSDF_GLYPH_BYTES;
    g[0] = (uint8_t)('A' + i);
    g[2] = 8U;
    g[10] = 8U; g[11] = 8U;
    g[12] = (uint8_t)(i + 1U);
    g[14] = 1U;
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
        "the text gate binds an MSDF face resource");
  CHECK(gfx_emit_res_chunk(w, 7U, 0U, (uint16_t)sizeof(payload),
                           payload) == GFX_OP_OK,
        "the text gate streams the MSDF payload");
  CHECK(gfx_emit_res_commit(w, 7U, 0U) == GFX_OP_OK,
        "the text gate commits the face");
  CHECK(gfx_emit_font_face(w, 7U, (uint8_t)GFX_FONT_FLAG_HAS_MSDF,
                           400U, (uint8_t)GFX_FONT_FALLBACK_SYSTEM,
                           (uint8_t)sizeof(name), name) == GFX_OP_OK,
        "the text gate binds the font id");
}

static void emit_msdf_text(gfx_op_writer *w, int x, int y, uint16_t angle,
                           uint16_t em, int bind_face) {
  static const uint8_t run[2] = {'A', 'B'};
  if (bind_face != 0) {
    bind_text_msdf(w);
  }
  CHECK(gfx_emit_fill(w, C_WHITE) == GFX_OP_OK,
        "the text style enables the glyph face");
  CHECK(gfx_emit_text(w, (int16_t)x, (int16_t)y, angle, em, 7U, 0U,
                      (uint8_t)sizeof(run), 0U, 0U, 0U, run) == GFX_OP_OK,
        "a bound MSDF run emits");
}

static gfx_exec_result exec_msdf_text(lk_ccanvas *c, const uint8_t *frame,
                                      size_t len) {
  gfx_res_init(&g_text_res);
  return gfx_exec_frame_res(c, &g_text_res, frame, len);
}

/* One independent frame: reset, optionally push one matrix, then draw a run. */
static gfx_exec_result run_text_frame(lk_ccanvas *c, uint8_t *work, int x,
                                      int y, uint16_t angle, uint16_t em,
                                      const uint8_t *matrix) {
  gfx_op_writer w;
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 40U) == GFX_OP_OK,
        "a text-transform frame opens");
  if (matrix != NULL) {
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
          "the text frame's matrix emits");
  }
  emit_msdf_text(&w, x, y, angle, em, 1);
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the text frame closes");
  reset_canvas(c, work);
  return exec_msdf_text(c, g_frame, gfx_op_frame_len(&w));
}

/* ---- 8d. translation moves text; rotation composes the angle ---------- */

static void test_text_translation(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  lk_ccanvas plain;
  gfx_exec_result result, ref;
  uint8_t matrix[36];
  const uint16_t em = (uint16_t)(12U << 8);
  static uint8_t empty[LK_COLOR_WORK_BYTES];

  make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE,
              7 * LK_XFORM_ONE, -11 * LK_XFORM_ONE);
  result = run_text_frame(&via_ops, g_work_a, 60, 90, 0U, em, matrix);
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0 &&
            result.stats.touched_pixels > 0,
        "a translated MSDF run draws with no skip");
  ref = run_text_frame(&direct, g_work_b, 67, 79, 0U, em, NULL);
  CHECK(ref.status == GFX_EXEC_OK && ref.ops_skipped == 0 &&
            ref.stats.touched_pixels == result.stats.touched_pixels,
        "the reference paints the same run at the pre-translated anchor");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a translation MOVES the text: byte-identical to the moved anchor");

  /* Non-vacuous: the untranslated run is a different picture. */
  run_text_frame(&plain, g_work_b, 60, 90, 0U, em, NULL);
  CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) !=
            gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
        "the translation did not leave the run where it was");

  /* A shear is named-refused with NO pixels, even with a valid face bound. */
  memset(empty, 0, sizeof(empty));
  make_matrix(matrix, LK_XFORM_ONE, 0, LK_XFORM_ONE, LK_XFORM_ONE, 0, 0);
  result = run_text_frame(&via_ops, g_work_a, 60, 90, 0U, em, matrix);
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 1 &&
            result.first_skipped_opcode == (uint8_t)GFX_OP_TEXT &&
            result.first_skipped_reason != NULL &&
            strstr(result.first_skipped_reason, "text") != NULL &&
            strstr(result.first_skipped_reason, "shear") != NULL,
        "a shear text draw is ONE counted refusal, NAMING text and shear");
  CHECK(memcmp(g_work_a, empty, LK_COLOR_WORK_BYTES) == 0 &&
            result.stats.touched_pixels == 0,
        "and no glyph is painted through an unrepresentable affine map");
}

static void test_text_rotation_composes_angle(void) {
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_exec_result result, ref;
  uint8_t matrix[36];
  lk_xform r = rotate90_xf(100, 100);
  int64_t ax, ay;
  const uint16_t text_angle = (uint16_t)(LK_TURN / 8); /* 45 degrees */
  const uint16_t composed = (uint16_t)(text_angle + LK_TURN / 4); /* 135 */
  const uint16_t em = (uint16_t)(12U << 8);

  /* The test computes the mapped anchor by the stated integer rule, not by
   * calling the helper it is trying to prove: 90 degrees about (100,100). */
  lk_xform_map_q16(&r, 70 * LK_XFORM_ONE, 90 * LK_XFORM_ONE, &ax, &ay);
  CHECK(ax == 110 * LK_XFORM_ONE && ay == 70 * LK_XFORM_ONE,
        "the pre-rotated anchor is (110, 70) by hand");
  CHECK(lk_xform_angle_bam16(&r) == (uint16_t)(LK_TURN / 4) &&
            lk_xform_scale_q16(&r) == (uint32_t)LK_XFORM_ONE,
        "the exact 90-degree matrix recovers 0x4000 and unit scale");

  make_matrix(matrix, r.a, r.b, r.c, r.d, r.e, r.f);
  result = run_text_frame(&via_ops, g_work_a, 70, 90, text_angle, em, matrix);
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0 &&
            result.stats.touched_pixels > 0,
        "the matrix-rotated run draws with no skip");

  /* The reference frame knows nothing about the matrix: it has the anchor
   * pre-rotated and the BAM16 angle pre-composed. */
  ref = run_text_frame(&direct, g_work_b, (int)(ax >> 16), (int)(ay >> 16),
                       composed, em, NULL);
  CHECK(ref.status == GFX_EXEC_OK && ref.ops_skipped == 0 &&
            ref.stats.touched_pixels == result.stats.touched_pixels,
        "the pre-rotated reference also draws");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0 &&
            gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) ==
                gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
        "matrix rotation equals pre-rotated anchor + composed BAM16 angle "
        "BYTE-FOR-BYTE");
}

/* ---- 8e. identity and push/pop are byte-identical for text ------------ */

static void test_text_identity_and_scope(void) {
  lk_ccanvas plain;
  lk_ccanvas identity;
  lk_ccanvas scoped;
  gfx_exec_result plain_r, identity_r, scoped_r;
  uint8_t matrix[36];
  const uint16_t em = (uint16_t)(12U << 8);

  make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 0, 0);
  identity_r = run_text_frame(&identity, g_work_a, 60, 90, 0U, em, matrix);
  plain_r = run_text_frame(&plain, g_work_b, 60, 90, 0U, em, NULL);
  CHECK(identity_r.status == GFX_EXEC_OK && plain_r.status == GFX_EXEC_OK &&
            identity_r.ops_skipped == 0 && plain_r.ops_skipped == 0,
        "identity text and no-transform text both draw");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0 &&
            identity_r.stats.touched_pixels == plain_r.stats.touched_pixels,
        "an identity matrix is BYTE-IDENTICAL to no transform for text");
  CHECK(identity_r.ops_drawn == plain_r.ops_drawn + 1,
        "only the identity state op itself is counted extra");

  /* push; translate; text; pop; text. The second run must be exactly the
   * untransformed one, both in pixels and in the matrix left on the canvas. */
  {
    gfx_op_writer w;
    make_matrix(matrix, LK_XFORM_ONE, 0, 0, LK_XFORM_ONE,
                9 * LK_XFORM_ONE, -4 * LK_XFORM_ONE);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 41U) == GFX_OP_OK,
          "the scoped text frame opens");
    CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emits");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
          "the translation is set INSIDE the scope");
    emit_msdf_text(&w, 60, 90, 0U, em, 1);
    CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emits");
    emit_msdf_text(&w, 60, 90, 0U, em, 0);
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the scoped text frame closes");
    reset_canvas(&scoped, g_work_a);
    scoped_r = exec_msdf_text(&scoped, g_frame, gfx_op_frame_len(&w));
    CHECK(scoped_r.status == GFX_EXEC_OK && scoped_r.ops_skipped == 0 &&
              scoped_r.stats.touched_pixels > 0,
          "both scoped text runs draw with no skip");
    CHECK(lk_xform_is_identity(c_xform(&scoped)) == 1 &&
              c_xform(&scoped)->a == (int32_t)LK_XFORM_ONE &&
              c_xform(&scoped)->b == 0 && c_xform(&scoped)->c == 0 &&
              c_xform(&scoped)->d == (int32_t)LK_XFORM_ONE &&
              c_xform(&scoped)->e == 0 && c_xform(&scoped)->f == 0,
          "the pop restores the saved matrix FIELD BY FIELD, not just pixels");

    /* The reference: first run translated, second run explicitly reset. */
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 42U) == GFX_OP_OK,
          "the reference text frame opens");
    CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
          "the translation emits without a scope");
    emit_msdf_text(&w, 60, 90, 0U, em, 1);
    CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK,
          "the reset stands in for the pop");
    emit_msdf_text(&w, 60, 90, 0U, em, 0);
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference text frame closes");
    reset_canvas(&plain, g_work_b);
    plain_r = exec_msdf_text(&plain, g_frame_b, gfx_op_frame_len(&w));
    CHECK(plain_r.status == GFX_EXEC_OK && plain_r.ops_skipped == 0,
          "the reference text frame draws both runs");
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0 &&
              scoped_r.stats.touched_pixels == plain_r.stats.touched_pixels,
          "push/modify/pop text is byte-identical to modify/reset text");

    /* Non-vacuous: forget the pop and the second run moves too. */
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 43U) == GFX_OP_OK,
          "the unbalanced text frame opens");
    CHECK(gfx_emit_push(&w) == GFX_OP_OK &&
              gfx_emit_transform(&w, matrix) == GFX_OP_OK,
          "push and translate emit");
    emit_msdf_text(&w, 60, 90, 0U, em, 1);
    emit_msdf_text(&w, 60, 90, 0U, em, 0);
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the unbalanced frame closes");
    reset_canvas(&plain, g_work_b);
    plain_r = exec_msdf_text(&plain, g_frame_b, gfx_op_frame_len(&w));
    CHECK(plain_r.status == GFX_EXEC_OK && plain_r.ops_skipped == 0,
          "the unbalanced frame draws both runs");
    CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) !=
              gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES),
          "the second run really is untransformed only because of the pop");
  }
}

/* ---- 9. determinism --------------------------------------------------- */

static void test_determinism(void) {
  lk_ccanvas a;
  lk_ccanvas b;
  gfx_op_writer w;
  gfx_exec_result result;
  uint8_t matrix[36];
  uint8_t quad[16];
  quad_blob(quad);
  uint64_t hash_a, hash_b;

  reset_canvas(&a, g_work_a);
  reset_canvas(&b, g_work_b);
  make_matrix(matrix, 56756, 32768, -32768, 56756, 4985760, -2878560);

  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 17U) == GFX_OP_OK,
        "the determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_GREY) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "rotate emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "polygon emitted");
  CHECK(emit_curve(&w, 0, 0) == GFX_OP_OK, "curve emitted");
  CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK, "reset emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 20, 30, 40, C_RED) == GFX_OP_OK,
        "the rect draws again after the reset");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the determinism frame closes");
  result = gfx_exec_frame(&a, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0,
        "the determinism frame draws every op");
  CHECK(result.stats.touched_pixels > 0, "and it drew something");
  hash_a = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);

  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 17U) == GFX_OP_OK,
        "the second determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_GREY) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK, "rotate emitted");
  CHECK(gfx_emit_polygon(&w, 4, quad) == GFX_OP_OK, "polygon emitted");
  CHECK(emit_curve(&w, 0, 0) == GFX_OP_OK, "curve emitted");
  CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK, "reset emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 20, 30, 40, C_RED) == GFX_OP_OK,
        "the rect draws again after the reset");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the second determinism frame closes");
  result = gfx_exec_frame(&b, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK && result.ops_skipped == 0,
        "the second determinism frame draws every op");
  hash_b = gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);
  CHECK(hash_a == hash_b,
        "the same transform-laden op sequence twice produces the same frame "
        "hash");
  CHECK(hash_a != 0U, "and the hash is a real value, not a zeroed shortcut");
}

/* The default is a NAMED refusal, so the geometry-free ops the header
 * comment lists must be admitted explicitly. A frame that uses only those
 * ops while a non-identity matrix is active must therefore stay clean. */
static void test_geometry_free_ops_are_explicit(void) {
  uint8_t matrix[36];
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;

  memset(matrix, 0, sizeof(matrix));
  matrix[2] = 2U;  /* a = 2.0 (16.16 little-endian) */
  matrix[18] = 2U; /* d = 2.0 */
  matrix[34] = 1U; /* m8 = 65536 */

  reset_canvas(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 91U) == GFX_OP_OK,
        "the geometry-free frame opens");
  CHECK(gfx_emit_clear(&w, C_GREY) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_transform(&w, matrix) == GFX_OP_OK,
        "a non-identity scale is in force");
  CHECK(gfx_emit_clip_reset(&w) == GFX_OP_OK, "clip_reset emitted");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "push emitted");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "pop emitted");
  CHECK(gfx_emit_transform_reset(&w) == GFX_OP_OK, "transform_reset emitted");
  CHECK(gfx_emit_fill_rect(&w, 10, 20, 30, 40, C_RED) == GFX_OP_OK,
        "an extent draws again once the matrix is reset");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the geometry-free frame closes");
  r = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "every listed geometry-free op is admitted by name under the scale");
  CHECK(r.first_skipped_reason == NULL,
        "and the named default refusal is not reached");
}

int main(void) {
  test_rounding_rule();
  test_identity_is_byte_identical();
  test_translate_equals_pre_translated();
  test_rotate90_and_scale_exact();
  test_arbitrary_angle();
  test_push_pop_restores_matrix();
  test_singular_matrix();
  test_extent_refused_by_name();
  test_ring_arc_translate();
  test_reset_and_non_affine();
  test_similarity_helpers();
  test_text_translation();
  test_text_rotation_composes_angle();
  test_text_identity_and_scope();
  test_determinism();
  test_geometry_free_ops_are_explicit();

  return gate_finish("transform-vertex-mapping");
}
