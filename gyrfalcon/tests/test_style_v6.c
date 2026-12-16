/* test_style_v6.c — gate `style-v6-authority`.
 *
 * Wire v6 puts every ink, enable bit, weight, cap, join and blend in ONE
 * 18-byte style row (0x0C). This gate proves the whole record is written
 * atomically, refused by name on a reserved value, scoped by push/pop, and
 * consumed by fill, stroke, text and coverage paths — with no split alpha or
 * per-stroke blend authority left in the wire.
 */
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

/* Direct generated emitters only: the v5 compatibility macros in gate.h are
 * not part of this claim. */
#undef gfx_emit_fill
#undef gfx_emit_no_fill
#undef gfx_emit_stroke
#undef gfx_emit_no_stroke
#undef gfx_emit_blend_mode
#undef gfx_emit_pen_alpha
#undef gfx_emit_pen_rgb888
#undef gfx_emit_stroke_style
#undef gfx_emit_fill_rect
#undef gfx_emit_circle
#undef gfx_emit_line
#undef gfx_emit_rect_outline
#undef gfx_emit_point
#undef gfx_emit_coverage_blit
#undef gfx_emit_text_run

#define CAP 8192U
static uint8_t frame[CAP];
static uint8_t work[LK_COLOR_WORK_BYTES];
static uint8_t work_ref[LK_COLOR_WORK_BYTES];

static void fresh(lk_ccanvas *c) {
  memset(work, 0, sizeof(work));
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
}

/* Build a frame through a writer passed in by the caller. */
static size_t close(gfx_op_writer *w) {
  CHECK(gfx_op_end(w) == GFX_OP_OK, "the frame closes");
  return gfx_op_frame_len(w);
}

static int style_row(gfx_op_writer *w, uint8_t mask, uint8_t fr, uint8_t fg,
                     uint8_t fb, uint8_t fa, uint8_t sr, uint8_t sg,
                     uint8_t sb, uint8_t sa, uint8_t tr, uint8_t tg,
                     uint8_t tb, uint8_t ta, uint8_t sw, uint8_t tsw,
                     uint8_t cap, uint8_t join, uint8_t blend) {
  return gfx_emit_style(w, mask, fr, fg, fb, fa, sr, sg, sb, sa, tr, tg, tb,
                        ta, sw, tsw, cap, join, blend);
}

static int default_style(gfx_op_writer *w) {
  return style_row(w, 0x01U, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255,
                   0, 0, (uint8_t)LK_CAP_BUTT, (uint8_t)LK_JOIN_MITER,
                   (uint8_t)LK_BLEND_SRC_OVER);
}

static void test_defaults_and_fill(void) {
  lk_ccanvas c;
  lk_ccanvas ref;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_rgba ink;

  fresh(&c);
  CHECK(c_pen_mask(&c) == 0x01U, "c_init default mask is FILL ON only");
  ink = c_pen_fill_rgba(&c);
  CHECK(ink.r == 0 && ink.g == 0 && ink.b == 0 && ink.a == 255,
        "the default fill ink is black at full alpha");
  CHECK(c_pen_stroke_enabled(&c) == 0 && c_pen_stroke_weight(&c) == 0,
        "stroke is off at weight 0");
  CHECK(c.blend == LK_BLEND_SRC_OVER, "one default blend is SRC_OVER");

  CHECK(gfx_op_begin(&w, frame, CAP, 1U) == GFX_OP_OK, "frame opens");
  CHECK(default_style(&w) == GFX_OP_OK &&
            gfx_emit_rect(&w, 10, 10, 40, 30, 0U) == GFX_OP_OK,
        "the default style and a geometry-only rect are emitted");
  r = gfx_exec_frame(&c, frame, close(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_drawn == 2 && r.ops_skipped == 0,
        "the default style and rect are both named-accepted");

  memset(work_ref, 0, sizeof(work_ref));
  c_init(&ref, work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
  {
    lk_shape_style st;
    st.fill = lk_cpaint_solid(c_pen_fill_rgba(&c));
    st.stroke = lk_cpaint_solid(c_pen_stroke_rgba(&c));
    st.fill_on = 1; st.stroke_on = 0; st.weight = 0;
    st.cap = LK_CAP_BUTT; st.join = LK_JOIN_MITER;
    c_shape_rect(&ref, 10, 10, 40, 30, 0, st);
  }
  CHECK(memcmp(work, work_ref, sizeof(work)) == 0,
        "the fill-only initial pixel is byte-identical to the native shape verb");
}

/* A small helper is used instead of exec_style to keep the canvas explicit. */
static gfx_exec_result run_frame(lk_ccanvas *c, gfx_op_writer *w) {
  size_t len = close(w);
  return gfx_exec_frame(c, frame, len);
}

static void test_named_refusals(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  static const uint8_t blends[] = {LK_BLEND_SRC, LK_BLEND_SRC_IN, 255U};

  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 2U) == GFX_OP_OK, "frame opens");
  CHECK(style_row(&w, 0x09U, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
                  1, 1, 0, 0, 1) == GFX_OP_OK,
        "a reserved mask bit can be encoded");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_STYLE &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "reserved bit") != NULL,
        "a reserved style bit is a named refusal, never a partial write");
  CHECK(c_pen_fill_rgba(&c).r == 0, "the refused style wrote no ink");

  {
    size_t i;
    for (i = 0U; i < sizeof(blends); ++i) {
      fresh(&c);
      CHECK(gfx_op_begin(&w, frame, CAP, (uint8_t)(3U + i)) == GFX_OP_OK,
            "frame opens");
      CHECK(style_row(&w, 0x01U, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255,
                      0, 0, 0, 0, blends[i]) == GFX_OP_OK,
            "the blend byte is encodable");
      r = run_frame(&c, &w);
      CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
                r.first_skipped_opcode == (uint8_t)GFX_OP_STYLE,
            "SRC, SRC_IN and unknown blends are named refusals");
      CHECK(c.blend == LK_BLEND_SRC_OVER, "a refused blend leaves the canvas alone");
    }
  }
}

static void test_whole_record_and_scope(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_rgba ink;

  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 8U) == GFX_OP_OK, "frame opens");
  CHECK(style_row(&w, 0x07U, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110,
                  120, 3, 2, (uint8_t)LK_CAP_SQUARE,
                  (uint8_t)LK_JOIN_BEVEL, (uint8_t)LK_BLEND_LIGHTER) == GFX_OP_OK,
        "a full style record is emitted");
  CHECK(gfx_emit_push(&w) == GFX_OP_OK, "scope opens");
  CHECK(style_row(&w, 0x01U, 1, 1, 1, 255, 0, 0, 0, 255, 0, 0, 0, 255,
                  0, 0, 0, 0, 1) == GFX_OP_OK, "inner style emitted");
  CHECK(gfx_emit_pop(&w) == GFX_OP_OK, "scope closes");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 4,
        "style, push and pop execute");

  CHECK(c_pen_mask(&c) == 0x07U, "pop restored the whole mask");
  CHECK(c_pen_text_stroke_enabled(&c) == 1 &&
            c_pen_text_stroke_weight(&c) == 2,
        "pop restored the text-stroke bit and weight");
  CHECK(c_pen_stroke_weight(&c) == 3 && c_pen_stroke_cap(&c) == LK_CAP_SQUARE &&
            c_pen_stroke_join(&c) == LK_JOIN_BEVEL,
        "pop restored the stroke geometry");
  CHECK(c.blend == LK_BLEND_LIGHTER, "pop restored the one blend");
  ink = c_pen_fill_rgba(&c);
  CHECK(ink.r == 10 && ink.g == 20 && ink.b == 30 && ink.a == 40,
        "pop restored the exact fill RGBA");
  ink = c_pen_stroke_rgba(&c);
  CHECK(ink.r == 50 && ink.g == 60 && ink.b == 70 && ink.a == 80,
        "pop restored the exact stroke RGBA");
  ink = c_pen_text_rgba(&c);
  CHECK(ink.r == 90 && ink.g == 100 && ink.b == 110 && ink.a == 120,
        "pop restored the exact text RGBA");
}

static void test_text_and_coverage(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  static const uint8_t cov[16] = {255, 0, 128, 255, 0, 255, 64, 255,
                                  255, 128, 0, 255, 64, 255, 255, 0};

  /* Text: mask bit 2 independently enables the band. A run with no bound
   * MSDF face is a counted, named skip, exactly as KDP §4 asks for a missing
   * resource; the semantic sweep binds a face and pins the pixels. */
  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 12U) == GFX_OP_OK, "frame opens");
  CHECK(style_row(&w, 0x05U, 200, 10, 20, 255, 0, 0, 0, 255, 250, 5, 6, 255,
                  0, 1, 0, 0, 1) == GFX_OP_OK, "style sets fill and text-stroke");
  CHECK(gfx_emit_text(&w, 40, 60, 0U, (uint16_t)(8U << 8), 0U, 0U, 3U, 0U, 0U, 0U, (const uint8_t *)"KIN") == GFX_OP_OK,
        "a v7 text run is emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_TEXT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "MSDF face") != NULL,
        "an unbound MSDF face is a named skip, not a bitmap fallback");

  /* Coverage ink domains: 0 fill, 1 stroke, 2 text-stroke; 3 is named. */
  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 13U) == GFX_OP_OK, "frame opens");
  CHECK(style_row(&w, 0x07U, 10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90,
                  255, 1, 1, 0, 0, 1) == GFX_OP_OK, "all three inks enabled");
  CHECK(gfx_emit_coverage_blit(&w, 10, 10, 4, 4, 4, 16, 0U, cov) == GFX_OP_OK &&
        gfx_emit_coverage_blit(&w, 30, 10, 4, 4, 4, 16, 1U, cov) == GFX_OP_OK &&
        gfx_emit_coverage_blit(&w, 50, 10, 4, 4, 4, 16, 2U, cov) == GFX_OP_OK &&
        gfx_emit_coverage_blit(&w, 70, 10, 4, 4, 4, 16, 3U, cov) == GFX_OP_OK,
        "all four ink selectors encode");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_COVERAGE_BLIT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "text-stroke") != NULL,
        "an unknown coverage ink selector is named-refused");
  CHECK(r.ops_drawn == 4, "the three named inks draw, the fourth does not");
}

/* ---- Native shape consolidation ---------------------------------------- */

static void shape_style_of(lk_shape_style *st, lk_rgba fill, lk_rgba stroke,
                           int fill_on, int stroke_on, int weight) {
  st->fill = lk_cpaint_solid(fill);
  st->stroke = lk_cpaint_solid(stroke);
  st->fill_on = fill_on;
  st->stroke_on = stroke_on;
  st->weight = weight;
  st->cap = LK_CAP_BUTT;
  st->join = LK_JOIN_MITER;
}

static void pixel_of(const lk_ccanvas *c, int x, int y, uint8_t rgb[3]) {
  const uint8_t *px = c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
  rgb[0] = px[0]; rgb[1] = px[1]; rgb[2] = px[2];
}

static void test_no_fill_rect_is_outline(void) {
  lk_ccanvas c, ref;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_shape_style st;
  lk_rgba stroke = {200U, 10U, 20U, 255U};
  uint8_t edge[3], interior[3], zero[3] = {0U, 0U, 0U};

  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 30U) == GFX_OP_OK, "no-fill frame opens");
  CHECK(style_row(&w, 0x02U, 0, 0, 0, 255, stroke.r, stroke.g, stroke.b,
                  stroke.a, 0, 0, 0, 255, 2, 0, 0, 0, 1) == GFX_OP_OK &&
            gfx_emit_rect(&w, 100, 100, 12, 12, 0U) == GFX_OP_OK,
        "style with FILL off and a plain rect are emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 2,
        "noFill+rect is accepted: one style, one shape op");
  pixel_of(&c, 100, 100, edge);
  pixel_of(&c, 106, 106, interior);
  CHECK(edge[0] == stroke.r && edge[1] == stroke.g && edge[2] == stroke.b,
        "the border pixel is stroke ink alone");
  CHECK(memcmp(interior, zero, 3) == 0,
        "the interior is not painted by a missing fill");
  CHECK(r.stats.gfx_ops == 1 && r.stats.touched_pixels > 0,
        "one c_op_begin paints the outline and touches real pixels");

  memset(work_ref, 0, sizeof(work_ref));
  c_init(&ref, work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
  shape_style_of(&st, stroke, stroke, 0, 1, 2);
  c_shape_rect(&ref, 100, 100, 12, 12, 0, st);
  CHECK(memcmp(work, work_ref, sizeof(work)) == 0,
        "the wire outline is byte-identical to the native shape verb");
}

static void test_rect_fill_stroke_single_composite(void) {
  lk_ccanvas c, ref;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_shape_style st;
  lk_rgba fill = {10U, 20U, 30U, 255U};
  lk_rgba stroke = {200U, 0U, 0U, 128U};
  uint8_t edge[3];

  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 31U) == GFX_OP_OK, "fill+stroke frame");
  CHECK(style_row(&w, 0x03U, fill.r, fill.g, fill.b, fill.a,
                  stroke.r, stroke.g, stroke.b, stroke.a,
                  0, 0, 0, 255, 2, 0, 0, 0, 1) == GFX_OP_OK &&
            gfx_emit_rect(&w, 100, 100, 12, 12, 0U) == GFX_OP_OK,
        "both style bits and one rect are emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 2,
        "one rect op carries both inks");
  CHECK(r.stats.gfx_ops == 1,
        "one composite op: no second stroke pass for the overlap");
  pixel_of(&c, 100, 100, edge);
  CHECK(edge[0] != fill.r || edge[1] != fill.g,
        "the overlap pixel is not fill ink");

  memset(work_ref, 0, sizeof(work_ref));
  c_init(&ref, work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
  shape_style_of(&st, fill, stroke, 1, 1, 2);
  c_shape_rect(&ref, 100, 100, 12, 12, 0, st);
  CHECK(memcmp(work, work_ref, sizeof(work)) == 0,
        "the overlap pixel equals a single stroke-ink composite");
}

static void test_point_uses_stroke_ink(void) {
  lk_ccanvas c, ref;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_shape_style st;
  lk_rgba stroke = {255U, 7U, 199U, 255U};
  uint8_t px[3], zero[3] = {0U, 0U, 0U};

  /* Fill-only point: named skip, no pixel. */
  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 32U) == GFX_OP_OK, "fill-only frame");
  CHECK(style_row(&w, 0x01U, 40, 50, 60, 255, 0, 0, 0, 255,
                  0, 0, 0, 255, 0, 0, 0, 0, 1) == GFX_OP_OK &&
            gfx_emit_point(&w, 120, 120) == GFX_OP_OK,
        "a fill-only point is emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_POINT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "stroke") != NULL,
        "fill-only point is a counted, named skip");
  pixel_of(&c, 120, 120, px);
  CHECK(memcmp(px, zero, 3) == 0, "the skipped point moved no pixel");

  /* Stroke weight 1: c_point in stroke ink. */
  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 33U) == GFX_OP_OK, "stroke point frame");
  CHECK(style_row(&w, 0x02U, 0, 0, 0, 255, stroke.r, stroke.g, stroke.b,
                  stroke.a, 0, 0, 0, 255, 1, 0, 0, 0, 1) == GFX_OP_OK &&
            gfx_emit_point(&w, 120, 120) == GFX_OP_OK,
        "a stroke point is emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 2,
        "stroke point is accepted");
  pixel_of(&c, 120, 120, px);
  CHECK(px[0] == stroke.r && px[1] == stroke.g && px[2] == stroke.b,
        "point paints the STROKE ink");
  memset(work_ref, 0, sizeof(work_ref));
  c_init(&ref, work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
  shape_style_of(&st, stroke, stroke, 0, 1, 1);
  c_shape_point(&ref, 120, 120, st);
  CHECK(memcmp(work, work_ref, sizeof(work)) == 0,
        "point is byte-identical to the c_point stroke sample");

  /* Weight 0 is a named skip even with the stroke bit set. */
  fresh(&c);
  CHECK(gfx_op_begin(&w, frame, CAP, 34U) == GFX_OP_OK, "zero-weight frame");
  CHECK(style_row(&w, 0x02U, 0, 0, 0, 255, stroke.r, stroke.g, stroke.b,
                  stroke.a, 0, 0, 0, 255, 0, 0, 0, 0, 1) == GFX_OP_OK &&
            gfx_emit_point(&w, 120, 120) == GFX_OP_OK,
        "a zero-weight point is emitted");
  r = run_frame(&c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_POINT,
        "stroke_weight 0 point is a named skip");
}

static void test_polygon_curve_blob_and_flatten(void) {
  static const int16_t controls[8] = {100, 120, 120, 100, 140, 120, 120, 140};
  int16_t verts[2 * C_CURVE_MAX_VERTICES];
  uint8_t blob[4 * C_CURVE_MAX_VERTICES];
  c_curve_result flat;
  gfx_op_writer w;
  gfx_exec_result r;
  lk_ccanvas curve_c, poly_c;
  static uint8_t curve_work[LK_COLOR_WORK_BYTES];
  static uint8_t poly_work[LK_COLOR_WORK_BYTES];
  int i;
  size_t k;

  flat = c_curve_tessellate(1, controls, 4, 4, 0, verts,
                            C_CURVE_MAX_VERTICES);
  CHECK(flat.vertices >= 3, "the control polygon flattens to real vertices");
  for (i = 0; i < flat.vertices; ++i) {
    gfxi_put_i16(blob + 4 * i, verts[2 * i]);
    gfxi_put_i16(blob + 4 * i + 2, verts[2 * i + 1]);
  }
  CHECK(gfx_op_layout_find(GFX_OP_POLYGON)->blob == GFX_BLOB_LEN8 &&
            gfx_op_layout_find(GFX_OP_CURVE)->blob == GFX_BLOB_LEN8,
        "polygon and curve carry one vertex/control blob, not a stack opcode");

  memset(curve_work, 0, sizeof(curve_work));
  c_init(&curve_c, curve_work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 35U) == GFX_OP_OK, "curve frame");
  CHECK(default_style(&w) == GFX_OP_OK &&
            gfx_emit_curve(&w, 1, 0, 4, 4, blob) == GFX_OP_OK,
        "one curve op carries its control-point blob");
  r = run_frame(&curve_c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 2,
        "curve is one accepted data-only op");
  CHECK(r.stats.touched_pixels > 20, "the flattened curve drew pixels");

  memset(poly_work, 0, sizeof(poly_work));
  c_init(&poly_c, poly_work, NULL, LK_COLOR_W, LK_COLOR_H);
  CHECK(gfx_op_begin(&w, frame, CAP, 36U) == GFX_OP_OK, "polygon frame");
  CHECK(default_style(&w) == GFX_OP_OK &&
            gfx_emit_polygon(&w, (uint8_t)flat.vertices, blob) == GFX_OP_OK,
        "the equivalent flattened polygon is emitted");
  r = run_frame(&poly_c, &w);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0 && r.ops_drawn == 2,
        "the equivalent polygon is accepted");
  for (k = 0U; k < sizeof(curve_work); ++k) {
    if (curve_work[k] != poly_work[k]) {
      break;
    }
  }
  CHECK(k == sizeof(curve_work),
        "a flattened curve is byte-identical to the equivalent polygon");
}

int main(void) {
  test_defaults_and_fill();
  test_named_refusals();
  test_whole_record_and_scope();
  test_text_and_coverage();
  test_no_fill_rect_is_outline();
  test_rect_fill_stroke_single_composite();
  test_point_uses_stroke_ink();
  test_polygon_curve_blob_and_flatten();
  return gate_finish("style-v6-authority");
}
