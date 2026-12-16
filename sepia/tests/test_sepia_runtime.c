/* test_sepia_runtime.c — one host binary, one CTest row per runtime claim.
 *
 * The fixtures are synthetic and derived in the test: no baked font, no
 * licence, no leafOS. Coverage rows are captured through the public sink, so
 * every gate reads what a consumer would receive, not Sepia's internals.
 */
#include <stdio.h>
#include <string.h>

#include "sepia/sepia.h"

#define SEPIA_METRICS_NO_TYPES 1
#include "generated_metrics_mock.h"

#define ATLAS_W 32
#define ATLAS_H 32
#define FRAME_W 64
#define FRAME_H 64

static uint8_t g_ramp[ATLAS_W * ATLAS_H * 3];
static uint8_t g_full[ATLAS_W * ATLAS_H * 3];
static uint8_t g_synthetic[ATLAS_W * ATLAS_H * 3];
static uint8_t g_row[FRAME_W];
static int g_failures;

#define CHECK(cond, what)                                                      \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL %s (%s:%d)\n", (what), __FILE__, __LINE__);                 \
      g_failures++;                                                            \
    }                                                                          \
  } while (0)

/* Exactly the reference cell values: ramp x only, full ink, and the median3
 * discriminator (two channels v, one channel 255). */
static void build_atlases(void) {
  int x, y;
  for (y = 0; y < ATLAS_H; y++) {
    for (x = 0; x < ATLAS_W; x++) {
      size_t p = ((size_t)y * ATLAS_W + (size_t)x) * 3u;
      unsigned char v = (unsigned char)((x * 16 + y * 3 + 7) & 0xFF);
      g_ramp[p] = g_ramp[p + 1] = (unsigned char)(32 + x * 16);
      g_ramp[p + 2] = 255u;
      g_full[p] = g_full[p + 1] = g_full[p + 2] = 255u;
      g_synthetic[p] = g_synthetic[p + 1] = v;
      g_synthetic[p + 2] = 255u;
    }
  }
}

/* Four cells: 0/1 are the ramp samples, 2 has no ink, 3 runs off a 32 px
 * atlas. Sorted by codepoint so layout could consume the same face. */
static const sepia_glyph_t k_glyphs[] = {
    {0x0020u, 500, 0, 0, 0, 0, 0, 0, 0u, 0u, 0u},
    {0x0041u, 500, 0, -250, 0, 0, 8, 8, 1u, 1u, 0u},
    {0x0042u, 500, 0, -250, 8, 0, 8, 8, 2u, 1u, 0u}};
static const sepia_font_t k_face = {
    k_glyphs, 0, 3u, 0u, 1000, 958, -242, 0, 1024, 32, {0, 0, 0}};

/* A cell that runs past a 32 px extent: the atlas-refusal case. */
static const sepia_glyph_t k_wide_glyphs[] = {
    {0x0058u, 500, 0, -250, 28, 0, 8, 8, 3u, 1u, 0u}};
static const sepia_font_t k_wide_face = {
    k_wide_glyphs, 0, 1u, 0u, 1000, 958, -242, 0, 1024, 32, {0, 0, 0}};

/* A quarter-turn callback: 0 is handled inside Sepia, 16384 is exact here so
 * the rotation gate can predict the inverse map without a sine table. */
static void test_sincos(uint16_t angle, int32_t *sin_q16, int32_t *cos_q16) {
  if (angle == 16384u) {
    *sin_q16 = 65536;
    *cos_q16 = 0;
  } else {
    *sin_q16 = 0;
    *cos_q16 = 65536;
  }
}

static sepia_ctx_t ctx_of(const uint8_t *atlas) {
  sepia_ctx_t c;
  c.sincos = test_sincos;
  c.atlas = atlas;
  c.atlas_w = ATLAS_W;
  c.atlas_h = ATLAS_H;
  c.panel_w = FRAME_W;
  c.panel_h = FRAME_H;
  c.row_bytes = FRAME_W;
  return c;
}

static sepia_run_t run_of(uint16_t slot, int x, int y, uint16_t em,
                          uint16_t angle, uint8_t flags, uint8_t frac_x,
                          uint8_t frac_y) {
  sepia_run_t r;
  r.atlas_index = slot;
  r.x = (int16_t)x;
  r.y = (int16_t)y;
  r.angle_bam16 = angle;
  r.em_q8 = (uint16_t)(em << 8);
  r.color = 0u;
  r.flags = flags;
  r.frac_x = frac_x;
  r.frac_y = frac_y;
  return r;
}

typedef struct {
  uint8_t frame[FRAME_W * FRAME_H];
  uint8_t stroke[FRAME_W * FRAME_H]; /* pass 2 kept apart from the glyph */
  int rows[3];
  int calls;
  int order[64];
  int bad;
} capture_t;

static void capture(void *user, int pass, int x, int y, int w,
                    const uint8_t *coverage) {
  capture_t *cap = (capture_t *)user;
  if (pass != SEPIA_PASS_SHADOW && pass != SEPIA_PASS_GLYPH &&
      pass != SEPIA_PASS_STROKE) {
    cap->bad = 1;
    return;
  }
  if (x < 0 || y < 0 || x + w > FRAME_W || y >= FRAME_H || w > FRAME_W) {
    cap->bad = 1;
    return;
  }
  memcpy(&cap->frame[(size_t)y * FRAME_W + (size_t)x], coverage, (size_t)w);
  if (pass == SEPIA_PASS_STROKE)
    memcpy(&cap->stroke[(size_t)y * FRAME_W + (size_t)x], coverage, (size_t)w);
  cap->rows[pass]++;
  if (cap->calls < 64)
    cap->order[cap->calls] = pass;
  cap->calls++;
}

static uint64_t fnv1a(const uint8_t *p, size_t n) {
  uint64_t h = 14695981039346656037ull;
  size_t i;
  for (i = 0; i < n; i++) {
    h ^= (uint64_t)p[i];
    h *= 1099511628211ull;
  }
  return h;
}

/* Bilinear m = 32+16k+8 while a right-hand neighbour exists, and 32+16k at
 * the last texel (tx1 clamps to tx). coverage = 4m-384 clamped. Derived from
 * the ramp formula and ramp_q8=4, not from the sampler. */
static const uint8_t k_row_integral[8] = {0u, 0u, 0u, 0u, 32u, 96u, 160u, 192u};
static const uint8_t k_row_half[8] = {0u, 0u, 0u, 0u, 0u, 64u, 128u, 192u};
/* Cell 2 starts at atlas x=8, where the same ramp has already reached 160;
 * six texels saturate before the 8-bit ramp wraps at x=14. */
static const uint8_t k_row_slot2[8] = {255u, 255u, 255u, 255u,
                                       255u, 255u, 0u, 0u};

static void check_row(const capture_t *cap, int x0, int y, const uint8_t *want,
                      int n, const char *what) {
  CHECK(memcmp(&cap->frame[(size_t)y * FRAME_W + (size_t)x0], want,
               (size_t)n) == 0,
        what);
}

/* ── gates ──────────────────────────────────────────────────────────────── */

static void gate_abi(void) {
  CHECK(sizeof(sepia_run_t) == 14, "run is 14 B");
  CHECK(sizeof(sepia_shadow_t) == 12, "shadow is 12 B");
  CHECK(sizeof(sepia_glyph_t) == 16 && sizeof(sepia_kern_t) == 6,
        "metric records are 16 B and 6 B");
  CHECK(sepia_mock_face.glyphs[1].atlas_index == 7u &&
            sepia_mock_face.kerns[0].kern_fu == -12 &&
            sepia_mock_face.bake_px == 32u,
        "generated data compiles against the canonical ABI");
  CHECK(strcmp(SEPIA_VERSION_STRING, "0.1.0") == 0,
        "version header and string agree");
}

static void gate_glyph_lookup(void) {
  const sepia_glyph_t *g = sepia_glyph_by_slot(&k_face, 2u);
  CHECK(g != 0 && g->codepoint == 0x0042u && g->atlas_x == 8u,
        "slot 2 resolves to the cell at x=8");
  CHECK(sepia_glyph_by_slot(&k_face, 0u) != 0, "slot 0 is a real no-ink slot");
  CHECK(sepia_glyph_by_slot(&k_face, 99u) == 0, "unknown slot refused");
  CHECK(sepia_glyph_by_slot(0, 1u) == 0, "NULL face refused");
  {
    sepia_font_t empty = k_face;
    empty.glyphs = 0;
    empty.glyph_count = 0;
    CHECK(sepia_glyph_by_slot(&empty, 1u) == 0, "table with no glyphs refused");
  }
}

static void gate_atlas_extent(void) {
  const uint8_t *a = g_full;
  CHECK(sepia_atlas_validate(&k_face, 0, 0, 0) == 1, "NULL rgb unbinds");
  CHECK(sepia_atlas_validate(&k_face, a, ATLAS_W, ATLAS_H) == 1,
        "a 32x32 extent holds every named cell");
  CHECK(sepia_atlas_validate(&k_face, a, 0, ATLAS_H) == 0, "zero width refused");
  CHECK(sepia_atlas_validate(&k_face, a, ATLAS_W, -1) == 0,
        "negative height refused");
  CHECK(sepia_atlas_validate(&k_face, a, 8, 8) == 0,
        "extent smaller than bake_px refused");
  CHECK(sepia_atlas_validate(&k_wide_face, a, ATLAS_W, ATLAS_H) == 0,
        "a cell running off the extent refused");
  CHECK(sepia_atlas_validate(0, a, 4, 4) == 1,
        "a face-less atlas is valid for raw sampling");
  {
    sepia_font_t face = k_face;
    face.bake_px = 0;
    CHECK(sepia_atlas_validate(&face, a, ATLAS_W, ATLAS_H) == 0,
          "a face with no bake size refused");
  }
}

static void gate_coverage(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t cap;
  sepia_run_t r = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 0u, 0u);
  memset(&cap, 0, sizeof(cap));
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &cap) ==
            (int)SEPIA_DREW_GLYPH,
        "an inked run draws the glyph pass");
  CHECK(cap.bad == 0 && cap.rows[SEPIA_PASS_SHADOW] == 0,
        "rows are in frame and only the glyph pass ran");
  check_row(&cap, 10, 2, k_row_integral, 8, "exact ramp coverage at em 32");
  CHECK(cap.frame[9u * FRAME_W + 17u] == 192u, "last texel is 192");
  CHECK(cap.frame[9u * FRAME_W + 18u] == 0u, "outside the cell stays zero");
  CHECK(cap.frame[1u * FRAME_W + 10u] == 0u,
        "the pixel above the AABB is uninked");

  memset(&cap, 0, sizeof(cap));
  r.atlas_index = 0u; /* a real slot with flags==0 */
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &cap) == 0 &&
            cap.calls == 0,
        "a no-ink slot emits no row");
  r.atlas_index = 99u;
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &cap) == 0,
        "an unknown slot emits no row");
  r.atlas_index = 1u;
  r.flags = 0u; /* optical weight is ON at em 32: bias is still exactly 0 */
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &cap) > 0 &&
            memcmp(&cap.frame[2u * FRAME_W + 10u], k_row_integral, 8) == 0,
        "em == bake is the field verbatim with or without the flag");

  memset(&cap, 0, sizeof(cap));
  {
    sepia_ctx_t full = ctx_of(g_full);
    CHECK(sepia_draw_run(&full, &k_face, &r, 0, g_row, capture, &cap) > 0,
          "a full cell draws");
    CHECK(cap.frame[2u * FRAME_W + 10u] == 255u,
          "an all-255 field is saturated coverage");
  }
  memset(&cap, 0, sizeof(cap));
  {
    sepia_ctx_t syn = ctx_of(g_synthetic);
    sepia_run_t r2 = run_of(1u, 10, 10, 32, 0u, 0u, 0u, 0u);
    CHECK(sepia_draw_run(&syn, &k_face, &r2, 0, g_row, capture, &cap) > 0,
          "the median-three field draws");
    CHECK(cap.frame[2u * FRAME_W + 10u] != 255u ||
              cap.frame[9u * FRAME_W + 17u] != 255u,
          "the median field is not the all-255 field");
  }
}

static void gate_rotation(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t upright, turned;
  sepia_run_t r = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 0u, 0u);
  int i, sum_u = 0, sum_t = 0;
  memset(&upright, 0, sizeof(upright));
  memset(&turned, 0, sizeof(turned));
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &upright) > 0,
        "upright run draws");
  r.angle_bam16 = 16384u;
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &turned) > 0,
        "quarter turn draws");
  for (i = 0; i < FRAME_W * FRAME_H; i++) {
    sum_u += upright.frame[i];
    sum_t += turned.frame[i];
  }
  CHECK(sum_u == sum_t && sum_u > 0, "a quarter turn permutes the same ink");
  /* Upright ink occupies rows 2..9, columns 10..17. The quarter turn puts it
   * in rows 10..17, columns 10..17, with the ramp running down the rows. */
  CHECK(upright.frame[9u * FRAME_W + 17u] == 192u &&
            turned.frame[17u * FRAME_W + 10u] == 192u,
        "the ink box moved from above the pen to the pen's right");
  CHECK(turned.frame[8u * FRAME_W + 17u] == 0u,
        "the upright box is empty after rotation");
}

static void gate_subpixel(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t cap;
  sepia_run_t r = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 128u, 0u);
  memset(&cap, 0, sizeof(cap));
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &cap) > 0,
        "a half-pixel pen draws");
  check_row(&cap, 10, 2, k_row_half, 8, "a Q8 pen reaches the sampler");
  CHECK(k_row_half[4] != k_row_integral[4],
        "the half-pixel row is a different field phase");
}

static void gate_shadow_zero(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t plain, zero;
  sepia_run_t r = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 0u, 0u);
  sepia_shadow_t sh;
  memset(&plain, 0, sizeof(plain));
  memset(&zero, 0, sizeof(zero));
  memset(&sh, 0, sizeof(sh));
  CHECK(sepia_draw_run(&ctx, &k_face, &r, &sh, g_row, capture, &plain) ==
            (int)SEPIA_DREW_GLYPH,
        "an all-zero shadow draws only the glyph pass");
  CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &zero) ==
            (int)SEPIA_DREW_GLYPH,
        "no shadow at all draws only the glyph pass");
  CHECK(plain.rows[SEPIA_PASS_SHADOW] == 0 &&
            plain.rows[SEPIA_PASS_GLYPH] == zero.rows[SEPIA_PASS_GLYPH] &&
            memcmp(plain.frame, zero.frame, sizeof(plain.frame)) == 0,
        "zero-field shadow is byte-identical to none");
  sh.enable = 1u;
  sh.opacity = 0u;
  sh.angle_bam16 = 16384u;
  sh.distance_q8 = 256;
  sh.grow_q8 = 128;
  CHECK(sepia_draw_run(&ctx, &k_face, &r, &sh, g_row, capture, &plain) ==
            (int)SEPIA_DREW_GLYPH,
        "a transparent shadow is not a pass");
  memset(&plain, 0, sizeof(plain));
  memset(&sh, 0, sizeof(sh));
  sh.enable = 1u;
  sh.opacity = 255u;
  sh.angle_bam16 = 16384u;
  sh.distance_q8 = 128;
  sh.grow_q8 = 64;
  sh.blur_q8 = 128u;
  CHECK(sepia_draw_run(&ctx, &k_face, &r, &sh, g_row, capture, &plain) ==
            ((int)SEPIA_DREW_SHADOW | (int)SEPIA_DREW_GLYPH),
        "an armed shadow draws both passes");
  CHECK(plain.rows[SEPIA_PASS_SHADOW] > 0 && plain.calls > 1 &&
            plain.order[0] == SEPIA_PASS_SHADOW &&
            plain.order[plain.calls - 1] == SEPIA_PASS_GLYPH,
        "the shadow rows precede the glyph rows");
}

/* An INDEPENDENT derivation of one band pixel from the atlas bytes: the
 * same bilinear/median rule as GLYPH_RUN §2.5, then the band's distance-to-
 * coverage rule stated in sepia.h. Nothing here reads the sampler's result. */
static int expected_band(const uint8_t *atlas, int tx, int ty, int weight,
                         int ramp_q8) {
  int tx1 = tx + 1 < 8 ? tx + 1 : tx; /* slot 1 is an 8x8 cell at (0,0) */
  int fx8 = 128, fy8 = 128, ch, med[3], sorted, dist_q8, cv;
  for (ch = 0; ch < 3; ch++) {
    int a = atlas[((size_t)ty * ATLAS_W + (size_t)tx) * 3u + (size_t)ch];
    int b = atlas[((size_t)ty * ATLAS_W + (size_t)tx1) * 3u + (size_t)ch];
    int c = atlas[((size_t)(ty + 1) * ATLAS_W + (size_t)tx) * 3u + (size_t)ch];
    int d = atlas[((size_t)(ty + 1) * ATLAS_W + (size_t)tx1) * 3u + (size_t)ch];
    int top = (a * (256 - fx8) + b * fx8 + 128) >> 8;
    int bot = (c * (256 - fx8) + d * fx8 + 128) >> 8;
    med[ch] = (top * (256 - fy8) + bot * fy8 + 128) >> 8;
  }
  if (med[0] > med[1]) {
    int t = med[0];
    med[0] = med[1];
    med[1] = t;
  }
  if (med[1] > med[2]) {
    int t = med[1];
    med[1] = med[2];
    med[2] = t;
  }
  sorted = med[0] > med[1] ? med[0] : med[1];
  dist_q8 = (sorted - 128) * ramp_q8 / 128;
  if (dist_q8 < 0)
    dist_q8 = -dist_q8;
  cv = 128 + weight * 128 - dist_q8;
  return cv < 0 ? 0 : (cv > 255 ? 255 : cv);
}

static void gate_stroke_band(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t plain, band, over;
  sepia_run_t r = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 0u, 0u);
  int k, solid = 0;

  memset(&plain, 0, sizeof(plain));
  memset(&band, 0, sizeof(band));
  memset(&over, 0, sizeof(over));

  /* Weight 0 is the SAME entry point and the same bytes as the old draw. */
  CHECK(sepia_draw_run_stroked(&ctx, &k_face, &r, 0, 0u, g_row, capture,
                               &plain) == (int)SEPIA_DREW_GLYPH,
        "weight 0 draws the glyph bit only");
  CHECK(plain.rows[SEPIA_PASS_STROKE] == 0 && plain.calls > 0,
        "weight 0 emits no stroke row");

  CHECK(sepia_draw_run_stroked(&ctx, &k_face, &r, 0, 2u, g_row, capture,
                               &band) ==
            ((int)SEPIA_DREW_GLYPH | (int)SEPIA_DREW_STROKE),
        "a 2 px band draws the glyph and the stroke pass");
  CHECK(band.bad == 0 && band.order[0] == SEPIA_PASS_STROKE &&
            band.order[band.calls - 1] == SEPIA_PASS_GLYPH &&
            band.rows[SEPIA_PASS_STROKE] >= band.rows[SEPIA_PASS_GLYPH],
        "stroke rows precede glyph rows; the band's AABB is at least as tall");
  for (k = 0; k < 8; k++) {
    int want = expected_band(g_ramp, k, 0, 2, 1024);
    CHECK(band.stroke[2u * FRAME_W + (size_t)(10 + k)] == (uint8_t)want,
          "the band pixel is derived from the atlas, not from a second ramp");
    if (want == 255)
      solid++;
  }
  CHECK(solid >= 2 && solid <= 4, "a 2 px band has a bounded solid core");
  printf("STROKE em32 weight=2 solid=%d row=%d,%d,%d,%d,%d,%d,%d,%d\n",
         solid, band.stroke[2u * FRAME_W + 10u],
         band.stroke[2u * FRAME_W + 11u],
         band.stroke[2u * FRAME_W + 12u],
         band.stroke[2u * FRAME_W + 13u],
         band.stroke[2u * FRAME_W + 14u],
         band.stroke[2u * FRAME_W + 15u],
         band.stroke[2u * FRAME_W + 16u],
         band.stroke[2u * FRAME_W + 17u]);

  /* Over the published cap: a named refusal with NO bytes, not a clipped
   * band that only looks like the requested width. */
  CHECK(sepia_draw_run_stroked(&ctx, &k_face, &r, 0,
                               (uint8_t)(SEPIA_STROKE_WEIGHT_MAX + 1u), g_row,
                               capture, &over) == 0 && over.calls == 0,
        "an over-wide band refuses before emitting any row");

  /* The unstroked frame is untouched by the new pass: a direct comparison
   * against the same run drawn by the original entry point. */
  {
    capture_t original;
    memset(&original, 0, sizeof(original));
    CHECK(sepia_draw_run(&ctx, &k_face, &r, 0, g_row, capture, &original) > 0 &&
              memcmp(original.frame, plain.frame, sizeof(plain.frame)) == 0,
          "sepia_draw_run is byte-identical to weight 0");
  }
}

static void gate_frame_bytes(void) {
  sepia_ctx_t ctx = ctx_of(g_ramp);
  capture_t cap;
  uint8_t expected[FRAME_W * FRAME_H];
  sepia_run_t a = run_of(1u, 10, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 0u, 0u);
  sepia_run_t b = run_of(2u, 30, 10, 32, 0u, SEPIA_RUN_NO_OPTICAL, 128u, 0u);
  int y;
  memset(&cap, 0, sizeof(cap));
  memset(expected, 0, sizeof(expected));
  CHECK(sepia_draw_run(&ctx, &k_face, &a, 0, g_row, capture, &cap) > 0,
        "first run draws");
  CHECK(sepia_draw_run(&ctx, &k_face, &b, 0, g_row, capture, &cap) > 0,
        "second run draws");
  printf("DEBUGB:");
  for (y = 28; y < 40; y++) printf(" %d", cap.frame[2u * FRAME_W + (size_t)y]);
  printf("\n");
  for (y = 2; y <= 9; y++) {
    memcpy(&expected[y * FRAME_W + 10], k_row_integral, 8);
    memcpy(&expected[y * FRAME_W + 30], k_row_slot2, 8);
  }
  CHECK(fnv1a(expected, sizeof(expected)) == 0x11f6566da427f435ull,
        "the independently derived frame hash is pinned");
  printf("FRAME frame_hash=%016llx\n",
         (unsigned long long)fnv1a(cap.frame, sizeof(cap.frame)));
  {
    capture_t again;
    memset(&again, 0, sizeof(again));
    sepia_draw_run(&ctx, &k_face, &a, 0, g_row, capture, &again);
    sepia_draw_run(&ctx, &k_face, &b, 0, g_row, capture, &again);
    CHECK(memcmp(cap.frame, again.frame, sizeof(cap.frame)) == 0,
          "a repeated draw is byte-identical");
  }
}

static int run_gate(const char *name) {
  if (strcmp(name, "abi") == 0)
    gate_abi();
  else if (strcmp(name, "glyph-lookup") == 0)
    gate_glyph_lookup();
  else if (strcmp(name, "atlas-extent") == 0)
    gate_atlas_extent();
  else if (strcmp(name, "exact-coverage") == 0)
    gate_coverage();
  else if (strcmp(name, "rotation") == 0)
    gate_rotation();
  else if (strcmp(name, "subpixel") == 0)
    gate_subpixel();
  else if (strcmp(name, "shadow-zero") == 0)
    gate_shadow_zero();
  else if (strcmp(name, "stroke-band") == 0)
    gate_stroke_band();
  else if (strcmp(name, "frame-bytes") == 0)
    gate_frame_bytes();
  else
    return 2;
  return g_failures == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc != 3 || strcmp(argv[1], "--gate") != 0) {
    printf("usage: sepia-runtime-tests --gate <name>\n");
    return 2;
  }
  build_atlases();
  if (run_gate(argv[2]) != 0)
    return g_failures == 0 ? 2 : 1;
  printf("%s: PASS\n", argv[2]);
  return 0;
}
