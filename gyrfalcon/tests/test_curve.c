/* test_curve.c — gate `curve-tessellation` (wire opcode 79).
 *
 * Claims gated here, quoted from ops/ops.json `curve`, `no_fill`, `fill` and
 * include/gyrfalcon_color.h's curve block:
 *
 *  1. THE WIRE ROW. "ONE op carrying CONTROL POINTS and a flatness tolerance,
 *     which the ENGINE tessellates into vertices and fills through the polygon
 *     primitive at opcode 78" — the generated row is opcode 79, four one-byte
 *     fields (kind, closed, tol, count) and NO colour, the blob is the u8 count
 *     times 4 bytes, and the layout arithmetic is 4 + 4*count. Because the wire
 *     is a CLOSED decoder, a frame whose count promises more points than it
 *     carries is MALFORMED and paints nothing: the executor reads the declared
 *     count, it never assumes a size.
 *
 *  2. (a) DETERMINISM, the hard requirement. "the same control points produce
 *     the same vertex sequence byte for byte on every run and every machine" —
 *     the same arguments are tessellated twice and the two VERTEX BUFFERS are
 *     compared with memcmp, for all three kinds, open and closed, at two
 *     tolerances; and the same op sequence twice gives the same frame bytes and
 *     the same frame hash.
 *
 *  3. (b) A STRAIGHT CURVE IS ITS ENDPOINTS. A cubic whose four control points
 *     are collinear flattens to EXACTLY its two endpoints — no intermediate
 *     vertex, cross-product zero for every emitted vertex — and the filled
 *     result is byte-identical to filling the polygon of those two endpoints.
 *     (A filled chord has no interior, so both draw nothing; the vertex
 *     assertion is what catches a tessellator that wanders, and a curved
 *     control point is the negative control that proves the comparison is not
 *     vacuous.) This is the deliverable that pins "flat means FLAT": a
 *     tessellator that subdivides anyway still draws the same pixels here but
 *     fails the vertex sequence, which is the earlier, louder failure.
 *
 *  4. (c) THE FLATNESS BOUND, MEASURED INDEPENDENTLY. "tol px for the exact
 *     sub-chord polyline and tol + 1 px for the drawn one" — a tightly curved
 *     bezier is flattened at tol = 1 and every point of the TRUE curve (sampled
 *     at 2001 parameters with the Bernstein form evaluated exactly in 64-bit
 *     and rounded to 1/16 px — this file's own arithmetic, NOT a call into the
 *     code under test) is checked to lie within tol + 1 of the emitted
 *     polyline, by an exact integer point-to-segment test. The same shape is
 *     also flattened at tol = 8: it must use FEWER vertices and its measured
 *     deviation must be LARGER, and still inside that looser bound — so the
 *     measurement is sensitive to the tolerance rather than a constant that
 *     happens to be small.
 *
 *  5. BOUNDS, COUNTED AND NAMED. The vertex cap is the polygon's own ceiling
 *     (the u8 count's whole domain): a curve needing exactly it is drawn, one
 *     needing one more is REFUSED (0 vertices returned, never a truncated
 *     list), and at the wire boundary a curve whose flattening needs more than
 *     255 vertices is a counted, named skip with no pixel moved. Likewise a
 *     zero tolerance, an out-of-enum kind, a `closed` value outside 0/1, a
 *     point outside C_CURVE_MAX_COORD, a count that is not 1 + 3k for the
 *     bezier chain, and a curve whose points are all coincident all draw
 *     nothing and each names its own reason.
 *
 *  6. (e) THE FILL PEN. The row carries no colour: with the fill off the op
 *     draws NOTHING, leaves the canvas byte-identical to its clear, skips
 *     exactly one op and NAMES it (ops.json `no_fill`, `curve`); with the fill
 *     on it paints the pen's colour. It never borrows the stroke colour.
 *
 *  7. THE OP LAYER IS A TRANSPORT. A wire frame (clear + fill + curve) is
 *     byte-identical to c_clear + c_curve called directly with the pen's
 *     colour, cost record included: the curve is geometry feeding the polygon,
 *     so the frame's gfx_ops count is the same as the direct path's.
 *
 *  8. GOLDEN FRAMES for three shapes a designer would draw — a closed
 *     catmull-rom leaf, an open bspline wave and a two-segment bezier blob —
 *     pinned by work-buffer hash and by exact accepted-pixel count.
 *
 * The golden hashes below are work-buffer FNV-1a (gfx_hash_frame), the same
 * measure tests/test_prims.c, test_ellipse.c and test_polygon.c pin — NOT a
 * quantised panel frame, so no committed golden in colour-goldens moves or can
 * move because of this file. A moved value here is a changed TESSELLATOR (a
 * deliberate version bump), never a test fix (kin-engines/docs/VERSIONING.md).
 *
 * Hosted test code: stdio is allowed here and nowhere in src/. No float, no
 * heap, no RNG, no clock — the independent evaluation of the curve is exact
 * integer arithmetic in 1/16 px, not a floating-point reference.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

#define FRAME_CAP 2048

/* The independent measurement's lattice: 1/16 px, so a sampled point's own
 * rounding is at most 1/32 px — negligible against a 1 px bound. */
#define SUB 16

static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_frame_b[FRAME_CAP];

/* The wire's own colour packing; 0x07E0 is pure green in RGB565. */
#define C_WHITE 0xFFFFU
#define C_RED 0xF800U
#define C_GREEN 0x07E0U
#define C_BLUE 0x001FU
#define C_BACKDROP 0x8410U /* mid grey: neither a curve colour nor the clear */

/* Committed goldens. A moved value is a changed tessellator, never a test fix
 * (kin-engines/docs/VERSIONING.md). Filled in from a measured run. */
#define GOLDEN_LEAF 0x3bf7b49690c0a5cfULL /* closed catmull-rom leaf, tol 1   */
#define GOLDEN_WAVE 0x9102ec211702bac8ULL /* open bspline wave, tol 1        */
#define GOLDEN_BLOB 0xfc992fb03797883fULL /* two-segment bezier blob, tol 2  */
/* Frame statistics: the clear alone is 45223 pixels on all 240 lines (the
 * round aperture removes the corners), so each pair is the clear plus the
 * curve's own accepted pixels. Exact counts, not thresholds. */
#define PIXELS_LEAF 61289
#define PIXELS_WAVE 50184
#define PIXELS_BLOB 61039
#define DIRTY_LEAF 240
#define DIRTY_WAVE 240
#define DIRTY_BLOB 240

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
static void pack_pts(uint8_t *out, const int *pts, int count) {
  int i;
  for (i = 0; i < count; i++) {
    gfxi_put_i16(out + 4 * i, (int16_t)pts[2 * i]);
    gfxi_put_i16(out + 4 * i + 2, (int16_t)pts[2 * i + 1]);
  }
}

/* Tessellate from an int point list (every shape in this file fits the i16
 * wire, so the test's coordinates and the wire's are the same numbers). */
static c_curve_result tessellate(int kind, const int *pts, int count, int tol,
                                 int closed, int16_t *out, int cap) {
  int16_t in[2 * C_CURVE_MAX_POINTS];
  int i;
  for (i = 0; i < count; i++) {
    in[2 * i] = (int16_t)pts[2 * i];
    in[2 * i + 1] = (int16_t)pts[2 * i + 1];
  }
  return c_curve_tessellate(kind, in, count, tol, closed, out, cap);
}

/* ---- 0. the wire row exists, is a blob, and is drawable ---------------- */

static void test_wire_row(void) {
  const gfx_op_layout *layout = gfx_op_layout_find((uint8_t)GFX_OP_CURVE);

  CHECK((unsigned)GFX_OP_CURVE == 79U, "curve is wire opcode 79");
  CHECK(layout != NULL, "the generated layout table carries the curve row");
  if (layout == NULL) {
    return;
  }
  CHECK((unsigned)GFX_OP_CURVE_PAYLOAD == 4U,
        "the row is FOUR bytes - kind, closed, tol, count - and NO colour: a "
        "curve that took its own colour would leave the pen's fill unused and "
        "would be a legacy-style op wearing a new opcode");
  CHECK((unsigned)GFX_OP_CURVE_KIND_OFF == 0U &&
            (unsigned)GFX_OP_CURVE_CLOSED_OFF == 1U &&
            (unsigned)GFX_OP_CURVE_TOL_OFF == 2U &&
            (unsigned)GFX_OP_CURVE_COUNT_OFF == 3U,
        "the decoder's field offsets follow the table (kind, closed, tol, "
        "count)");
  CHECK(layout->blob == (uint8_t)GFX_BLOB_LEN8,
        "the blob length is the u8 count field, not a constant size");
  CHECK(layout->unit == 4U,
        "the blob unit is 4: one point is i16 x + i16 y, so the decoder "
        "computes the payload size without decoding a point");
  CHECK((unsigned)C_CURVE_MAX_POINTS == 255U,
        "the point ceiling is the u8 count's whole domain: no point list the "
        "wire can express is truncated");
  CHECK((unsigned)C_CURVE_MAX_VERTICES == (unsigned)C_POLY_MAX_VERTICES,
        "the TESSELLATOR's vertex ceiling IS the polygon's: its output is a "
        "polygon vertex list, so a longer one is a shape neither verb fills");
  CHECK((unsigned)C_CURVE_BEZIER == 0U &&
            (unsigned)C_CURVE_CATMULL_ROM == 1U &&
            (unsigned)C_CURVE_BSPLINE == 2U,
        "the kind enum is bounded at three: 0 bezier, 1 catmull-rom, 2 bspline");
  CHECK((unsigned)C_CURVE_OPEN == 0U && (unsigned)C_CURVE_CLOSED == 1U,
        "closed is a two-value enum, not a flag");

  CHECK(gfx_op_supported((uint8_t)GFX_OP_CURVE) == 1,
        "the executor classifies curve as SUPPORTED: the verb is wired");
  CHECK(gfx_op_unsupported_reason((uint8_t)GFX_OP_CURVE) == NULL,
        "a supported opcode carries no reason string");

  /* The layout arithmetic the executor relies on: fixed + count * 4. */
  {
    static uint8_t probe[64];
    memset(probe, 0, sizeof(probe));
    probe[GFX_OP_CURVE_COUNT_OFF] = 4U;
    CHECK(gfx_op_payload_size(layout, probe, sizeof(probe)) ==
              (size_t)GFX_OP_CURVE_PAYLOAD + 4U * 4U,
          "a curve payload is 4 + count*4 bytes: one cubic is 20 bytes");
    memset(probe, 0, sizeof(probe));
    probe[GFX_OP_CURVE_COUNT_OFF] = 0U;
    CHECK(gfx_op_payload_size(layout, probe, sizeof(probe)) ==
              (size_t)GFX_OP_CURVE_PAYLOAD,
          "a zero-count curve carries four bytes and no points");
  }
}

/* ---- 0b. the closed wire reads the count, not a fixed size ------------ */

/* A frame by hand: header, FILL, one curve with `promised` in the count field
 * and `carried` points actually present, END_FRAME + CRC. */
static size_t raw_curve_frame(uint8_t *out, uint8_t promised, int carried) {
  static const int pts[8] = {20, 200, 30, 20, 210, 220, 210, 40};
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
  out[k++] = (uint8_t)GFX_OP_CURVE;
  out[k++] = (uint8_t)C_CURVE_BEZIER;
  out[k++] = (uint8_t)C_CURVE_OPEN;
  out[k++] = 1U; /* tol */
  out[k++] = promised;
  pack_pts(blob, pts, carried);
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

  /* Honest frame: count 4, four points present. It draws. */
  len = raw_curve_frame(g_frame, 4U, 4);
  fresh(&c, g_work_a);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the honest hand-built curve frame runs");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 0,
        "the fill and the honest curve both drew");
  CHECK(result.stats.touched_pixels > 0, "and the curve reached pixels");
  CHECK(memcmp(g_work_a, blank, LK_COLOR_WORK_BYTES) != 0,
        "so the honest frame is visibly different from an untouched canvas");

  /* Same shape, count 6, only four points present. */
  len = raw_curve_frame(g_frame, 6U, 4);
  fresh(&c, g_work_a);
  c_clear(&c, gfx_rgb565_to_rgba(C_BACKDROP));
  memcpy(before, g_work_a, LK_COLOR_WORK_BYTES);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_MALFORMED,
        "a curve count that promises more points than the frame carries is "
        "MALFORMED: the payload size comes from the count field, so a closed "
        "decoder cannot silently draw a short blob");
  CHECK(result.opcode == (uint8_t)GFX_OP_CURVE,
        "and the rejection names the curve opcode");
  CHECK(memcmp(g_work_a, before, LK_COLOR_WORK_BYTES) == 0,
        "and the rejected frame moved no pixel, not even the fill ahead of it");
}

/* ---- 1. (a) the vertex sequence is a pure function of its input ------- */

static void test_vertex_determinism(void) {
  /* One point list per kind, all with a real shape (not collinear) so a
   * wandering or stateful tessellator has somewhere to wander to. */
  static const int chain[8] = {20, 200, 30, 20, 210, 220, 210, 40};
  static const int anchors[12] = {60, 120, 90, 50, 160, 40, 190, 110, 140, 190,
                                  80, 180};
  static int16_t a[2 * C_CURVE_MAX_VERTICES];
  static int16_t b[2 * C_CURVE_MAX_VERTICES];
  static const int tols[2] = {1, 4};
  int t;
  int closed;

  for (t = 0; t < 2; t++) {
    for (closed = 0; closed <= 1; closed++) {
      c_curve_result ra;
      c_curve_result rb;
      int kind;

      /* The bezier chain is open by construction, so only the two anchor kinds
       * take the closed axis. */
      for (kind = 0; kind <= 2; kind++) {
        const int *pts = (kind == C_CURVE_BEZIER) ? chain : anchors;
        int count = (kind == C_CURVE_BEZIER) ? 4 : 6;
        int cl = (kind == C_CURVE_BEZIER) ? C_CURVE_OPEN : closed;

        memset(a, 0, sizeof(a));
        memset(b, 0, sizeof(b));
        ra = tessellate(kind, pts, count, tols[t], cl, a,
                        (int)C_CURVE_MAX_VERTICES);
        /* Scribble over the second buffer so "identical" cannot be an artefact
         * of two zeroed arrays. */
        memset(b, 0x7F, sizeof(b));
        rb = tessellate(kind, pts, count, tols[t], cl, b,
                        (int)C_CURVE_MAX_VERTICES);

        CHECK(ra.vertices > 0,
              "the determinism shape is a real curve (a comparison of two "
              "refusals would prove nothing)");
        CHECK(ra.vertices == rb.vertices,
              "the same control points twice produce the same vertex COUNT");
        CHECK(ra.reason == NULL && rb.reason == NULL,
              "and both are draws, not refusals");
        if (ra.vertices > 0 && ra.vertices == rb.vertices) {
          CHECK(memcmp(a, b, (size_t)ra.vertices * 4U) == 0,
                "and the same vertex sequence BYTE FOR BYTE: no float, no "
                "division that rounds and no state in the tessellation path");
        }
      }
    }
  }
}

/* ---- 2. (b) a straight curve IS the polygon of its endpoints ---------- */

/* cross2 of (b - a) x (p - a) in doubled area, the collinearity test. */
static long cruciform(const int *pts, int i, int j, int k) {
  long ux = (long)pts[2 * i] - (long)pts[2 * j];
  long uy = (long)pts[2 * i + 1] - (long)pts[2 * j + 1];
  long vx = (long)pts[2 * k] - (long)pts[2 * j];
  long vy = (long)pts[2 * k + 1] - (long)pts[2 * j + 1];
  return ux * vy - uy * vx;
}

static void test_straight_line_is_its_endpoints(void) {
  /* All four control points collinear, with P1 and P2 strictly INSIDE the
   * chord so even a line metric would call it flat: the tessellator must emit
   * nothing between the ends. */
  static const int straight[8] = {20, 40, 80, 40, 150, 40, 200, 40};
  /* The same chord bent upwards: the negative control. */
  static const int bent[8] = {20, 40, 80, 20, 150, 20, 200, 40};
  static int16_t out[2 * C_CURVE_MAX_VERTICES];
  c_curve_result r;
  lk_ccanvas via_curve;
  lk_ccanvas via_poly;
  const lk_rgba ink = gfx_rgb565_to_rgba(C_GREEN);
  int16_t ends[4];
  int16_t in[8];
  int k;

  for (k = 0; k < 8; k++) {
    in[k] = (int16_t)straight[k];
  }
  r = tessellate(C_CURVE_BEZIER, straight, 4, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 2,
        "a collinear cubic flattens to EXACTLY two vertices - its endpoints - "
        "and never to a chain of collinear ones (a tessellator that wanders "
        "lands here first)");
  CHECK(r.reason != NULL,
        "and two vertices is not a fillable shape, so it says so by name");
  if (r.vertices == 2) {
    CHECK(out[0] == 20 && out[1] == 40,
          "the first vertex is the control point P0, exactly");
    CHECK(out[2] == 200 && out[3] == 40,
          "the last vertex is the control point P3, exactly");
  }
  /* Every emitted vertex, if any, is exactly on the chord: the wandering test
   * stated independently of the vertex count. */
  for (k = 0; k < r.vertices; k++) {
    int v[6];
    v[0] = out[2 * k];
    v[1] = out[2 * k + 1];
    v[2] = straight[0];
    v[3] = straight[1];
    v[4] = straight[6];
    v[5] = straight[7];
    CHECK(cruciform(v, 0, 1, 2) == 0,
          "every emitted vertex lies exactly on the chord: flattening a "
          "straight cubic introduces no wobble at all");
  }

  /* The filled frames: the curve's output and the polygon of its two ends.
   * Both have no interior, so both paint nothing - the claim is that the two
   * frames are the same, and the bent control below shows the equality is not
   * "this tessellator always draws nothing". */
  ends[0] = 20;
  ends[1] = 40;
  ends[2] = 200;
  ends[3] = 40;
  fresh(&via_curve, g_work_a);
  c_curve(&via_curve, C_CURVE_BEZIER, in, 4, 1, C_CURVE_OPEN,
          lk_cpaint_solid(ink));
  fresh(&via_poly, g_work_b);
  c_polygon(&via_poly, ends, 2, lk_cpaint_solid(ink));

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a straight curve fills BYTE-IDENTICALLY to the polygon of its two "
        "endpoints");
  CHECK(c_stats_get(&via_curve).touched_pixels ==
            c_stats_get(&via_poly).touched_pixels,
        "and both accept the same number of pixels");
  CHECK(c_stats_get(&via_curve).touched_pixels == 0,
        "which is none: a filled chord has no interior, on both paths");

  /* The negative control: bend the same chord and the frames must differ. */
  for (k = 0; k < 8; k++) {
    in[k] = (int16_t)bent[k];
  }
  fresh(&via_curve, g_work_b);
  c_curve(&via_curve, C_CURVE_BEZIER, in, 4, 1, C_CURVE_OPEN,
          lk_cpaint_solid(ink));
  CHECK(c_stats_get(&via_curve).touched_pixels > 0,
        "the same control polygon with ONE control point moved off the chord "
        "fills pixels, so the equality above is not vacuous");
  CHECK(memcmp(g_work_b, g_work_a, LK_COLOR_WORK_BYTES) != 0,
        "and its frame differs from the straight one");
}

/* ---- 3. (c) the drawn polyline stays within the stated bound ---------- */

static int64_t div_round(int64_t num, int64_t den) {
  if (num >= 0) {
    return (num + den / 2) / den;
  }
  return -((-num + den / 2) / den);
}

/* One point of the TRUE cubic at t = i/n, in 1/16 px, from the Bernstein form
 * evaluated exactly in 64 bits. This is the test's own evaluation: it does not
 * call the tessellator, and it uses a different parameterisation (uniform
 * Bernstein weights rather than de Casteljau halves). */
static void true_point(const int *p, int i, int n, int64_t *x16,
                       int64_t *y16) {
  int64_t m = n - i;
  int64_t w0 = m * m * m;
  int64_t w1 = 3 * m * m * i;
  int64_t w2 = 3 * m * i * i;
  int64_t w3 = (int64_t)i * i * i;
  int64_t den = (int64_t)n * n * n;
  int64_t nx = w0 * p[0] + w1 * p[2] + w2 * p[4] + w3 * p[6];
  int64_t ny = w0 * p[1] + w1 * p[3] + w2 * p[5] + w3 * p[7];
  *x16 = div_round(nx * SUB, den);
  *y16 = div_round(ny * SUB, den);
}

/* 1 when q is within the squared limit of the segment a-b, exactly. Same
 * geometry as any point-to-segment test, written here so the measurement never
 * runs through the code it is measuring. */
static int within_segment(int64_t qx, int64_t qy, int64_t ax, int64_t ay,
                          int64_t bx, int64_t by, int64_t lim2) {
  int64_t ux = bx - ax;
  int64_t uy = by - ay;
  int64_t qx0 = qx - ax;
  int64_t qy0 = qy - ay;
  int64_t u2 = ux * ux + uy * uy;

  if (u2 == 0) {
    return (qx0 * qx0 + qy0 * qy0) <= lim2;
  }
  if (ux * qx0 + uy * qy0 <= 0) {
    return (qx0 * qx0 + qy0 * qy0) <= lim2;
  }
  if (ux * qx0 + uy * qy0 >= u2) {
    int64_t rx = qx - bx;
    int64_t ry = qy - by;
    return (rx * rx + ry * ry) <= lim2;
  }
  {
    int64_t cr = ux * qy0 - uy * qx0;
    return cr * cr <= lim2 * u2;
  }
}

/* Squared distance from q to the nearest emitted segment, capped at `lim2`
 * (the return value is min(dist2, lim2) so the accumulator cannot overflow). */
static int64_t nearest_segment2(const int16_t *xy, int n, int64_t qx,
                                int64_t qy, int64_t lim2) {
  int64_t best = lim2;
  int i;
  /* The open polyline the curve emits: n - 1 edges. (The fill closes the last
   * vertex back to the first, but that closing edge is not part of the
   * tessellation and is not what the bound is about.) */
  for (i = 0; i + 1 < n; i++) {
    int64_t ax = (int64_t)xy[2 * i] * SUB;
    int64_t ay = (int64_t)xy[2 * i + 1] * SUB;
    int64_t bx = (int64_t)xy[2 * i + 2] * SUB;
    int64_t by = (int64_t)xy[2 * i + 3] * SUB;
    if (within_segment(qx, qy, ax, ay, bx, by, best) != 0) {
      /* Bisect on the LIMIT to recover the exact squared distance: the
       * predicate is monotone in it, so this lands on the integer squared
       * distance without a square root and without floating point. */
      int64_t lo = 0;
      int64_t hi = best;
      while (lo < hi) {
        int64_t mid = lo + (hi - lo) / 2;
        if (within_segment(qx, qy, ax, ay, bx, by, mid) != 0) {
          hi = mid;
        } else {
          lo = mid + 1;
        }
      }
      best = lo;
    }
  }
  return best;
}

/* The measured maximum deviation, in 1/16 px, of the TRUE curve (sampled at
 * `samples` + 1 parameters) from the emitted polyline. */
static int64_t measured_deviation(const int *p, const int16_t *xy, int n,
                                  int samples) {
  int64_t lim2 = (int64_t)4096 * 4096; /* 256 px: an upper bound on any error */
  int64_t worst = 0;
  int i;

  for (i = 0; i <= samples; i++) {
    int64_t qx;
    int64_t qy;
    int64_t d2;
    true_point(p, i, samples, &qx, &qy);
    d2 = nearest_segment2(xy, n, qx, qy, lim2);
    if (d2 > worst) {
      worst = d2;
    }
  }
  return worst;
}

/* Integer ceiling of the integer square root, so a squared distance reads as a
 * distance in 1/16 px without any floating point. */
static int64_t isqrt64(int64_t v) {
  int64_t r = 0;
  int64_t bit = (int64_t)1 << 62;
  while (bit > v) {
    bit >>= 2;
  }
  while (bit != 0) {
    if (v >= r + bit) {
      v -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  return r;
}

static void test_flatness_bound(void) {
  /* One tightly curved cubic: an S whose handles pull it well off the chord,
   * so the polyline is only right if the subdivision is driven by the
   * tolerance. */
  static const int tight[8] = {100, 60, 180, 100, 60, 140, 140, 180};
  static int16_t fine[2 * C_CURVE_MAX_VERTICES];
  static int16_t coarse[2 * C_CURVE_MAX_VERTICES];
  static int16_t crude[2 * C_CURVE_MAX_VERTICES];
  c_curve_result rf;
  c_curve_result rc;
  c_curve_result rr;
  int64_t dev_fine;
  int64_t dev_coarse;
  int64_t dev_crude;
  int64_t limit;

  rf = tessellate(C_CURVE_BEZIER, tight, 4, 1, C_CURVE_OPEN, fine,
                  (int)C_CURVE_MAX_VERTICES);
  CHECK(rf.vertices > 20,
        "a tightly curved cubic at tol = 1 subdivides into a real polyline "
        "(more than 20 vertices), so the bound below is not measured against "
        "the chord");
  CHECK(rf.reason == NULL, "and it is a draw, not a refusal");

  /* THE STATED BOUND: tol + 1 px for the DRAWN polyline (tol px for the exact
   * sub-chord polyline, plus at most sqrt(2)/2 px for rounding each vertex to
   * a pixel centre). Measured against this file's own Bernstein evaluation of
   * the curve, sampled 2000 ways and rounded to 1/16 px. */
  limit = (int64_t)(1 + 1) * SUB;
  dev_fine = measured_deviation(tight, fine, rf.vertices, 2000);
  if (dev_fine > limit * limit) {
    printf("  measured deviation %lld/%d px at tol=1 (limit %d px)\n",
           (long long)isqrt64(dev_fine), SUB, 2);
  }
  CHECK(dev_fine <= limit * limit,
        "every point of the TRUE curve is within tol + 1 px of the emitted "
        "polyline at tol = 1: the flatness metric really does bound the "
        "distance from the curve to the edge it becomes");

  /* The tolerance DRIVES the subdivision: a looser bound must buy fewer
   * vertices and a measurably larger (but still in-bound) deviation. */
  rc = tessellate(C_CURVE_BEZIER, tight, 4, 8, C_CURVE_OPEN, coarse,
                  (int)C_CURVE_MAX_VERTICES);
  CHECK(rc.vertices > 0 && rc.vertices < rf.vertices,
        "tol = 8 uses FEWER vertices than tol = 1: the tolerance drives the "
        "subdivision rather than being carried and ignored");
  dev_coarse = measured_deviation(tight, coarse, rc.vertices, 2000);
  limit = (int64_t)(8 + 1) * SUB;
  if (dev_coarse > limit * limit) {
    printf("  measured deviation %lld/%d px at tol=8 (limit %d px)\n",
           (long long)isqrt64(dev_coarse), SUB, 9);
  }
  CHECK(dev_coarse <= limit * limit,
        "and the coarse polyline is still within ITS stated bound (tol + 1)");
  CHECK(dev_coarse > dev_fine,
        "and its deviation is measurably larger than the fine one's, so the "
        "measurement is sensitive rather than a small constant");

  /* POSITIVE CONTROL: the same measurement, on the same shape, detecting a
   * polyline that IS too coarse. A tolerance of 32 flattens the same cubic
   * sixteen times looser (two levels of the 4x-per-level metric), and its
   * measured deviation must then EXCEED the tol = 1 bound — which is what
   * proves the two assertions above are a measurement and not a constant that
   * happens to be small.
   *
   * Note what this control has to be, and why: the metric measures control
   * points against the chord SEGMENT, which is conservative by roughly 4x
   * against the curve's own distance to that chord, so a polyline that meets
   * tol = 1 is far finer than the drawn pixels can show — its measured
   * deviation is dominated by the documented half-pixel vertex rounding
   * (~0.5 px), not by the subdivision. One level of loosening is therefore
   * invisible in this measurement by construction; two are not, and the
   * cap and golden checks catch one level immediately. */
  rr = tessellate(C_CURVE_BEZIER, tight, 4, 32, C_CURVE_OPEN, crude,
                  (int)C_CURVE_MAX_VERTICES);
  CHECK(rr.vertices > 0 && rr.vertices < rc.vertices,
        "tol = 32 uses fewer vertices again");
  dev_crude = measured_deviation(tight, crude, rr.vertices, 2000);
  CHECK(dev_crude > (int64_t)(1 + 1) * SUB * (int64_t)(1 + 1) * SUB,
        "and a sixteen-times coarser flattening of the SAME shape EXCEEDS the "
        "tol = 1 bound: the bound check above can fail, so it is a check");
  CHECK(dev_crude <= (int64_t)(32 + 1) * SUB * (int64_t)(32 + 1) * SUB,
        "while still satisfying its own, looser, stated bound");
}

/* ---- 4. the vertex cap refuses WHOLE, never truncates ----------------- */

static void test_vertex_cap(void) {
  /* A chain of FIVE strong cubics at tol = 1: well over 255 edges in total
   * (each curl needs ~64), and only 16 control points, so the POINT field is
   * comfortably inside its own u8 bound while the VERTEX output is not. */
  static const int long_chain[32] = {
      10,  200, 2,   30,  70,  10,  80,  190, 90,  10,  150, 190, 160, 20,
      170, 190, 230, 10,  230, 200, 150, 230, 60,  230, 20,  220, 5,   150,
      5,   60,  10,  200};
  static const int chain_points = 16;
  static int16_t out[2 * C_CURVE_MAX_VERTICES];
  static int16_t tiny[2 * C_CURVE_MAX_VERTICES];
  c_curve_result r;
  c_curve_result r_exact;
  c_curve_result r_short;
  int need;

  r = tessellate(C_CURVE_BEZIER, long_chain, chain_points, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0,
        "a curve whose flattening needs more than the polygon's 255 vertices "
        "is REFUSED: 0 vertices returned, never the first 255");
  CHECK(r.reason != NULL && r.reason[0] != '\0',
        "and the refusal is named - it does not look like a shape with no "
        "interior");

  /* The same chain at a tolerance that fits, to get the exact boundary. */
  r_exact = tessellate(C_CURVE_BEZIER, long_chain, chain_points, 40, C_CURVE_OPEN, out,
                       (int)C_CURVE_MAX_VERTICES);
  CHECK(r_exact.vertices >= 3 && r_exact.reason == NULL,
        "the same chain at tol = 40 flattens to a list the polygon takes");
  need = r_exact.vertices;

  /* The boundary, exactly: a cap equal to what the shape needs DRAWS it; one
   * vertex less is refused whole. */
  r_short = tessellate(C_CURVE_BEZIER, long_chain, chain_points, 40, C_CURVE_OPEN, tiny,
                       need - 1);
  CHECK(r_short.vertices == 0 && r_short.reason != NULL,
        "one vertex below what the shape needs is a refusal, not a truncated "
        "list: the cap is a bound, not a budget");
  r_exact = tessellate(C_CURVE_BEZIER, long_chain, chain_points, 40, C_CURVE_OPEN, tiny,
                       need);
  CHECK(r_exact.vertices == need,
        "and a cap of exactly that many vertices draws the whole shape: the "
        "cap's boundary is inclusive, which is what makes it a bound rather "
        "than an off-by-one");

  /* Through the wire: the same refusal is a counted, named skip with no pixel
   * moved. This is the u8 boundary the op actually faces. */
  {
    lk_ccanvas c;
    gfx_op_writer w;
    gfx_exec_result result;
    static uint8_t clear_only[LK_COLOR_WORK_BYTES];
    uint8_t blob[64];

    fresh(&c, g_work_b);
    CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 51U) == GFX_OP_OK,
          "the clear-only reference frame opens");
    CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only frame closes");
    result = gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w));
    CHECK(result.status == GFX_EXEC_OK, "the clear-only frame executes");
    memcpy(clear_only, g_work_b, LK_COLOR_WORK_BYTES);

    fresh(&c, g_work_a);
    CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 52U) == GFX_OP_OK,
          "the over-cap curve frame opens");
    CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
    pack_pts(blob, long_chain, chain_points);
    CHECK(gfx_emit_curve(&w, (uint8_t)C_CURVE_BEZIER, (uint8_t)C_CURVE_OPEN,
                         1U, (uint8_t)chain_points, blob) == GFX_OP_OK,
          "the over-cap curve emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the over-cap frame closes");
    result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
    CHECK(result.status == GFX_EXEC_OK, "the over-cap frame still executes");
    CHECK(result.ops_skipped == 1,
          "the curve is a counted skip, not a partial draw");
    CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_CURVE,
          "the skip NAMES the curve opcode");
    CHECK(result.first_skipped_reason != NULL &&
              strstr(result.first_skipped_reason, "C_POLY_MAX_VERTICES") !=
                  NULL,
          "and its reason names the vertex ceiling, so a producer learns "
          "WHICH bound it hit");
    CHECK(memcmp(g_work_a, clear_only, LK_COLOR_WORK_BYTES) == 0,
          "and not one pixel moved: a refused emission is refused WHOLE");
  }
}

/* ---- 5. the refusals, each counted and named -------------------------- */

static void test_named_refusals(void) {
  static int16_t out[2 * C_CURVE_MAX_VERTICES];
  static const int line[16] = {10,  10,  60,  10,  120, 10,  200, 10,
                               200, 10,  150, 10,  80,  10,  10,  10};
  static const int coincident[8] = {50, 50, 50, 50, 50, 50, 50, 50};
  static const int anchors[6] = {20, 20, 120, 40, 220, 20};
  static const int far[8] = {10, 10, 5000, 5000, 10, 200, 200, 10};
  c_curve_result r;

  r = tessellate(C_CURVE_BEZIER, line, 4, 0, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a flatness tolerance of 0 draws nothing and is NAMED: clamped "
        "silently to 1 it would be a hidden default, and 0 is unattainable on "
        "the integer lattice");

  r = tessellate((int)42, line, 4, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a kind outside 0..2 draws nothing and is NAMED: the enum is bounded, "
        "not an unknown curve drawn as something else");

  r = tessellate(C_CURVE_CATMULL_ROM, anchors, 3, 1, (int)7, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a closed value outside 0/1 draws nothing and is NAMED");

  r = tessellate(C_CURVE_BEZIER, line, 4, 1, C_CURVE_CLOSED, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a bezier CHAIN with closed = 1 is refused rather than silently "
        "ignored: a control-point chain is open by construction");

  r = tessellate(C_CURVE_BEZIER, line, 3, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a bezier chain with fewer than 4 control points draws nothing");

  r = tessellate(C_CURVE_BEZIER, line, 6, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a bezier count that is not 1 + 3k draws nothing (a chain whose last "
        "segment is missing two handles is not a curve the caller described)");

  r = tessellate(C_CURVE_CATMULL_ROM, anchors, 1, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "an anchor kind with one point draws nothing: fewer than 2 yields no "
        "segment");

  r = tessellate(C_CURVE_BEZIER, far, 4, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a control point outside +/-C_CURVE_MAX_COORD is refused WHOLE, which "
        "is the bound that keeps every product inside 64 bits");

  /* A degenerate curve: every point coincident. It flattens to one vertex, so
   * there is no interior - named, not silent. */
  r = tessellate(C_CURVE_BEZIER, coincident, 4, 1, C_CURVE_OPEN, out,
                 (int)C_CURVE_MAX_VERTICES);
  CHECK(r.vertices == 1,
        "a curve whose points are all coincident flattens to ONE vertex - the "
        "consecutive-duplicate rule collapses the whole thing - which is the "
        "honest report of what the geometry is");
  CHECK(r.reason != NULL,
        "and one vertex has no interior, so it says why nothing is filled");

  /* A cap below the 3 vertices a fill needs. */
  r = tessellate(C_CURVE_BEZIER, line, 4, 1, C_CURVE_OPEN, out, 2);
  CHECK(r.vertices == 0 && r.reason != NULL,
        "a cap below the 3 vertices a fill needs draws nothing and is named");
}

/* ---- 6. (e) fill off draws nothing and COUNTS ------------------------- */

static void test_fill_pen(void) {
  static const int leaf[12] = {60, 120, 90, 50, 160, 40, 190, 110, 140, 190,
                               80, 180};
  uint8_t blob[64];
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result result;
  static uint8_t clear_only[LK_COLOR_WORK_BYTES];
  const lk_rgba red = gfx_rgb565_to_rgba(C_RED);
  const lk_rgba white = gfx_rgb565_to_rgba(C_WHITE);

  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 41U) == GFX_OP_OK,
        "the clear-only reference frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the clear-only frame closes");
  CHECK(gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w)).status ==
            GFX_EXEC_OK,
        "the clear-only frame executes");
  memcpy(clear_only, g_work_b, LK_COLOR_WORK_BYTES);

  /* (a) fill ON: the curve paints the PEN's colour. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 42U) == GFX_OP_OK,
        "the fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_RED) == GFX_OP_OK, "fill emitted");
  pack_pts(blob, leaf, 6);
  CHECK(gfx_emit_curve(&w, (uint8_t)C_CURVE_CATMULL_ROM,
                       (uint8_t)C_CURVE_CLOSED, 1U, 6U, blob) == GFX_OP_OK,
        "the closed leaf emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the fill frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the fill frame executes");
  CHECK(result.ops_drawn == 3 && result.ops_skipped == 0,
        "clear, fill and curve all drew");
  CHECK(rgb_is(c_get(&c, 140, 110), red),
        "the curve painted the pen's FILL colour, not a colour of its own");
  CHECK(rgb_is(c_get(&c, 120, 215), white),
        "and it stayed inside the curve: the clear is untouched below the "
        "leaf's lowest anchor (the square buffer's corner is outside the "
        "panel's round aperture, so it is not the place to read the clear)");

  /* (b) fill OFF: nothing drawn, counted and NAMED, never black. */
  fresh(&c, g_work_b);
  CHECK(gfx_op_begin(&w, g_frame_b, FRAME_CAP, 43U) == GFX_OP_OK,
        "the no_fill frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_no_fill(&w) == GFX_OP_OK, "no_fill emitted");
  pack_pts(blob, leaf, 6);
  CHECK(gfx_emit_curve(&w, (uint8_t)C_CURVE_CATMULL_ROM,
                       (uint8_t)C_CURVE_CLOSED, 1U, 6U, blob) == GFX_OP_OK,
        "the unfilled leaf emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the no_fill frame closes");
  result = gfx_exec_frame(&c, g_frame_b, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the no_fill frame executes");
  CHECK(result.ops_drawn == 2 && result.ops_skipped == 1,
        "with the fill OFF the curve is a counted SKIP");
  CHECK(result.first_skipped_opcode == (uint8_t)GFX_OP_CURVE,
        "the skip NAMES the curve opcode");
  CHECK(result.first_skipped_reason != NULL &&
            result.first_skipped_reason[0] != '\0',
        "and carries a non-empty reason, never a silent no-op");
  CHECK(memcmp(g_work_b, clear_only, LK_COLOR_WORK_BYTES) == 0,
        "fill OFF draws NOTHING: no byte differs from the clear, and it does "
        "not borrow the stroke colour");

  /* (c) the default pen is fill ON, black: the curve draws without a fill op,
   * so the state is real rather than a special case in the executor. */
  fresh(&c, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 44U) == GFX_OP_OK,
        "the default-pen frame opens");
  CHECK(gfx_emit_clear(&w, C_WHITE) == GFX_OP_OK, "clear emitted");
  pack_pts(blob, leaf, 6);
  CHECK(gfx_emit_curve(&w, (uint8_t)C_CURVE_CATMULL_ROM,
                       (uint8_t)C_CURVE_CLOSED, 1U, 6U, blob) == GFX_OP_OK,
        "the default-pen leaf emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the default-pen frame closes");
  result = gfx_exec_frame(&c, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the default-pen frame executes");
  CHECK(result.ops_skipped == 0, "with the default pen the curve draws");
  CHECK(rgb_is(c_get(&c, 120, 120), gfx_rgb565_to_rgba(0U)),
        "and it paints the pen's c_init fill colour, RGB565 0");
}

/* ---- 7. the wire is a transport: same bytes as the direct verb -------- */

static void test_wire_equals_direct_verb(void) {
  static const int blob_pts[14] = {120, 30, 200, 60, 200, 180, 120, 210,
                                   40,  180, 40,  60,  120, 30};
  uint8_t blob[64];
  lk_ccanvas via_ops;
  lk_ccanvas direct;
  gfx_op_writer w;
  gfx_exec_result result;

  fresh(&via_ops, g_work_a);
  CHECK(gfx_op_begin(&w, g_frame, FRAME_CAP, 45U) == GFX_OP_OK,
        "the bezier blob frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, C_GREEN) == GFX_OP_OK, "fill emitted");
  pack_pts(blob, blob_pts, 7);
  CHECK(gfx_emit_curve(&w, (uint8_t)C_CURVE_BEZIER, (uint8_t)C_CURVE_OPEN, 2U,
                       7U, blob) == GFX_OP_OK,
        "the two-segment bezier blob emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the bezier blob frame closes");
  result = gfx_exec_frame(&via_ops, g_frame, gfx_op_frame_len(&w));
  CHECK(result.status == GFX_EXEC_OK, "the bezier blob frame executes");
  CHECK(result.ops_skipped == 0, "every op in the frame drew");

  fresh(&direct, g_work_b);
  c_clear(&direct, gfx_rgb565_to_rgba(C_BACKDROP));
  {
    int16_t in[2 * C_CURVE_MAX_POINTS];
    int i;
    for (i = 0; i < 7; i++) {
      in[2 * i] = (int16_t)blob_pts[2 * i];
      in[2 * i + 1] = (int16_t)blob_pts[2 * i + 1];
    }
    c_curve(&direct, C_CURVE_BEZIER, in, 7, 2, C_CURVE_OPEN,
            lk_cpaint_solid(gfx_rgb565_to_rgba(C_GREEN)));
  }

  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "a curve on the wire is byte-identical to the same curve through the "
        "verb with the pen's fill colour: the op layer is a transport, not a "
        "second renderer");
  CHECK(result.stats.gfx_ops == c_stats_get(&direct).gfx_ops,
        "the draw-call count matches the direct path - the curve fills THROUGH "
        "c_polygon, so it is one draw, not two");
  CHECK(result.stats.touched_pixels == c_stats_get(&direct).touched_pixels,
        "the touched-pixel cost is identical either way");
  CHECK(result.stats.dirty_lines == c_stats_get(&direct).dirty_lines,
        "and the dirty-line cost is identical either way");
}

/* ---- 8. golden frames for shapes a designer would draw --------------- */

static size_t design_frame(uint8_t *out, int seq, int kind, int closed, int tol,
                           const int *pts, int count, uint16_t colour) {
  gfx_op_writer w;
  uint8_t blob[64];
  CHECK(gfx_op_begin(&w, out, FRAME_CAP, (uint8_t)seq) == GFX_OP_OK,
        "the designer frame opens");
  CHECK(gfx_emit_clear(&w, C_BACKDROP) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill(&w, colour) == GFX_OP_OK, "fill emitted");
  pack_pts(blob, pts, count);
  CHECK(gfx_emit_curve(&w, (uint8_t)kind, (uint8_t)closed, (uint8_t)tol,
                       (uint8_t)count, blob) == GFX_OP_OK,
        "the designer curve emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the designer frame closes");
  return gfx_op_frame_len(&w);
}

/* One golden row: the work-buffer hash, the accepted pixels and the dirty
 * lines, all three pinned, because a curve that reached the same pixels by a
 * different path is not the same tessellator. */
static void check_golden(const char *name, uint64_t want_hash,
                         int want_pixels, int want_dirty, lk_ccanvas *c) {
  uint64_t got_hash = hash_of(g_work_a);
  gfx_stats got = c_stats_get(c);

  if (got_hash != want_hash || (int)got.touched_pixels != want_pixels ||
      (int)got.dirty_lines != want_dirty) {
    printf("  %s: hash=0x%016llx pixels=%d dirty=%d\n", name,
           (unsigned long long)got_hash, (int)got.touched_pixels,
           (int)got.dirty_lines);
  }
  CHECK(got_hash == want_hash,
        "the golden frame hash for this designer shape is unchanged: a moved "
        "value is a changed TESSELLATOR, never a test fix");
  CHECK((int)got.touched_pixels == want_pixels,
        "and it fills exactly the pinned number of pixels (not a threshold)");
  CHECK((int)got.dirty_lines == want_dirty,
        "and dirties exactly the pinned gate lines");
}

static void test_designer_shapes(void) {
  /* A closed catmull-rom leaf: six anchors, so the curve interpolates every
   * one of them and the loop's seam keeps its curvature. */
  static const int leaf[12] = {60, 120, 90, 50, 160, 40, 190, 110, 140, 190,
                               80, 180};
  /* An open bspline wave: five anchors, so the curve stays inside their hull
   * and does not touch the interior ones. */
  static const int wave[10] = {20, 180, 70, 60, 120, 200, 170, 50, 220, 150};
  /* A two-segment bezier blob that starts and ends on the same point. */
  static const int blob[14] = {120, 30, 200, 60, 200, 180, 120, 210,
                               40,  180, 40,  60,  120, 30};
  lk_ccanvas c;
  gfx_exec_result result;
  size_t len;

  /* The leaf: a closed interpolating loop, the shape a designer draws with a
   * spline tool. */
  fresh(&c, g_work_a);
  len = design_frame(g_frame, 61, C_CURVE_CATMULL_ROM, C_CURVE_CLOSED, 1, leaf,
                     6, C_GREEN);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the leaf frame executes");
  CHECK(result.ops_skipped == 0, "and the leaf drew");
  check_golden("leaf (closed catmull-rom)", GOLDEN_LEAF, PIXELS_LEAF,
               DIRTY_LEAF, &c);

  /* The wave: an open approximating curve, which must NOT pass through its
   * interior anchors - the hull property, visible as pixels. */
  fresh(&c, g_work_a);
  len = design_frame(g_frame, 62, C_CURVE_BSPLINE, C_CURVE_OPEN, 1, wave, 5,
                     C_RED);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the wave frame executes");
  CHECK(result.ops_skipped == 0, "and the wave drew");
  check_golden("wave (open bspline)", GOLDEN_WAVE, PIXELS_WAVE, DIRTY_WAVE,
               &c);
  CHECK(!rgb_is(c_get(&c, wave[4], wave[5]), gfx_rgb565_to_rgba(C_RED)),
        "the bspline misses its interior anchor (120, 200): an approximating "
        "curve stays in the control hull instead of interpolating, which is "
        "the registry's bspline semantics mirrored");

  /* The blob: a two-segment bezier whose ends coincide, the pen-tool shape. */
  fresh(&c, g_work_a);
  len = design_frame(g_frame, 63, C_CURVE_BEZIER, C_CURVE_OPEN, 2, blob, 7,
                     C_BLUE);
  result = gfx_exec_frame(&c, g_frame, len);
  CHECK(result.status == GFX_EXEC_OK, "the blob frame executes");
  CHECK(result.ops_skipped == 0, "and the blob drew");
  check_golden("blob (bezier chain)", GOLDEN_BLOB, PIXELS_BLOB, DIRTY_BLOB,
               &c);
}

/* ---- 9. (f) determinism of the whole frame --------------------------- */

static void test_frame_determinism(void) {
  static const int leaf[12] = {60, 120, 90, 50, 160, 40, 190, 110, 140, 190,
                               80, 180};
  lk_ccanvas a;
  lk_ccanvas b;
  size_t len_a;
  size_t len_b;
  uint64_t hash_a;
  uint64_t hash_b;

  fresh(&a, g_work_a);
  fresh(&b, g_work_b);
  len_a = design_frame(g_frame, 71, C_CURVE_CATMULL_ROM, C_CURVE_CLOSED, 1,
                       leaf, 6, C_GREEN);
  CHECK(gfx_exec_frame(&a, g_frame, len_a).status == GFX_EXEC_OK,
        "the first determinism frame executes");
  CHECK(c_stats_get(&a).touched_pixels > 0,
        "and it drew something (a hash of two empty buffers proves nothing)");
  hash_a = hash_of(g_work_a);

  len_b = design_frame(g_frame_b, 71, C_CURVE_CATMULL_ROM, C_CURVE_CLOSED, 1,
                       leaf, 6, C_GREEN);
  CHECK(gfx_exec_frame(&b, g_frame_b, len_b).status == GFX_EXEC_OK,
        "the second determinism frame executes");
  hash_b = hash_of(g_work_b);

  CHECK(len_a == len_b && memcmp(g_frame, g_frame_b, len_a) == 0,
        "the same curve op emits the same BYTES twice: the wire side is as "
        "deterministic as the vertex side");
  CHECK(hash_a == hash_b,
        "the same curve op sequence twice produces the same frame hash");
  CHECK(memcmp(g_work_a, g_work_b, LK_COLOR_WORK_BYTES) == 0,
        "... and the same frame bytes, not merely the same hash");
}

int main(void) {
  test_wire_row();
  test_closed_decoder_uses_the_count();
  test_vertex_determinism();
  test_straight_line_is_its_endpoints();
  test_flatness_bound();
  test_vertex_cap();
  test_named_refusals();
  test_fill_pen();
  test_wire_equals_direct_verb();
  test_designer_shapes();
  test_frame_determinism();

  return gate_finish("curve-tessellation");
}
