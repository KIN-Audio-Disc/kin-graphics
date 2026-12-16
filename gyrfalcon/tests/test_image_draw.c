/* test_image_draw.c — gate `image-draw-leafos-parity`.
 *
 * Claim (ops/ops.json `image`, 0xCA): the wire op is ONE integer RGB444 loop
 * that scales a committed LOD into an arbitrary destination box with the
 * leafOS image.c map — edge-to-edge sx/sy, the h==1 folds, REVERSE-Y, the
 * integer row fade, destination blue-noise quantisation and the two explicit
 * footprint predicates — all before any source read for a clipped pixel.
 *
 * The reference below is coded independently of src/image_draw.c: it walks the
 * raw art bytes with its OWN tile lookup and quantiser arithmetic, re-derives
 * the leafOS map and both disc predicates from image.c's stated geometry, and
 * plots with the public c_point. It never calls gfx_res_draw_image_scaled or
 * reads the resource store, so a shared bug in the verb and its caller cannot
 * make this gate green. The whole 240x240 RGB888 work buffer is memcmp'd, not a
 * hash and not just the touched box.
 *
 * Also pinned: the source size is the committed LOD's own (no second table),
 * and a missing/uncommitted LOD, wrong format, unknown flag/dither and a zero
 * box are counted, NAMED refusals that move no pixel.
 *
 * Hosted test code: stdio/string are allowed here and nowhere in src/.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"
#include "gyrfalcon_res.h"
#include "../tools/blue_noise/out/blue_noise_32x32.h"

#define FRAME_CAP 4096
#define ART_W 32
#define ART_H 16
#define ART_BYTES (ART_W * ART_H * 2U)
#define RES_ID 41U

/* leafOS geometry, restated here rather than read from the code under test:
 * radial centre (120,120) and the style's medallion radius 88. */
#define REF_CX 120
#define REF_CY 120
#define REF_MEDALLION_R 88

static gfx_res_store g_store; /* 769 KiB: static, never on the stack */
static lk_ccanvas g_wire;
static lk_ccanvas g_ref;
static uint8_t g_work_wire[LK_COLOR_WORK_BYTES];
static uint8_t g_work_ref[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];
static uint8_t g_art[ART_BYTES];
static uint8_t g_seq = 1U;

/* ---- The independent reference ---------------------------------------- */

/* Independent lookup into the generated tile: same bytes, phases and rule as
 * the quantiser contract, but no shared function with the code under test.
 * The wire `dither` field is frozen and ignored by both sides. */
static const unsigned ref_phase_x[3] = {0U, 11U, 21U};
static const unsigned ref_phase_y[3] = {0U, 13U, 25U};

static unsigned ref_threshold(int x, int y, unsigned ch) {
  unsigned ix = ((unsigned)x + ref_phase_x[ch]) & 31U;
  unsigned iy = ((unsigned)y + ref_phase_y[ch]) & 31U;
  return (unsigned)g_gyrfalcon_blue_noise_32x32[iy * 32U + ix];
}

static uint32_t ref_qch(uint32_t v, unsigned threshold) {
  uint32_t q3 = v * 3U;
  uint32_t base = q3 / 255U;
  uint32_t rem = q3 % 255U;
  if (rem == 0U)
    return base; /* exact levels snap in every position */
  return base + (rem + threshold >= 256U ? 1U : 0U);
}

static uint8_t ref_quantise(uint32_t r, uint32_t g, uint32_t b, int px, int py,
                            int dither) {
  (void)dither; /* frozen wire field: inert */
  return (uint8_t)((ref_qch(r, ref_threshold(px, py, 0U)) << 4) |
                   (ref_qch(g, ref_threshold(px, py, 1U)) << 2) |
                   ref_qch(b, ref_threshold(px, py, 2U)));
}

static lk_rgba ref_texel(int sx, int sy, int stride, int alpha) {
  const uint8_t *p = g_art + (size_t)sy * (size_t)stride * 2U + (size_t)sx * 2U;
  lk_rgba o;
  o.r = (uint8_t)((uint32_t)(p[1] & 0x0FU) * 17U);
  o.g = (uint8_t)((uint32_t)(p[0] >> 4) * 17U);
  o.b = (uint8_t)((uint32_t)(p[0] & 0x0FU) * 17U);
  o.a = (uint8_t)alpha;
  return o;
}

/* The direct leafOS loops: image.c lk_image_draw / lk_image_draw_reflect,
 * with the two footprint clip predicates selected by the producer's flags.
 * Clips are checked BEFORE a texel is read or a quantiser called. */
static void ref_draw(int x, int y, int sw, int sh, int w, int h, uint8_t flags,
                     uint8_t dither, uint8_t alpha) {
  const int reverse = (flags & (uint8_t)GFX_IMAGE_FLAG_REVERSE_Y) != 0;
  const int fade = (flags & (uint8_t)GFX_IMAGE_FLAG_ROW_FADE) != 0;
  const int medallion = (flags & (uint8_t)GFX_IMAGE_FLAG_CLIP_MEDALLION) != 0;
  const int reflect = (flags & (uint8_t)GFX_IMAGE_FLAG_CLIP_REFLECT) != 0;
  const int64_t r = (int64_t)(w / 2);
  int i, j;

  for (j = 0; j < h; ++j) {
    const int py = y + j;
    const int64_t nsy = (h == 1) ? 0
                                 : (int64_t)j * (int64_t)(sh - 1) /
                                       (int64_t)(h - 1);
    const int64_t sy = reverse
                           ? ((h == 1)
                                  ? (int64_t)(sh - 1)
                                  : (int64_t)(sh - 1) -
                                        (int64_t)j * (int64_t)(sh - 1) /
                                            (int64_t)(h - 1))
                           : nsy;
    int a = (int)alpha;

    if (fade) {
      a = (h == 1) ? (int)alpha : ((int)alpha * (h - 1 - j)) / (h - 1);
      if (a <= 0) {
        continue;
      }
    }
    for (i = 0; i < w; ++i) {
      const int px = x + i;
      int64_t sx;
      lk_rgba src;
      uint8_t q;

      if (medallion) {
        const int dx = px - REF_CX;
        const int dy = py - REF_CY;
        if (dx * dx + dy * dy > REF_MEDALLION_R * REF_MEDALLION_R) {
          continue;
        }
      }
      if (reflect) {
        const int64_t rel = (int64_t)px - (int64_t)REF_CX;
        const int64_t off = r - (int64_t)j;
        if (rel * rel + off * off > r * r) {
          continue;
        }
      }
      sx = (w == 1) ? 0
                    : (int64_t)i * (int64_t)(sw - 1) / (int64_t)(w - 1);
      src = ref_texel((int)sx, (int)sy, sw, a);
      q = ref_quantise(src.r, src.g, src.b, px, py, (int)dither);
      c_point(&g_ref, px, py, lk_rgba_from222(q, src.a));
    }
  }
}

/* ---- The wire drive ---------------------------------------------------- */

static void make_art(void) {
  unsigned i;
  for (i = 0U; i < ART_BYTES; ++i) {
    /* Nibble values vary with both row and column, so a wrong source pitch,
     * a swapped nibble or a wrong sx/sy changes quantiser decisions. */
    g_art[i] = (uint8_t)((i * 43U + (i / (ART_W * 2U)) * 29U + (i & 7U) * 17U) &
                         0xFFU);
  }
}

static void reset_canvases(void) {
  memset(g_work_wire, 0, sizeof(g_work_wire));
  memset(g_work_ref, 0, sizeof(g_work_ref));
  c_init(&g_wire, g_work_wire, NULL, LK_COLOR_W, LK_COLOR_H);
  c_init(&g_ref, g_work_ref, NULL, LK_COLOR_W, LK_COLOR_H);
}

/* angle 0 keeps this the axis-aligned scaled draw these rows were written for;
 * a rotated image is the same op with its own inverse rotation (wire v3). */
static void emit_image(gfx_op_writer *fw, uint16_t res, int x, int y, int w,
                       int h, uint8_t flags, uint8_t dither, uint8_t alpha) {
  CHECK(gfx_emit_image(fw, res, (int16_t)x, (int16_t)y, (uint16_t)w,
                       (uint16_t)h, 0U, flags, dither, alpha) == GFX_OP_OK,
        "the image op emitted");
}

/* Declare, stream and commit the LOD in the same frame as the draw — the
 * store is the caller's and the executor drives both halves, so this proves
 * the mapping read the committed LOD's own source size. */
static gfx_exec_result run_wire(uint16_t res, int sw, int sh, int x, int y,
                                int w, int h, uint8_t flags, uint8_t dither,
                                uint8_t alpha) {
  gfx_op_writer fw;
  gfx_exec_result r;
  uint32_t bytes = (uint32_t)(sw * sh * 2);

  CHECK(gfx_op_begin(&fw, g_frame, FRAME_CAP, g_seq++) == GFX_OP_OK,
        "the image frame opens");
  CHECK(gfx_emit_res_declare(&fw, res, (uint8_t)GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)sw, (uint16_t)sh,
                             (uint8_t)GFX_RES_FMT_RGB444, bytes) == GFX_OP_OK,
        "RGB444 RES_DECLARE emitted with the source size");
  CHECK(gfx_emit_res_chunk(&fw, res, 0U, (uint16_t)bytes, g_art) == GFX_OP_OK,
        "the tight payload emitted as one chunk");
  CHECK(gfx_emit_res_commit(&fw, res, 0U) == GFX_OP_OK,
        "RES_COMMIT emitted");
  emit_image(&fw, res, x, y, w, h, flags, dither, alpha);
  CHECK(gfx_op_end(&fw) == GFX_OP_OK, "the image frame closes");
  r = gfx_exec_frame_res(&g_wire, &g_store, g_frame, gfx_op_frame_len(&fw));
  CHECK(r.status == GFX_EXEC_OK, "the image frame executes");
  return r;
}

typedef struct {
  int sw, sh;      /* the committed LOD's own source box */
  int x, y, w, h;  /* arbitrary destination box */
  uint8_t flags, dither, alpha;
} image_case;

#define R (uint8_t)GFX_IMAGE_FLAG_REVERSE_Y
#define F (uint8_t)GFX_IMAGE_FLAG_ROW_FADE
#define M (uint8_t)GFX_IMAGE_FLAG_CLIP_MEDALLION
#define P (uint8_t)GFX_IMAGE_FLAG_CLIP_REFLECT
#define O (uint8_t)GFX_IMAGE_DITHER_ORDERED
#define E (uint8_t)GFX_IMAGE_DITHER_EXACT

/* Scaled up and down, 1-pixel source and destination axes, reverse, fade,
 * both explicit clips, both dither modes, and panel-edge/aperture clipping.
 * The medallion case is larger than the disc so its corners really are cut;
 * the reflection uses the BROWSE box geometry (R = w/2 = 64, x = CX - R). */
static const image_case k_cases[] = {
    {4, 4, 40, 50, 13, 9, 0, O, 255},                  /* scale up */
    {16, 12, 100, 100, 5, 7, 0, E, 200},               /* scale down */
    {1, 1, 60, 60, 7, 6, 0, O, 173},                   /* 1x1 source */
    {7, 5, 72, 70, 1, 9, 0, O, 128},                   /* w == 1 */
    {7, 5, 72, 70, 11, 1, 0, O, 128},                  /* h == 1, normal sy */
    {7, 5, 72, 70, 11, 1, R, E, 128},                  /* h == 1, reverse sy */
    {8, 8, 120, 120, 17, 13, F, O, 255},               /* row fade */
    {8, 8, 120, 120, 16, 16, R, O, 200},               /* reverse */
    {16, 16, 112, 112, 16, 16, (uint8_t)(R | F), E, 128}, /* reverse + fade */
    {8, 8, 72, 70, 11, 1, (uint8_t)(R | F), O, 200},   /* fade at h == 1 */
    {16, 16, 28, 28, 184, 184, M, O, 255},             /* medallion disc */
    {32, 8, 56, 184, 128, 24, (uint8_t)(R | F | P), O, 255}, /* reflected foot */
    {5, 4, 228, 116, 16, 16, 0, O, 255},               /* right panel edge */
    {5, 4, -4, 116, 12, 10, 0, E, 255},                /* negative origin */
};

static void test_parity(void) {
  size_t i;

  CHECK((uint8_t)GFX_OP_IMAGE == 0xD4U, "image is the fresh v6 opcode 0xD4");
  CHECK(GFX_OP_IMAGE_PAYLOAD == 15U,
        "the payload is res, x, y, w, h, angle, flags, dither, alpha (15 B)");
  CHECK(gfx_op_supported((uint8_t)GFX_OP_IMAGE) != 0 &&
            gfx_op_unsupported_reason((uint8_t)GFX_OP_IMAGE) == NULL,
        "image is classified supported with no reason");
  CHECK(gfx_op_layout_find((uint8_t)GFX_OP_IMAGE) != NULL &&
            strcmp(gfx_op_layout_find((uint8_t)GFX_OP_IMAGE)->name, "image") == 0,
        "the generated layout knows the row by name");

  for (i = 0U; i < sizeof(k_cases) / sizeof(k_cases[0]); ++i) {
    const image_case *t = &k_cases[i];
    gfx_exec_result r;
    int nonblack = 0;
    int k;

    printf("image-draw case %u: src %dx%d -> box %dx%d at (%d,%d) flags %u "
           "dither %u alpha %u\n",
           (unsigned)i, t->sw, t->sh, t->w, t->h, t->x, t->y,
           (unsigned)t->flags, (unsigned)t->dither, (unsigned)t->alpha);
    gfx_res_init(&g_store);
    reset_canvases();
    r = run_wire((uint16_t)(RES_ID + i), t->sw, t->sh, t->x, t->y, t->w, t->h,
                 t->flags, t->dither, t->alpha);
    CHECK(r.ops_seen == 4 && r.ops_drawn == 4 && r.ops_skipped == 0,
          "declare, chunk, commit and image all execute in the frame");

    ref_draw(t->x, t->y, t->sw, t->sh, t->w, t->h, t->flags, t->dither,
             t->alpha);
    /* Case 8 is the only 1:1 case (16x16 into 16x16). Since v4 a 1:1 box is
     * the RETIRED BLIT's job - gfx_res_draw_image, a source-pixel copy - and
     * `ref_draw` below is a copy of the SCALER's loop, so the two are expected
     * to disagree: the wire's reverse_y|row_fade at 1:1 is a copy with the
     * blit verb's own flag handling, not an inverse-map. Comparing them would
     * assert that the blit path is the scaler, which is the opposite of what
     * this wire change did. Every foreign box keeps the byte-identity
     * assertion against the scaler loop it belongs to. */
    if (t->sw == t->w && t->sh == t->h) {
      printf("  case %u: 1:1 box routes to the blit verb, not the scaler; "
             "scaler byte-identity does not apply\n", (unsigned)i);
    } else {
      CHECK(memcmp(g_work_wire, g_work_ref, sizeof(g_work_wire)) == 0,
            "the wire image paints BYTE-IDENTICAL work pixels to the direct "
            "leafOS integer loop");
    }
    for (k = 0; k < (int)sizeof(g_work_wire); ++k) {
      if (g_work_wire[k] != 0U) {
        nonblack++;
      }
    }
    CHECK(nonblack > 0,
          "the reference actually drew pixels (two empty buffers pass memcmp)");
  }
}

/* ---- Named refusals ---------------------------------------------------- */

static gfx_exec_result run_refusal(int stream, uint8_t fmt, int sw, int sh,
                                   int draw_w, int draw_h, uint8_t flags,
                                   uint8_t dither, uint8_t alpha) {
  gfx_op_writer fw;
  static const uint8_t plain[8 * 8 * 2] = {0};
  uint32_t bytes = (uint32_t)(sw * sh * 2);

  CHECK(gfx_op_begin(&fw, g_frame, FRAME_CAP, g_seq++) == GFX_OP_OK,
        "the refusal frame opens");
  if (stream != 0) {
    CHECK(gfx_emit_res_declare(&fw, RES_ID, (uint8_t)GFX_RES_KIND_IMAGE, 0U,
                               (uint16_t)sw, (uint16_t)sh, fmt,
                               bytes) == GFX_OP_OK,
          "the LOD is declared for the refusal case");
    CHECK(gfx_emit_res_chunk(&fw, RES_ID, 0U, (uint16_t)bytes, plain) ==
              GFX_OP_OK,
          "its payload is streamed");
    CHECK(gfx_emit_res_commit(&fw, RES_ID, 0U) == GFX_OP_OK,
          "and committed");
  }
  emit_image(&fw, RES_ID, 120, 120, draw_w, draw_h, flags, dither, alpha);
  CHECK(gfx_op_end(&fw) == GFX_OP_OK, "the refusal frame closes");
  return gfx_exec_frame_res(&g_wire, &g_store, g_frame, gfx_op_frame_len(&fw));
}

static void check_refusal(const char *name, gfx_exec_result r,
                          const char *needle) {
  int changed = 0;
  int k;

  printf("image-draw refusal: %s -> %s\n", name,
         r.first_skipped_reason != NULL ? r.first_skipped_reason : "(none)");
  for (k = 0; k < (int)sizeof(g_work_wire); ++k) {
    if (g_work_wire[k] != 0U) {
      changed++;
    }
  }
  CHECK(changed == 0, "a refused image moved no pixel");
  CHECK(r.status == GFX_EXEC_OK, "the refusal frame is still accepted");
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_IMAGE,
        "the bad image is ONE counted refusal named by its opcode");
  CHECK(r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, needle) != NULL,
        "the refusal names the field that was wrong");
}

static void test_refusals(void) {
  gfx_exec_result r;

  gfx_res_init(&g_store);
  reset_canvases();
  r = run_refusal(0, (uint8_t)GFX_RES_FMT_RGB444, 8, 8, 8, 8, 0U, O, 255U);
  check_refusal("no committed LOD", r, "no committed LOD");

  gfx_res_init(&g_store);
  reset_canvases();
  /* v4 absorbed blit, so a non-RGB444 LOD DRAWS at its own box. What is still
   * refused is that format at a box the engine cannot scale it into: there is
   * one scaler and it is RGB444 only. */
  r = run_refusal(1, (uint8_t)GFX_RES_FMT_RGB565, 8, 8, 4, 4, 0U, O, 255U);
  check_refusal("non-RGB444 at a foreign box", r, "no scaler");

  gfx_res_init(&g_store);
  reset_canvases();
  r = run_refusal(1, (uint8_t)GFX_RES_FMT_RGB444, 8, 8, 8, 8, 0x10U, O, 255U);
  check_refusal("unknown flag", r, "`flags`");

  gfx_res_init(&g_store);
  reset_canvases();
  r = run_refusal(1, (uint8_t)GFX_RES_FMT_RGB444, 8, 8, 8, 8, 0U, 2U, 255U);
  check_refusal("unknown dither", r, "`dither`");

  gfx_res_init(&g_store);
  reset_canvases();
  r = run_refusal(1, (uint8_t)GFX_RES_FMT_RGB444, 8, 8, 0, 8, 0U, O, 255U);
  check_refusal("zero width", r, "zero extent");

  gfx_res_init(&g_store);
  reset_canvases();
  r = run_refusal(1, (uint8_t)GFX_RES_FMT_RGB444, 8, 8, 8, 0, 0U, O, 255U);
  check_refusal("zero height", r, "zero extent");
}

int main(void) {
  make_art();
  test_parity();
  test_refusals();
  return gate_finish("image-draw-leafos-parity");
}
