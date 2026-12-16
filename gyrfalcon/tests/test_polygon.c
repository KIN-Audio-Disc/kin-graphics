/* test_polygon.c — gate `polygon-scanline-fill` (wire opcode 78).
 *
 * Claims gated here, quoted from ops/ops.json `polygon`, `no_fill`, `fill`,
 * include/gyrfalcon_color.h c_polygon and src/prims_tri.c (the reference whose
 * rule is copied, not restated):
 *
 *  1. "Vertices are wire records of i16 x + i16 y = 4 bytes ... a count field
 *     in its own payload plus `blob: {len_field: count, unit: 4}` ... a
 *     decoder computes the payload size from the count WITHOUT decoding a
 *     single value" — the generated row is opcode 78, one `u8 count` field and
 *     NO colour field; the layout arithmetic is 1 + 4*count; and a frame whose
 *     count promises more vertices than it carries is MALFORMED rather than
 *     drawn with whatever bytes are present. That last assertion is the whole
 *     point of a closed wire with a variable payload.
 *
 *  2. THE HARD REQUIREMENT (a): "a 3-vertex polygon BYTE-IDENTICAL to
 *     c_triangle for the same vertices in either winding". Nine triangles —
 *     including a horizontal top edge, a horizontal bottom edge, a vertical
 *     edge, a canvas corner, a right angle and a one-pixel-tall sliver — are
 *     each drawn through both verbs in all six vertex orders and the WORK
 *     BUFFERS are compared with memcmp, plus the cost record (touched pixels,
 *     dirty lines), because a verb that reached the same pixels by visiting
 *     different ones is not the same rule.
 *
 *  3. (b): "a convex 4-vertex polygon byte-identical to the two c_triangle
 *     calls that split it along a diagonal - the diagonal pixel is drawn
 *     exactly once, so two filled shapes that meet leave no seam and composite
 *     no pixel twice": both diagonals, both quad windings, drawn with a
 *     HALF-ALPHA ink so a double composite would read 192 instead of 128.
 *
 *  4. (c): "a CONCAVE polygon correct, which is exactly where fan
 *     triangulation from vertex 0 paints the notch". The notch pixel is named:
 *     the polygon does not paint it, the fan does, and the two frames differ.
 *     A golden hash and an exact pixel count pin the shape.
 *
 *  5. "a pixel is inside when the winding is NON-ZERO ... a walk that covers a
 *     region twice in the same direction keeps winding 2 there and is filled,
 *     where even-odd would punch a hole": a pentagram's centre pixel has two
 *     crossings to its left (even parity) and is PAINTED. An even-odd fill
 *     would leave the heart of the star empty, so the rule is observable
 *     exactly as the row says.
 *
 *  6. "FILL PEN ... the row carries NO colour - the executor reads
 *     c_pen_fill_enabled / c_pen_fill_colour, and with the fill off the op
 *     draws NOTHING, is counted and is named": a fill-on frame paints the
 *     pen's colour; a no_fill frame is byte-identical to its clear, skips
 *     exactly one op and names it; the default pen (fill ON, black) is real.
 *
 *  7. Bounds and refusals, "all counted and named rather than silent": count
 *     0, 1 and 2 are counted skips with a non-empty reason and no pixel; a
 *     count past C_POLY_MAX_VERTICES is refused WHOLE by the verb (no crash,
 *     nothing drawn); a collinear vertex list has no interior and draws
 *     nothing; a polygon entirely off the canvas draws nothing; vertices that
 *     hang off the canvas are clipped by the canvas and not by a second path
 *     (a canvas-box clip changes no byte and no count); a TEXEL paint draws
 *     nothing; and a duplicated vertex (including a repeated closing vertex)
 *     changes no pixel.
 *
 *  8. Determinism (gyrfalcon/README.md, kin-engines/AGENTS.md §2): the same op
 *     sequence twice produces the same hash, and the hash is not the
 *     empty-canvas one.
 *
 *  9. One golden frame for a shape a designer would actually draw: a chevron
 *     banner, pinned by hash and by its exact pixel and dirty-line counts.
 *
 * The golden hashes below are work-buffer FNV-1a (gfx_hash_frame), the same
 * measure tests/test_prims.c and tests/test_ellipse.c pin — NOT a quantised
 * panel frame, so no committed golden in colour-goldens moves because of this
 * file. A moved value here is a changed RASTERISER (a deliberate version bump),
 * never a test fix (kin-engines/docs/VERSIONING.md).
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
#define C_BACKDROP 0x8410U /* mid grey: neither a polygon colour nor the clear */

/* Committed goldens. A moved value is a changed rasteriser, never a test fix. */
#define GOLDEN_CONCAVE 0xe3be2800b44e7519ULL /* the arrowhead with a notch     */
#define GOLDEN_STAR 0xf81c5a3a88c872edULL    /* pentagram: winding 2 at heart  */
#define GOLDEN_BOWTIE 0x7f25540c949acb85ULL  /* self-intersecting figure       */
#define GOLDEN_CHEVRON 0x9572c119e228db11ULL /* a designer's chevron banner    */
/* Exact accepted-pixel counts for the three verb-only shapes: the covered
 * pixels the walk must reach, not a threshold. The chevron's pair are FRAME
 * statistics instead (test_designer_shape draws through the wire), so they
 * include the frame's clear: the clear touches 45223 pixels (the round
 * aperture removes the corners) and all 240 lines, and the chevron adds its
 * own 20790 pixels on 140 lines. 45223 + 20790 = 66013, measured. */
#define PIXELS_CONCAVE 23060
#define PIXELS_STAR 4026
#define PIXELS_BOWTIE 7200
#define PIXELS_CHEVRON 66013
#define DIRTY_CHEVRON 240

/* The concave arrowhead: the bottom boundary runs C -> D -> E with its apex at
 * D, so the region under C-D and D-E is outside the shape. A fan from A covers
 * part of that notch; the polygon must not. */
static const int g_arrow[10] = {20, 120, 220, 20, 220, 220, 120, 160, 20, 220};
/* A pentagram: the walk visits the five points in the order 0,2,4,1,3, so its
 * heart is covered twice in the same direction (winding 2). The coordinates
 * are rounded BAM16 lattice points, so the shape is exact integers and the
 * test carries no table it could drift from. */
static const int g_star[10] = {120, 60, 155, 168, 62, 102, 176, 101, 85, 169};
static const int g_tri[6] = {40, 60, 200, 80, 120, 200};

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

/* The wire blob: `count` 4-byte records of i16 x + i16 y, little-endian, in
 * wire order. Written through the same byte-wise codec the emitter uses, never
 * by casting a struct at the buffer. */
static void pack_verts(uint8_t *out, const int *vxy, int count) {
  int i;
  for (i = 0; i < count; i++) {
    gfxi_put_i16(out + 4 * i, (int16_t)vxy[2 * i]);
    gfxi_put_i16(out + 4 * i + 2, (int16_t)vxy[2 * i + 1]);
  }
}

/* Draw through the verb from an int vertex list (the tests' own coordinates;
 * the wire is i16, so every shape here fits). */
static void draw_polygon(lk_ccanvas *c, const int *vxy, int count,
                         lk_cpaint p) {
  int16_t xy[2 * C_POLY_MAX_VERTICES];
  int i;
  for (i = 0; i < count; i++) {
    xy[2 * i] = (int16_t)vxy[2 * i];
    xy[2 * i + 1] = (int16_t)vxy[2 * i + 1];
  }
  c_polygon(c, xy, count, p);
}

/* ---- 0. the wire row exists, is supported, and carries no colour ------- */

static void test_wire_row(void) {
  const gfx_op_layout *layout = gfx_op_layout_find((uint8_t)GFX_OP_POLYGON);

  CHECK((unsigned)GFX_OP_POLYGON == 78U, "polygon is wire opcode 78");
  CHECK(layout != NULL, "the generated layout table carries the polygon row");
  if (layout == NULL) {
    return;
  }
  CHECK((unsigned)GFX_OP_POLYGON_PAYLOAD == 1U,
        "the row is ONE byte - the count - and NO colour field: a polygon "
        "that took its own colour would be a legacy-style op wearing a new "
        "opcode, leaving the pen's fill unused");
  CHECK((unsigned)GFX_OP_POLYGON_COUNT_OFF == 0U,
        "the decoder's count offset follows the table");
  CHECK(layout->blob == (uint8_t)GFX_BLOB_LEN8,
        "the blob length is the u8 count field, not a constant size");
  CHECK(layout->unit == 4U,
        "the blob unit is 4: one vertex is i16 x + i16 y, so the decoder "
        "computes the payload size without decoding a vertex");
  CHECK((unsigned)C_POLY_MAX_VERTICES == 255U,
        "the verb's ceiling is the u8 count's whole domain: no count the wire "
        "can express is truncated");

  /* The layout arithmetic the executor relies on: fixed + count * 4. */
  {
    static uint8_t probe[64];
    memset(probe, 0, sizeof(probe));
    probe[GFX_OP_POLYGON_COUNT_OFF] = 5U;
    CHECK(gfx_op_payload_size(layout, probe, sizeof(probe)) ==
              (size_t)GFX_OP_POLYGON_PAYLOAD + 5U * 4U,
          "a polygon payload is 1 + count*4 bytes: five vertices are 21 bytes");
    memset(probe, 0, sizeof(probe));
    probe[GFX_OP_POLYGON_COUNT_OFF] = 0U;
    CHECK(gfx_op_payload_size(layout, probe, sizeof(probe)) ==
              (size_t)GFX_OP_POLYGON_PAYLOAD,
          "a zero-count polygon carries one byte and no vertices");
  }

  CHECK(gfx_op_supported((uint8_t)GFX_OP_POLYGON) == 1,
        "the executor classifies polygon as SUPPORTED: the verb is wired");
  CHECK(gfx_op_unsupported_reason((uint8_t)GFX_OP_POLYGON) == NULL,
        "a supported opcode carries no reason string");
}

/* ---- 0b. the closed wire reads the count, not a fixed size ------------- */

/* Build a frame by hand: header, one FILL (so the pixels a successful draw
 * writes are visible in the work buffer), one polygon with `promised` in the
 * count field and `carried` vertices actually present, END_FRAME + CRC. */
static size_t raw_polygon_frame(uint8_t *out, uint8_t promised, int carried) {
  static const int vxy[6] = {20, 20, 200, 20, 120, 200};
  uint8_t blob[64];
  size_t k = (size_t)GFX_WIRE_HEADER_BYTES;
  size_t payload_end;

  memset(out, 0, FRAME_CAP);
  out[GFX_WIRE_HDR_VERSION] = (uint8_t)GFX_WIRE_VERSION;
  out[GFX_WIRE_HDR_CHUNK_COUNT] = 1U;
  out[k++] = (uint8_t)GFX_OP_STYLE;
  {
    lk_rgba ink = gfx_rgb565_to_rgba(C_WHITE);
    memset(out + k, 0, GFX_OP_STYLE_PAYLOAD);
    out[k + GFX_OP_STYLE_MASK_OFF] = 0x01U;
    out[k + GFX_OP_STYLE_FILL_R_OFF] = ink.r;
    out[k + GFX_OP_STYLE_FILL_G_OFF] = ink.g;
    out[k + GFX_OP_STYLE_FILL_B_OFF] = ink.b;
    out[k + GFX_OP_STYLE_FILL_A_OFF] = 255U;
    out[k + GFX_OP_STYLE_STROKE_A_OFF] = 255U;
    out[k + GFX_OP_STYLE_TEXT_A_OFF] = 255U;
    out[k + GFX_OP_STYLE_BLEND_OFF] = (uint8_t)LK_BLEND_SRC_OVER;
    k += GFX_OP_STYLE_PAYLOAD;
  }
  out[k++] = (uint8_t)GFX_OP_POLYGON;
  out[k++] = promised;
  pack_verts(blob, vxy, carried);
  memcpy(out + k, blob, (size_t)carried * 4U);
  k += (size_t)carried * 4U;
  payload_end = k;
  out[k++] = (uint8_t)GFX_OP_END_FRAME;
  gfxi_put_u16(out + k, gfx_crc16(out + GFX_WIRE_HEADER_BYTES,
                                 payload_end - (size_t)GFX_WIRE_HEADER_BYTES));
  k += 2U;
  return k;
}

static void test_closed_decoder_uses_the_count(void) {
  lk_ccanvas c;
  gfx_exec_result result;
  static uint8_t blank[LK_COLOR_WORK_BYTES];
  static uint8_t before[LK_COLOR_WORK_BYTES];
  size_t len;

  memset(blank, 0, LK_COLOR_WORK_BYTES);

  /* Honest frame: count 3, three vertices present. It draws. */
  len = raw_polygon_frame(g_frame, 3U, 3);
  fresh(&c, g_work_a);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the honest hand-built frame executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 0,
        "the fill and the honest polygon both drew");
  CHECK(result.stats.touched_pixels > 0, "and the polygon reached pixels");
  CHECK(memcmp(g_work_a, blank, LK_COLOR_WORK_BYTES) != 0,
        "so the honest frame is visibly different from an untouched canvas");

  /* Same frame shape, count 5, only three vertices present: the payload the
   * count promises is not there, and the decoder says so instead of drawing
   * the bytes it happens to have. */
  len = raw_polygon_frame(g_frame, 5U, 3);
  fresh(&c, g_work_a);
  c_clear(&c, gfx_rgb565_to_rgba(C_BACKDROP));
  memcpy(before, g_work_a, LK_COLOR_WORK_BYTES);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_MALFORMED,
        "a polygon count that promises more vertices than the frame carries "
        "is MALFORMED: the payload size comes from the count field, so the "
        "decoder cannot silently draw a short blob");
  CHECK(result.opcode == (uint8_t)GFX_OP_POLYGON,
        "and the rejection names the polygon opcode");
  CHECK(memcmp(g_work_a, before, LK_COLOR_WORK_BYTES) == 0,
        "and the rejected frame moved no pixel: validation happens before "
        "anything is drawn, so even the fill op ahead of it painted nothing");
}

/* ---- 1. (a) a 3-vertex polygon IS c_triangle --------------------------- */

static void test_triangle_parity(void) {
  /* Horizontal top edge, horizontal bottom edge, a vertical edge, a canvas
   * corner, a right angle, a one-pixel-tall sliver and ordinary triangles:
   * the cases where the top-left rule's horizontal half decides a pixel. */
  static const int tris[][6] = {
      {20, 30, 200, 50, 70, 190},   {100, 10, 40, 230, 210, 120},
      {0, 5, 239, 231, 17, 200},    {10, 10, 230, 10, 120, 230},
      {10, 230, 230, 230, 120, 10}, {10, 10, 10, 230, 230, 120},
      {0, 0, 239, 0, 239, 239},     {30, 100, 200, 100, 115, 101},
      {20, 20, 200, 20, 200, 200},
  };
  static const int order[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                  {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);
  size_t t;
  int o;

  for (t = 0; t < sizeof(tris) / sizeof(tris[0]); ++t) {
    for (o = 0; o < 6; ++o) {
      int16_t xy[6];
      int vxy[6];
      lk_ccanvas via_tri;
      lk_ccanvas via_poly;
      gfx_stats tri_stats;
      gfx_stats poly_stats;
      int i;

      for (i = 0; i < 3; ++i) {
        xy[2 * i] = (int16_t)tris[t][2 * order[o][i]];
        xy[2 * i + 1] = (int16_t)tris[t][2 * order[o][i] + 1];
        vxy[2 * i] = xy[2 * i];
        vxy[2 * i + 1] = xy[2 * i + 1];
      }

      fresh(&via_tri, g_work_a);
      c_triangle(&via_tri, tris[t][2 * order[o][0]],
                 tris[t][2 * order[o][0] + 1], tris[t][2 * order[o][1]],
                 tris[t][2 * order[o][1] + 1], tris[t][2 * order[o][2]],
                 tris[t][2 * order[o][2] + 1], lk_cpaint_solid(ink));
      tri_stats = c_stats_get(&via_tri);

      fresh(&via_poly, g_work_b);
      c_polygon(&via_poly, xy, 3, lk_cpaint_solid(ink));
      poly_stats = c_stats_get(&via_poly);

      CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
            "c_polygon with 3 vertices writes the SAME bytes as c_triangle "
            "for the same vertices, in every vertex order: the polygon copies "
            "the reference's top-left rule instead of founding a second one");
      CHECK(hash_of(g_work_a) == hash_of(g_work_b),
            "a 3-vertex polygon and its triangle have the same frame hash");
      CHECK(tri_stats.touched_pixels == poly_stats.touched_pixels,
            "and they accept the same number of pixels (a verb that reached "
            "the same bytes by visiting different ones is not the same rule)");
      CHECK(tri_stats.dirty_lines == poly_stats.dirty_lines,
            "and they mark the same gate lines dirty");
      CHECK(tri_stats.gfx_ops == 1 && poly_stats.gfx_ops == 1,
            "and both are exactly one counted draw call");

      /* The parity case is a non-trivial draw: two empty buffers are
       * byte-identical for the wrong reason. */
      fresh(&via_poly, g_work_b);
      draw_polygon(&via_poly, vxy, 3, lk_cpaint_solid(ink));
      CHECK(c_stats_get(&via_poly).touched_pixels > 0,
            "every parity triangle paints something");
    }
  }
}

/* ---- 2. (b) a convex quad IS its two-triangle split -------------------- */

static void test_quad_parity(void) {
  static const int quad[8] = {20, 30, 180, 20, 200, 170, 40, 200};
  /* The two diagonals, each split into two triangles over the quad's own
   * vertex indices. */
  static const int split_a[2][3] = {{0, 1, 2}, {0, 2, 3}};
  static const int split_b[2][3] = {{0, 1, 3}, {1, 2, 3}};
  /* Half alpha on a zeroed canvas: one composite is 128, two would be 192 —
   * the measure tests/test_prims.c uses to prove nothing is composited
   * twice. */
  const lk_rgba half = {255U, 255U, 255U, 128U};
  int rev;
  int s;

  for (rev = 0; rev < 2; ++rev) {
    int order[4];
    int16_t xy[8];
    int i;
    for (i = 0; i < 4; ++i) {
      order[i] = (rev != 0) ? 3 - i : i;
      xy[2 * i] = (int16_t)quad[2 * order[i]];
      xy[2 * i + 1] = (int16_t)quad[2 * order[i] + 1];
    }
    for (s = 0; s < 2; ++s) {
      const int(*tri)[3] = (s != 0) ? split_b : split_a;
      lk_ccanvas via_tri;
      lk_ccanvas via_poly;
      gfx_stats tri_stats;
      gfx_stats poly_stats;
      int doubled = 0;
      int not_single = 0;
      int k;

      fresh(&via_tri, g_work_a);
      for (k = 0; k < 2; ++k) {
        c_triangle(&via_tri, quad[2 * order[tri[k][0]]],
                   quad[2 * order[tri[k][0]] + 1],
                   quad[2 * order[tri[k][1]]],
                   quad[2 * order[tri[k][1]] + 1],
                   quad[2 * order[tri[k][2]]],
                   quad[2 * order[tri[k][2]] + 1], lk_cpaint_solid(half));
      }
      tri_stats = c_stats_get(&via_tri);

      fresh(&via_poly, g_work_b);
      c_polygon(&via_poly, xy, 4, lk_cpaint_solid(half));
      poly_stats = c_stats_get(&via_poly);

      CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
            "a convex 4-vertex polygon is BYTE-IDENTICAL to the two "
            "c_triangle calls that split it along a diagonal — no seam, and "
            "no pixel left uncovered where the two halves meet");
      CHECK(hash_of(g_work_a) == hash_of(g_work_b),
            "and the two paths have the same frame hash");
      CHECK(tri_stats.touched_pixels == poly_stats.touched_pixels,
            "and they composite the same number of pixels");
      CHECK(tri_stats.dirty_lines == poly_stats.dirty_lines,
            "and the same gate lines are dirty");

      for (k = 0; k < LK_COLOR_H; ++k) {
        int x;
        for (x = 0; x < LK_COLOR_W; ++x) {
          int v = g_work_b[((size_t)k * LK_COLOR_W + (size_t)x) * 3u];
          if (v == 0) {
            continue;
          }
          if (v == 192) {
            doubled++;
          }
          if (v != 128) {
            not_single++;
          }
        }
      }
      CHECK(doubled == 0,
            "no pixel on the shared diagonal is composited twice (a doubled "
            "half-alpha composite would read 192)");
      CHECK(not_single == 0,
            "every painted pixel is exactly one half-alpha composite");
    }
  }

  /* The PAINT DISPATCH does not move the accepted set either. A solid fill
   * resolves once per row through c_fill_span, an axis-1 gradient does too, an
   * axis-0 gradient resolves per column and a pattern per pixel — so the quad
   * is compared against its two-triangle split under all four, and every byte
   * has to match. */
  {
    const lk_rgba white = gfx_rgb565_to_rgba(C_WHITE);
    const lk_rgba black = gfx_rgb565_to_rgba(0U);
    lk_cpaint paints[4];
    int16_t xy[8];
    int k;
    int i;

    paints[0] = lk_cpaint_gradient(white, black, 0);
    paints[1] = lk_cpaint_gradient(white, black, 1);
    paints[2] = lk_cpaint_pattern(white, 0);
    paints[3] = lk_cpaint_pattern(white, 1);
    for (i = 0; i < 4; ++i) {
      xy[2 * i] = (int16_t)quad[2 * i];
      xy[2 * i + 1] = (int16_t)quad[2 * i + 1];
    }
    for (k = 0; k < 4; ++k) {
      lk_ccanvas via_tri;
      lk_ccanvas via_poly;

      fresh(&via_tri, g_work_a);
      c_triangle(&via_tri, quad[0], quad[1], quad[2], quad[3], quad[4], quad[5],
                 paints[k]);
      c_triangle(&via_tri, quad[0], quad[1], quad[4], quad[5], quad[6], quad[7],
                 paints[k]);

      fresh(&via_poly, g_work_b);
      c_polygon(&via_poly, xy, 4, paints[k]);

      CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
            "the quad and its two-triangle split are byte-identical under a "
            "gradient (both axes) and a pattern too: the paint dispatch "
            "cannot move the accepted set of a polygon");
    }
  }
}

/* ---- 3. (c) a CONCAVE polygon, where fan triangulation fails ----------- */

static void test_concave(void) {
  const lk_rgba ink = gfx_rgb565_to_rgba(C_WHITE);
  lk_ccanvas via_poly;
  lk_ccanvas via_fan;
  gfx_stats poly_stats;

  fresh(&via_poly, g_work_a);
  draw_polygon(&via_poly, g_arrow, 5, lk_cpaint_solid(ink));
  poly_stats = c_stats_get(&via_poly);

  CHECK(hash_of(g_work_a) == GOLDEN_CONCAVE,
        "the concave arrowhead matches its committed golden hash");
  CHECK(poly_stats.touched_pixels == PIXELS_CONCAVE,
        "and covers exactly 23060 pixels");
  CHECK(rgb_is(c_get(&via_poly, 120, 100), ink),
        "the body of the arrowhead is filled");
  CHECK(!rgb_is(c_get(&via_poly, 120, 200), ink),
        "the notch below the apex (120, 200) is NOT filled: it is outside the "
        "polygon");

  /* The fan from vertex 0, for the negative control. */
  fresh(&via_fan, g_work_b);
  c_triangle(&via_fan, g_arrow[0], g_arrow[1], g_arrow[2], g_arrow[3],
             g_arrow[4], g_arrow[5], lk_cpaint_solid(ink));
  c_triangle(&via_fan, g_arrow[0], g_arrow[1], g_arrow[4], g_arrow[5],
             g_arrow[6], g_arrow[7], lk_cpaint_solid(ink));
  c_triangle(&via_fan, g_arrow[0], g_arrow[1], g_arrow[6], g_arrow[7],
             g_arrow[8], g_arrow[9], lk_cpaint_solid(ink));
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) != 0,
        "the fan triangulation from vertex 0 paints something different: the "
        "scanline walk is not a fan in disguise");
  CHECK(rgb_is(c_get(&via_fan, 120, 161), ink),
        "the fan DOES paint (120, 161)");
  CHECK(!rgb_is(c_get(&via_poly, 120, 161), ink),
        "and the polygon does not: that pixel is in the notch, which is the "
        "artefact a fan leaves and a scanline fill does not");
  CHECK(c_stats_get(&via_fan).touched_pixels > poly_stats.touched_pixels,
        "the fan over-covers the shape, as fan triangulation of a concave "
        "vertex list does");
}

/* ---- 4. the rule is NON-ZERO winding, and that is observable ----------- */

static void test_nonzero_winding(void) {
  static const int reversed[10] = {85,  169, 176, 101, 62,
                                   102, 155, 168, 120, 60};
  const lk_rgba ink = gfx_rgb565_to_rgba(C_WHITE);
  lk_ccanvas c;
  gfx_stats stats;

  fresh(&c, g_work_a);
  draw_polygon(&c, g_star, 5, lk_cpaint_solid(ink));
  stats = c_stats_get(&c);

  CHECK(hash_of(g_work_a) == GOLDEN_STAR,
        "the pentagram matches its committed golden hash");
  CHECK(stats.touched_pixels == PIXELS_STAR,
        "and covers exactly 4026 pixels");
  CHECK(rgb_is(c_get(&c, 120, 120), ink),
        "the heart of the pentagram IS filled: the row through y = 120 crosses "
        "the boundary twice to its left, so an EVEN-ODD fill would leave it "
        "empty — this pixel is the observable difference between the two "
        "rules, and the engine chose non-zero (ops.json `polygon`)");
  CHECK(!rgb_is(c_get(&c, 120, 40), ink) && !rgb_is(c_get(&c, 40, 120), ink),
        "and the region outside the star is untouched, so the heart is not "
        "merely 'inside the bounding box'");

  /* The same vertices in the opposite order: the winding is negated and the
   * filled set is the same, because reversing an edge moves no crossing's
   * position and flips only its sign. */
  fresh(&c, g_work_b);
  draw_polygon(&c, reversed, 5, lk_cpaint_solid(ink));
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "the reversed walk paints the same pixels: non-zero winding is "
        "winding-agnostic, and so is the tie-break");
}

/* ---- 5. the FILL pen: the second draw that reads it ------------------- */

static void test_fill_pen(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t clear_only[LK_COLOR_WORK_BYTES];
  uint8_t blob[2 * 3 * 4];
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);
  const lk_rgba white = gfx_rgb565_to_rgba(C_WHITE);
  const lk_rgba black = gfx_rgb565_to_rgba(0U);

  pack_verts(blob, g_tri, 3);

  /* A clear-only reference frame. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 41U) == GFX_OP_OK,
        "the clear-only frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only frame closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the clear-only frame executes");
  memcpy(clear_only, g_work_b, LK_COLOR_WORK_BYTES);

  /* (a) fill ON, set through the wire: the polygon paints the PEN'S colour
   * and the frame carries no colour on the op itself. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 42U) == GFX_OP_OK,
        "the fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 3U, blob) == GFX_OP_OK, "polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the fill frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the fill frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "clear, fill and polygon all drew: the polygon consumes the pen's "
        "fill, exactly as ellipse does");
  CHECK(result.stats.touched_pixels > 0, "and it resolved pixels");
  CHECK(rgb_is(c_get(&c, 120, 120), red),
        "the polygon painted the pen's FILL colour, not a colour of its own");
  CHECK(rgb_is(c_get(&c, 200, 200), white),
        "and outside the triangle the clear is untouched");

  /* (b) fill OFF (no_fill): the op draws NOTHING, is counted and is named. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 43U) == GFX_OP_OK,
        "the no_fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_no_fill(&w) == GFX_OP_OK, "no_fill emitted");
  CHECK(gfx_emit_polygon(&w, 3U, blob) == GFX_OP_OK,
        "the unfilled polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no_fill frame closes");
  result = gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the no_fill frame executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 1,
        "with the fill OFF the polygon is a counted SKIP: clear and no_fill "
        "drew, the polygon did not");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_POLYGON,
        "the skip NAMES the polygon opcode");
  CHECK(result.first_skipped_reason != NULL &&
            result.first_skipped_reason[0] != '\0',
        "and carries a non-empty reason, never NULL and never a silent no-op");
  CHECK(memcmp(g_work_b, clear_only, LK_COLOR_WORK_BYTES) == 0,
        "fill OFF means the op draws NOTHING: no byte differs from the clear, "
        "and it does not borrow the stroke colour or a default");

  /* (c) the default pen: fill ON, RGB565 0. Not a special case in the
   * executor — the same path, a real default. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 44U) == GFX_OP_OK,
        "the default-pen frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_polygon(&w, 3U, blob) == GFX_OP_OK, "polygon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the default-pen frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the default-pen frame executes");
  CHECK(result.ops_skipped == 0, "with the default pen (fill ON) it draws");
  CHECK(rgb_is(c_get(&c, 120, 120), black),
        "and paints the pen's c_init fill colour, RGB565 0");
}

/* ---- 6. bounds and refusals: counted, named, never silent -------------- */

static void test_bounds_and_refusals(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t clear_only[LK_COLOR_WORK_BYTES];
  uint8_t blob[2 * 3 * 4];
  const lk_rgba ink = gfx_rgb565_to_rgba(C_WHITE);
  static uint8_t untouched[LK_COLOR_WORK_BYTES];

  memset(untouched, 0, LK_COLOR_WORK_BYTES);
  pack_verts(blob, g_tri, 3);

  /* The clear-only reference again. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 45U) == GFX_OP_OK,
        "the reference frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference frame closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the reference frame executes");
  memcpy(clear_only, g_work_b, LK_COLOR_WORK_BYTES);

  /* (a) count 0, 1 and 2 through the wire: a counted, named skip each time,
   * and no pixel. All three are representable, because a count of one or two
   * is what a truncated producer emits - exactly the frame this must
   * survive. */
  {
    static const uint8_t counts[3] = {0U, 1U, 2U};
    size_t k;
    for (k = 0; k < 3U; ++k) {
      fresh(&c, g_work_a);
      CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, (uint8_t)(46U + k)) ==
                GFX_OP_OK,
            "the short-count frame opens");
      CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
      CHECK(gfx_emit_polygon(&w, counts[k],
                             (counts[k] == 0U) ? NULL : blob) == GFX_OP_OK,
            "a polygon with fewer than three vertices is representable on the "
            "wire");
      CHECK(gfx_op_end(&w) == GFX_OP_OK, "the short-count frame closes");
      result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
      CHECK(result.status == GFX_EXEC_OK,
            "a short vertex count is not a malformed frame, it is a refusal");
      CHECK(result.ops_skipped == 1 && result.ops_drawn == 1,
            "the short-count polygon is a counted skip (only the clear drew)");
      CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_POLYGON,
            "and the skip names the polygon opcode");
      CHECK(result.first_skipped_reason != NULL &&
                result.first_skipped_reason[0] != '\0',
            "with a non-empty reason, never a silent no-op");
      CHECK(memcmp(g_work_a, clear_only, LK_COLOR_WORK_BYTES) == 0,
            "a count of 0, 1 or 2 draws nothing at all");
    }
  }

  /* (b) a count past the vertex ceiling: refused WHOLE by the verb, not
   * truncated to the first 255 vertices. The wire cannot express it (the count
   * is a u8), so this is the direct caller's gate - and the negative control
   * is that a drawable prefix of the same list does paint. */
  {
    int16_t huge[2 * (C_POLY_MAX_VERTICES + 1)];
    int i;
    /* A real triangle first, then a walk that keeps going: the prefix is a
     * shape, and the full list is past the ceiling. */
    huge[0] = 20;
    huge[1] = 20;
    huge[2] = 200;
    huge[3] = 40;
    huge[4] = 110;
    huge[5] = 200;
    for (i = 3; i <= C_POLY_MAX_VERTICES; ++i) {
      huge[2 * i] = (int16_t)(20 + ((i * 37) % 190));
      huge[2 * i + 1] = (int16_t)(20 + ((i * 61) % 190));
    }
    fresh(&c, g_work_a);
    c_polygon(&c, huge, C_POLY_MAX_VERTICES + 1, lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels == 0,
          "a count past C_POLY_MAX_VERTICES draws nothing at all: the op is "
          "refused whole, never truncated to the first n vertices");
    CHECK(memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
          "and it writes no byte of work");
    CHECK(c_stats_get(&c).gfx_ops == 1,
          "but the call was counted, so the refusal is visible as a draw");
    fresh(&c, g_work_a);
    c_polygon(&c, huge, 3, lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels > 0,
          "the first three of those vertices DO draw, so the refusal above "
          "was about the count and not about the geometry");
  }

  /* (c) zero area: every vertex on one line has no interior. */
  {
    static const int diagonal[6] = {10, 10, 100, 100, 200, 200};
    static const int flat[6] = {20, 90, 100, 90, 220, 90};
    fresh(&c, g_work_a);
    draw_polygon(&c, diagonal, 3, lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels == 0 &&
              memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
          "a collinear vertex list draws nothing — the triangle's zero-area "
          "rule, reached for a vertex list");
    CHECK(c_stats_get(&c).gfx_ops == 1,
          "but the call was made and counted, exactly as c_triangle counts a "
          "collinear triangle");
    fresh(&c, g_work_a);
    draw_polygon(&c, flat, 3, lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels == 0,
          "a flat polygon (every row equal) draws nothing either");
    fresh(&c, g_work_a);
    c_polygon(&c, (const int16_t[6]){50, 50, 50, 50, 50, 50}, 3,
              lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels == 0,
          "and a polygon whose vertices all coincide draws nothing (three "
          "points are not a shape)");
  }

  /* (d) vertices off the canvas: clipped by the canvas, not by a second
   * path. A canvas-box clip around the same polygon changes no byte and no
   * count, which is what "clipped as every other primitive is" means. */
  {
    static const int16_t big[8] = {-50, -50, 300, -50, 300, 300, -50, 300};
    gfx_stats plain;
    gfx_stats clipped;
    lk_rect box;

    fresh(&c, g_work_a);
    c_polygon(&c, big, 4, lk_cpaint_solid(ink));
    plain = c_stats_get(&c);

    fresh(&c, g_work_b);
    box.x = 0;
    box.y = 0;
    box.w = LK_COLOR_W;
    box.h = LK_COLOR_H;
    c_clip_push(&c, box);
    c_polygon(&c, big, 4, lk_cpaint_solid(ink));
    clipped = c_stats_get(&c);

    CHECK(plain.touched_pixels > 0,
          "a polygon larger than the canvas paints the part that shows");
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "and the canvas box is the only clip that applied: pushing that "
          "same box changes no byte, so there is no second clipping path");
    CHECK(plain.touched_pixels == clipped.touched_pixels &&
              plain.dirty_lines == clipped.dirty_lines,
          "the cost record is identical too (no out-of-canvas pixel was "
          "counted, marked or written)");
    CHECK(!rgb_is(c_get(&c, 0, 0), ink),
          "the canvas corner (0, 0) is outside the round aperture: the "
          "writer's gate, not the polygon's, is what removes it");
    CHECK(rgb_is(c_get(&c, 120, 120), ink),
          "the centre of the canvas is painted, so the clipping above did not "
          "remove the whole shape");

    /* A polygon entirely off the canvas: no pixel, no dirty line. */
    fresh(&c, g_work_a);
    c_polygon(&c, (const int16_t[8]){-90, 10, -40, 10, -40, 200, -90, 200}, 4,
              lk_cpaint_solid(ink));
    CHECK(c_stats_get(&c).touched_pixels == 0,
          "a polygon entirely off the canvas accepts no pixel");
    CHECK(c_stats_get(&c).dirty_lines == 0,
          "and marks no line dirty: the clipped-away part is not walked");
    CHECK(memcmp(g_work_a, untouched, LK_COLOR_WORK_BYTES) == 0,
          "and writes no byte of work");
  }

  /* (e) a TEXEL paint resolves only through c_blit: no verb plots it. */
  {
    static const lk_rgba pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
    fresh(&c, g_work_a);
    c_polygon(&c, (const int16_t[6]){40, 40, 200, 60, 120, 200}, 3,
              lk_cpaint_texel(pal, 1, 0, 0));
    CHECK(c_stats_get(&c).touched_pixels == 0, "a TEXEL paint draws no polygon");
  }

  /* (f) a duplicated vertex, and a repeated closing vertex, change no pixel:
   * both are what a real encoder emits. */
  {
    static const int quad4[8] = {30, 30, 210, 40, 200, 200, 40, 190};

    fresh(&c, g_work_a);
    c_polygon(&c, (const int16_t[6]){40, 40, 160, 40, 100, 160}, 3,
              lk_cpaint_solid(ink));
    fresh(&c, g_work_b);
    c_polygon(&c, (const int16_t[8]){40, 40, 160, 40, 160, 40, 100, 160}, 4,
              lk_cpaint_solid(ink));
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "a duplicated vertex adds an edge of zero length and changes no "
          "pixel (and divides by nothing)");
    CHECK(c_stats_get(&c).touched_pixels > 0,
          "the duplicated-vertex case is a non-trivial draw");

    fresh(&c, g_work_a);
    draw_polygon(&c, quad4, 4, lk_cpaint_solid(ink));
    fresh(&c, g_work_b);
    c_polygon(&c, (const int16_t[10]){30, 30, 210, 40, 200, 200, 40, 190, 30,
                                      30},
              5, lk_cpaint_solid(ink));
    CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
          "a repeated closing vertex (the first vertex restated last) changes "
          "no pixel, so an encoder may emit a closed ring");
    CHECK(hash_of(g_work_a) != hash_of(untouched),
          "and that quad is a non-trivial draw (two empty buffers are "
          "identical for the wrong reason)");
  }

  /* (g) a self-intersecting figure: no crash, and the stated non-zero rule.
   * A symmetric bowtie has two lobes with opposite winding, so both are
   * filled; the golden pins exactly that. */
  {
    fresh(&c, g_work_a);
    c_polygon(&c, (const int16_t[8]){40, 40, 160, 160, 160, 40, 40, 160}, 4,
              lk_cpaint_solid(ink));
    CHECK(hash_of(g_work_a) == GOLDEN_BOWTIE,
          "the self-intersecting bowtie matches its committed golden hash");
    CHECK(c_stats_get(&c).touched_pixels == PIXELS_BOWTIE,
          "and covers exactly 7200 pixels: both lobes, each pixel once");
    CHECK(rgb_is(c_get(&c, 50, 60), ink) && rgb_is(c_get(&c, 150, 60), ink),
          "both lobes of the bowtie are filled under the non-zero rule");
    CHECK(!rgb_is(c_get(&c, 100, 60), ink),
          "and the row between the lobes is not filled: the walk does not "
          "leak into its own bounding box");
  }
}

/* ---- 7. the wire is a transport: same bytes as the direct verb -------- */

static void test_wire_equals_direct_verb(void) {
  static const int hexagon[12] = {120, 30, 200, 70, 200, 170,
                                  120, 210, 40, 170, 40, 70};
  uint8_t blob[12 * 4];
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;

  pack_verts(blob, hexagon, 6);

  fresh(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 50U) == GFX_OP_OK,
        "the polygon frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 6U, blob) == GFX_OP_OK, "hexagon emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the polygon frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the polygon frame executes");
  CHECK(result.ops_skipped == 0, "every op in the polygon frame drew");

  fresh(&direct, g_work_b);
  c_clear(&direct, gfx_rgb565_to_rgba(C_BACKDROP));
  draw_polygon(&direct, hexagon, 6,
               lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "polygon on the wire is byte-identical to c_polygon called directly "
        "with the pen's fill colour: the op layer is a transport, not a "
        "second renderer");
  CHECK(result.stats.touched_pixels == c_stats_get(&direct).touched_pixels,
        "the touched-pixel cost is identical either way");
  CHECK(result.stats.dirty_lines == c_stats_get(&direct).dirty_lines,
        "the dirty-line cost is identical either way");
  CHECK(result.stats.gfx_ops == c_stats_get(&direct).gfx_ops,
        "and the draw-call count matches (fill is state, not a draw)");
}

/* ---- 8. determinism --------------------------------------------------- */

static void test_determinism(void) {
  uint8_t blob[10 * 4];
  uint8_t blob3[3 * 4];
  lk_ccanvas a;
  lk_ccanvas b;
  gfx_op_writer w;
  gfx_exec_result result;
  uint64_t hash_a;
  uint64_t hash_b;
  uint64_t empty;

  pack_verts(blob, g_arrow, 5);
  pack_verts(blob3, g_tri, 3);

  memset(g_work_a, 0, LK_COLOR_WORK_BYTES);
  empty = hash_of(g_work_a);

  fresh(&a, g_work_a);
  fresh(&b, g_work_b);

  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 51U) == GFX_OP_OK,
        "the determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 5U, blob) == GFX_OP_OK, "arrowhead emitted");
  CHECK(gfx_emit_polygon(&w, 3U, blob3) == GFX_OP_OK, "second draw emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the determinism frame closes");
  result = gfx_exec_frame(&a, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the first run executes");
  CHECK(result.stats.touched_pixels > 0,
        "the first run drew something (a hash of two empty buffers proves "
        "nothing)");
  hash_a = hash_of(g_work_a);
  CHECK(hash_a != empty, "and the hash is not the empty-canvas one");

  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 51U) == GFX_OP_OK,
        "the second determinism frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 5U, blob) == GFX_OP_OK, "arrowhead emitted");
  CHECK(gfx_emit_polygon(&w, 3U, blob3) == GFX_OP_OK, "second draw emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the second determinism frame closes");
  result = gfx_exec_frame(&b, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the second run executes");
  hash_b = hash_of(g_work_b);

  CHECK(hash_a == hash_b,
        "the same polygon op sequence twice produces the same frame hash");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "... and the same bytes, not merely the same hash");
}

/* ---- 9. a golden frame for a shape a designer would draw -------------- */

static void test_designer_shape(void) {
  /* A chevron banner: the six-vertex shape a menu arrow is, filled through the
   * wire with the pen on the panel's own clear. */
  static const int chevron[12] = {30, 60, 210, 60, 210, 150,
                                  120, 200, 30, 150, 30, 60};
  uint8_t blob[12 * 4];
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  const lk_rgba green = gfx_rgb565_to_rgba(C_GREEN);
  const lk_rgba backdrop = gfx_rgb565_to_rgba(C_BACKDROP);

  pack_verts(blob, chevron, 6);

  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 52U) == GFX_OP_OK,
        "the chevron frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  CHECK(gfx_emit_polygon(&w, 6U, blob) == GFX_OP_OK, "chevron emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the chevron frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the chevron frame executes");
  CHECK(result.ops_skipped == 0, "and nothing was refused");

  CHECK(hash_of(g_work_a) == GOLDEN_CHEVRON,
        "the chevron banner matches its committed golden hash");
  CHECK(result.stats.touched_pixels == PIXELS_CHEVRON,
        "and the frame touches exactly 66013 pixels: the clear's 45223 plus "
        "the chevron's own 20790");
  CHECK(result.stats.dirty_lines == DIRTY_CHEVRON,
        "and all 240 gate lines are dirty: the clear dirties every line, the "
        "chevron's own 140 included");
  CHECK(rgb_is(c_get(&c, 120, 60), green),
        "the chevron's top edge row is filled");
  CHECK(rgb_is(c_get(&c, 120, 170), green),
        "and the point of the chevron is filled");
  CHECK(rgb_is(c_get(&c, 40, 190), backdrop),
        "while beside the point the backdrop shows: the chevron is a shape, "
        "not a bounding box");
  CHECK(rgb_is(c_get(&c, 120, 30), backdrop),
        "and inside the aperture the frame's clear is untouched above the "
        "chevron");
}

int main(void) {
  test_wire_row();
  test_closed_decoder_uses_the_count();
  test_triangle_parity();
  test_quad_parity();
  test_concave();
  test_nonzero_winding();
  test_fill_pen();
  test_bounds_and_refusals();
  test_wire_equals_direct_verb();
  test_determinism();
  test_designer_shape();

  return gate_finish("polygon-scanline-fill");
}
