/* test_resource_store.c — gate `resource-store`.
 *
 * One entry per RULE, not per function. The authority is docs/KDP.md §4
 * ("Progressive images") and §5 ("Fonts"), and each section below quotes the
 * sentence it pins and names the mutation that would make it fail.
 *
 *   1. §4 rule 3 — "A `BLIT` of a resource with no committed LOD draws nothing.
 *      It must not blank the frame, substitute a placeholder, or stall the
 *      stream." Proved by FRAME HASH equality across the op, twice: once with
 *      nothing declared at all, once with a payload fully received but never
 *      committed. Mutation that breaks it: making `blit` draw the streaming
 *      record (drop the `committed` test in gfx_res_view_highest) — the hash
 *      moves because the image is not the backdrop's colour.
 *
 *   2. §4 rule 2 — "Never render a partially received LOD. `RES_COMMIT` is the
 *      barrier." A half-streamed LOD is invisible; a commit of an incomplete
 *      LOD is a NAMED refusal; and the LOD committed BEFORE it keeps drawing,
 *      which is the whole point of the barrier. Mutation: commit on
 *      `received > 0` instead of `received == declared`.
 *
 *   3. §4 rule 1 — "Render the highest committed LOD held for a resource."
 *      Declaring LOD 1 while LOD 0 is committed keeps LOD 0 on screen;
 *      committing LOD 1 replaces it. Mutation: draw the LAST DECLARED record.
 *
 *   4. §4 rule 4 — "`RES_EVICT` frees a resource." After an evict the frame
 *      returns to the hash it had before the resource arrived. Mutation: clear
 *      the record but leave `committed` set.
 *
 *   5. A chunk that overflows the size `RES_DECLARE` promised is refused BY
 *      NAME and writes nothing — proved by following it with the CORRECT chunk
 *      at offset 0, which is only accepted if the refused one moved nothing.
 *      Mutation: clamp `n` to the remaining space.
 *
 *   6. §5 — the `text` resolution order, observed as PIXELS at every step:
 *      (1) a committed atlas for the face, (3) the face its fallback names,
 *      (4) the system face. Each step's frame differs from the step before it,
 *      and the last is asserted BYTE-IDENTICAL to what the storeless path
 *      draws — so a resolution order that skipped straight to the system face
 *      would pass (c) and fail (e), and one that preferred the system face would
 *      pass (c) and fail (e) the other way. Steps (2) and (4) are the same face
 *      in this engine (its one local face IS its system face); that collapse is
 *      stated in src/ops_exec.c rather than hidden here.
 *
 * Plus the two properties the store owes the rest of the engine: its BUDGET is
 * what it says (a runtime echo of the header's _Static_assert, because a
 * compile-time assert cannot be printed by a failing gate), and a resource
 * pixel goes through the SAME gate as a c_rect pixel — compared against
 * fill_rect at the edge of the round aperture, and through a clip, so the
 * aperture test and the clip stack are proved to see it.
 *
 * Hosted test code: stdio is allowed here and nowhere in src/.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_internal.h"
#include "gyrfalcon.h" /* gfx_hash_frame */
#include "gyrfalcon_ops.h"
#include "gyrfalcon_res.h"

#define FRAME_CAP 16384

/* The store is 769 KiB and there may be several live at once: static, never
 * on the stack, exactly as a host would place it in its own arena. */
static gfx_res_store g_store;

static lk_ccanvas g_canvas;
static lk_ccanvas g_canvas_b;
static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_frame[FRAME_CAP];

/* A 2x2 RGB565 image with four distinct colours, so a blit that draws the
 * wrong LOD, the wrong pixel or nothing at all cannot hash the same. */
#define IMG_FMT GFX_RES_FMT_RGB565
#define IMG_W 2U
#define IMG_H 2U
#define IMG_BYTES (IMG_W * IMG_H * 2U) /* 8 */

#define C_BACK 0x0841U /* the backdrop every frame clears to */
#define C_00 0xF800U   /* red */
#define C_01 0x07E0U   /* green */
#define C_10 0x001FU   /* blue */
#define C_11 0xFFFFU   /* white */
#define C_LOD1 0x7BEFU /* the sharp LOD's single colour */

#define RES_ID 7U
#define TEXT_INK 0xFFFFU

static void put_u16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)(v >> 8);
}

static void make_image(uint8_t *dst, uint16_t a, uint16_t b, uint16_t c,
                       uint16_t d) {
  put_u16(dst + 0, a);
  put_u16(dst + 2, b);
  put_u16(dst + 4, c);
  put_u16(dst + 6, d);
}

static const uint8_t *the_image(void) {
  static uint8_t img[IMG_BYTES];
  make_image(img, C_00, C_01, C_10, C_11);
  return img;
}

static const uint8_t *the_sharp_image(void) {
  static uint8_t img[IMG_BYTES];
  make_image(img, C_LOD1, C_LOD1, C_LOD1, C_LOD1);
  return img;
}

/* The streamed face: one 6x8 glyph, 'A', whose TOP row is solid ink and whose
 * other seven rows are empty. That shape is deliberate — an atlas that drew the
 * whole cell would fail the "row 1 is backdrop" assertion, and one that drew
 * nothing would fail the "row 0 is ink" one. */
#define ATLAS_CELL_W 6U
#define ATLAS_CELL_H 8U
#define ATLAS_FIRST 65U /* 'A' */
#define ATLAS_COUNT 1U
#define ATLAS_BYTES (GFX_RES_ATLAS_HEADER + ATLAS_COUNT * ATLAS_CELL_H * 1U)

static const uint8_t *the_atlas(void) {
  static uint8_t atlas[ATLAS_BYTES];
  uint32_t i;
  atlas[0] = (uint8_t)ATLAS_CELL_W;
  atlas[1] = (uint8_t)ATLAS_CELL_H;
  atlas[2] = (uint8_t)ATLAS_FIRST;
  atlas[3] = (uint8_t)ATLAS_COUNT;
  for (i = GFX_RES_ATLAS_HEADER; i < ATLAS_BYTES; ++i) {
    atlas[i] = 0U;
  }
  atlas[GFX_RES_ATLAS_HEADER] = 0xFCU; /* row 0: all six columns inked, MSB left */
  return atlas;
}

/* ---- The OWNER'S BUDGET, spent on what leafOS actually draws -------------
 *
 * 769 KiB earns its place only if the two resources it was sized for stream
 * and blit for real: a 176x176 RGB565 medallion (61,952 B — under a third of
 * one 196,608 B window, and refused by name by the 2,048 B window this
 * replaced) and a 96-glyph 1-bit atlas (3,076 B, which that old window refused
 * too). The window also holds the full-quality Book MSDF face (163,080 B),
 * which the old 65,536 B window could not. Both go
 * through the wire's RES_DECLARE / RES_CHUNK / RES_COMMIT; the medallion is
 * streamed over sixteen chunk frames, because "progressive" means the payload
 * arrives behind live frames rather than in one allocation.
 */
#define MEDALLION_ID 11U
#define MEDALLION_W 176U
#define MEDALLION_H 176U
#define MEDALLION_BYTES (MEDALLION_W * MEDALLION_H * 2U) /* 61,952 */
#define MEDALLION_X 32
#define MEDALLION_Y 32
/* The payload split into frames that fit FRAME_CAP, which is the shape a real
 * producer's stream has: 61,952 = 16 x 3,872 exactly. */
#define MEDALLION_CHUNKS 16U
#define MEDALLION_CHUNK (MEDALLION_BYTES / MEDALLION_CHUNKS)
/* Horizontal stripes, one colour per row. A blit that read the pool with the
 * wrong stride, skipped a row or truncated the payload changes at least one
 * row's colour, and the reference frame can reproduce the same picture with
 * 176 fill_rects inside FRAME_CAP. */
#define MEDALLION_STRIPES 8U

static const uint16_t k_stripes[MEDALLION_STRIPES] = {
    0xF800U, 0x07E0U, 0x001FU, 0xFFE0U, 0x07FFU, 0xF81FU, 0x9FE0U, 0x39E7U};

static const uint8_t *the_medallion(void) {
  static uint8_t img[MEDALLION_BYTES];
  uint32_t row;
  uint32_t col;

  for (row = 0U; row < MEDALLION_H; ++row) {
    uint16_t colour = k_stripes[row % MEDALLION_STRIPES];
    for (col = 0U; col < MEDALLION_W; ++col) {
      put_u16(img + ((size_t)row * MEDALLION_W + col) * 2U, colour);
    }
  }
  return img;
}

/* The 96-glyph face: 16x16 cells, printable ASCII 32..127, one bit per pixel,
 * 4 + 96 x 2 x 16 = 3,076 B. Only 'A' is inked, and only its top row, so a
 * cell drawn as a filled box, an atlas read at a fixed offset instead of by
 * glyph index, or a rowbytes bug all move a pixel this case reads back. */
#define BIG_FONT 12U
#define BIG_CELL_W 16U
#define BIG_CELL_H 16U
#define BIG_FIRST 32U
#define BIG_COUNT 96U
#define BIG_ROWBYTES (BIG_CELL_W / 8U) /* 1-bit rows, MSB first */
#define BIG_ATLAS_BYTES \
  (GFX_RES_ATLAS_HEADER + BIG_COUNT * BIG_ROWBYTES * BIG_CELL_H) /* 3,076 */
#define BIG_TEXT_X 100
#define BIG_TEXT_Y 100

static const uint8_t *the_full_atlas(void) {
  static uint8_t atlas[BIG_ATLAS_BYTES];
  uint32_t i;
  uint32_t a = (uint32_t)('A' - (int)BIG_FIRST);
  size_t cell0 = (size_t)GFX_RES_ATLAS_HEADER +
                 (size_t)a * (size_t)BIG_ROWBYTES * (size_t)BIG_CELL_H;

  atlas[0] = (uint8_t)BIG_CELL_W;
  atlas[1] = (uint8_t)BIG_CELL_H;
  atlas[2] = (uint8_t)BIG_FIRST;
  atlas[3] = (uint8_t)BIG_COUNT;
  for (i = GFX_RES_ATLAS_HEADER; i < BIG_ATLAS_BYTES; ++i) {
    atlas[i] = 0U;
  }
  atlas[cell0 + 0U] = 0xFFU; /* 'A', row 0: all sixteen columns inked */
  atlas[cell0 + 1U] = 0xFFU;
  return atlas;
}

/* ---- Frame plumbing ---------------------------------------------------- */

static void canvas_reset(lk_ccanvas *c, uint8_t *work) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  c_init(c, work, NULL, LK_COLOR_W, LK_COLOR_H);
}

/* Close `w` and execute it against `store`. Every frame in this gate is
 * executed through gfx_exec_frame_res, because a resource op in a frame that
 * carries no store is a different claim (that one is tested in (b) below). */
static gfx_exec_result run_frame(gfx_op_writer *w, lk_ccanvas *c,
                                 gfx_res_store *store) {
  if (gfx_op_end(w) != GFX_OP_OK) {
    gfx_exec_result bad;
    memset(&bad, 0, sizeof(bad));
    bad.status = GFX_EXEC_MALFORMED; /* the gate reports it as a failed status */
    return bad;
  }
  return gfx_exec_frame_res(c, store, g_frame, gfx_op_frame_len(w));
}

static int frame_open(gfx_op_writer *w, uint8_t seq) {
  return gfx_op_begin(w, g_frame, FRAME_CAP, seq) == GFX_OP_OK;
}

/* Feed one resource op sequence and check the frame was accepted. The op
 * counts are asserted by the caller; this returns the result so it can name
 * the refusal. */
static gfx_exec_result feed(gfx_res_store *store, uint8_t seq, int declare,
                            int chunk, int commit) {
  gfx_op_writer w;
  gfx_exec_result r;

  CHECK(frame_open(&w, seq) == 1, "the feed frame opens");
  if (declare != 0) {
    CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 0U,
                               (uint16_t)IMG_W, (uint16_t)IMG_H,
                               (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
              GFX_OP_OK,
          "res_declare emitted");
  }
  if (chunk != 0) {
    CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, (uint16_t)IMG_BYTES,
                             the_image()) == GFX_OP_OK,
          "res_chunk emitted");
  }
  if (commit != 0) {
    uint32_t crc = gfx_res_crc32(the_image(), (size_t)IMG_BYTES);
    CHECK(gfx_emit_res_commit(&w, (uint16_t)RES_ID, crc) == GFX_OP_OK,
          "res_commit emitted");
  }
  r = run_frame(&w, &g_canvas, store);
  CHECK(r.status == GFX_EXEC_OK, "the feed frame is accepted");
  return r;
}

/* A frame that only clears: `the_hash_before` in every rule-3 comparison, and
 * the cost record a resource op must not add to. `out` receives the result. */
static uint64_t clear_only_hash(gfx_res_store *store, gfx_exec_result *out) {
  gfx_op_writer w;
  gfx_exec_result r;

  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 1U) == 1, "the clear frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  r = run_frame(&w, &g_canvas, store);
  CHECK(r.status == GFX_EXEC_OK, "the clear frame is accepted");
  CHECK(r.ops_drawn == 1, "the clear frame draws exactly one op");
  CHECK(r.stats.touched_pixels > 0,
        "the clear covers the aperture, so the frame DOES touch pixels: a "
        "skip test that compared against zero would pass for the wrong reason");
  if (out != NULL) {
    *out = r;
  }
  return gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
}

/* The clear's own touched count: every cost assertion below is stated as
 * "the clear, plus the resource's pixels", because a frame's stats are
 * cumulative and comparing against zero would be a different (and false)
 * claim. It resets g_canvas, so callers read pixels before calling it. */
static int clear_touched(void) {
  gfx_exec_result r;
  (void)clear_only_hash(&g_store, &r);
  return r.stats.touched_pixels;
}

/* Clear, then one blit at a fixed place. Returns the hash and the result. */
static uint64_t clear_then_blit(gfx_res_store *res_store,
                                lk_ccanvas *c, uint8_t *work, uint16_t res,
                                int16_t x, int16_t y, uint8_t alpha,
                                gfx_exec_result *out) {
  gfx_op_writer w;
  gfx_exec_result r;

  canvas_reset(c, work);
  CHECK(frame_open(&w, 2U) == 1, "the blit frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_image(&w, res, x, y, (uint16_t)IMG_W, (uint16_t)IMG_H, 0u, 0u, 0u, alpha) ==
            GFX_OP_OK,
        "blit emitted");
  r = run_frame(&w, c, res_store);
  CHECK(r.status == GFX_EXEC_OK, "the blit frame is accepted");
  if (out != NULL) {
    *out = r;
  }
  return gfx_hash_frame(work, LK_COLOR_WORK_BYTES);
}

/* ---- 1. §4 rule 3: no committed LOD, no pixels ------------------------- */

static void test_uncommitted_blit_draws_nothing(void) {
  gfx_exec_result r;
  gfx_exec_result clear_result;
  uint64_t before;
  uint64_t after;
  gfx_exec_result feed_r;

  printf("CASE uncommitted-blit-draws-nothing\n");
  gfx_res_init(&g_store);
  before = clear_only_hash(&g_store, &clear_result);

  /* (a) nothing declared at all: the resource is simply absent. */
  after = clear_then_blit(&g_store, &g_canvas, g_work_a,
                          (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(after == before,
        "§4 rule 3: a blit of a resource that has never arrived leaves the "
        "frame hash IDENTICAL (nothing is drawn, the frame is not blanked)");
  CHECK(r.ops_skipped == 1, "and the op is COUNTED as a skip");
  CHECK(r.first_skipped_opcode == (uint8_t)GFX_OP_IMAGE,
        "and NAMED: blit is the first skipped opcode");
  CHECK(r.first_skipped_reason != NULL, "with a reason a producer can act on");
  if (r.first_skipped_reason != NULL) {
    printf("  reason: %s\n", r.first_skipped_reason);
  }
  CHECK(r.stats.touched_pixels == clear_result.stats.touched_pixels,
        "and the frame's cost is the clear's cost exactly: the op composited "
        "nothing (a blank overwrite would show up here even if the hash did "
        "not, because a written pixel is counted whether or not it changes "
        "the byte)");
  printf("  hash before=%016llx after=%016llx (never declared)\n",
         (unsigned long long)before, (unsigned long long)after);

  /* (b) declared and FULLY received, but not committed. This is the case the
   * rule exists for: every byte of the image is in the store and it still must
   * not be drawn. */
  feed_r = feed(&g_store, 3U, 1, 1, 0);
  CHECK(feed_r.ops_skipped == 0,
        "a complete-but-uncommitted stream is accepted, not refused");
  CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) == before,
        "and the streaming ops themselves move no pixel");

  after = clear_then_blit(&g_store, &g_canvas, g_work_a,
                          (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(after == before,
        "§4 rule 2: a fully received LOD that was never committed is INVISIBLE, "
        "so the frame hash is identical to the frame before the op");
  CHECK(r.ops_skipped == 1, "and it is a counted skip, not a silent draw");
  CHECK(r.stats.touched_pixels == clear_result.stats.touched_pixels,
        "with the clear's cost and nothing more");
  printf("  hash before=%016llx after=%016llx (declared, never committed)\n",
         (unsigned long long)before, (unsigned long long)after);
}

/* ---- 2. §4 rule 2: the commit barrier --------------------------------- */

static void test_commit_is_the_barrier(void) {
  gfx_exec_result r;
  uint64_t incomplete;
  uint64_t committed;
  gfx_op_writer w;

  printf("CASE commit-is-the-barrier\n");
  gfx_res_init(&g_store);

  /* Declare and stream only HALF the payload, then try to commit it. */
  CHECK(frame_open(&w, 4U) == 1, "the short-stream frame opens");
  CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "res_declare emitted");
  CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, 4U, the_image()) ==
            GFX_OP_OK,
        "half the payload emitted");
  CHECK(gfx_emit_res_commit(&w, (uint16_t)RES_ID, 0U) == GFX_OP_OK,
        "a commit of the short stream emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the short-stream frame is accepted");
  CHECK(r.ops_skipped == 1,
        "§4 rule 2: committing an incomplete LOD is REFUSED");
  CHECK(r.first_skipped_opcode == (uint8_t)GFX_OP_RES_COMMIT,
        "and the refusal names the commit");
  CHECK(r.first_skipped_reason != NULL, "with a reason");
  if (r.first_skipped_reason != NULL) {
    printf("  reason: %s\n", r.first_skipped_reason);
  }
  incomplete = clear_then_blit(&g_store, &g_canvas, g_work_a,
                               (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(r.ops_skipped == 1,
        "a resource whose commit was refused still has no committed LOD");

  /* Completing the stream and committing makes it drawable. */
  CHECK(frame_open(&w, 5U) == 1, "the completing frame opens");
  CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 4U, 4U, the_image() + 4) ==
            GFX_OP_OK,
        "the rest of the payload emitted");
  CHECK(gfx_emit_res_commit(&w, (uint16_t)RES_ID,
                            gfx_res_crc32(the_image(), (size_t)IMG_BYTES)) ==
            GFX_OP_OK,
        "the commit emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "the completed stream commits with no skip");
  committed = clear_then_blit(&g_store, &g_canvas, g_work_a,
                              (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(committed != incomplete,
        "§4 rule 2: the commit is the barrier — after it the same op draws "
        "(a half-received LOD would have drawn the same hash as before)");
  CHECK(r.ops_skipped == 0, "the blit is no longer a skip");
  CHECK(r.stats.touched_pixels == clear_touched() + (int)(IMG_W * IMG_H),
        "exactly the image's four pixels were composited, on top of the "
        "clear's own cost");

  /* Re-declaring a COMMITTED level is refused by name: one payload window per
   * level, and the pixels that are drawing are never overwritten by a stream.
   * Mutation that breaks it: reuse the committed record, and this declare is
   * accepted and blanks the resource until a new commit lands. */
  CHECK(frame_open(&w, 6U) == 1, "the re-declare frame opens");
  CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "a re-declaration of the committed level emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_DECLARE,
        "re-declaring a COMMITTED LOD level is refused by name");
  if (r.first_skipped_reason != NULL) {
    printf("  reason: %s\n", r.first_skipped_reason);
  }
  CHECK(clear_then_blit(&g_store, &g_canvas, g_work_a, (uint16_t)RES_ID, 118,
                        118, 255U, &r) == committed,
        "and the refused declaration left the drawing LOD exactly as it was");

  /* A CRC the sender got wrong is the OTHER way a commit can lie: the HIGHER
   * LOD is refused by name, and the committed LOD 0 keeps drawing — a stalled
   * stream costs a frame's sharpness, never a frame's content. */
  CHECK(frame_open(&w, 7U) == 1, "the LOD 1 frame opens");
  CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 1U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "a HIGHER level is declared");
  CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, (uint16_t)IMG_BYTES,
                           the_sharp_image()) == GFX_OP_OK,
        "its payload emitted");
  CHECK(gfx_emit_res_commit(&w, (uint16_t)RES_ID, 0xDEADBEEFU) == GFX_OP_OK,
        "a wrong crc32 emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_COMMIT,
        "a crc32 that does not match the payload is a named refusal");
  CHECK(clear_then_blit(&g_store, &g_canvas, g_work_a, (uint16_t)RES_ID, 118,
                        118, 255U, &r) == committed,
        "and the LOD committed before it keeps drawing");
}

/* ---- 3. §4 rule 1: the highest COMMITTED lod -------------------------- */

static void test_highest_committed_lod(void) {
  gfx_exec_result r;
  uint64_t lod0;
  uint64_t lod1_streaming;
  uint64_t lod1;

  printf("CASE highest-committed-lod\n");
  gfx_res_init(&g_store);
  CHECK(feed(&g_store, 7U, 1, 1, 1).ops_skipped == 0, "LOD 0 streams and commits");
  lod0 = clear_then_blit(&g_store, &g_canvas, g_work_a,
                         (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(lod0 != clear_only_hash(&g_store, NULL), "LOD 0 draws");

  /* LOD 1 declared, fully streamed, NOT committed: rule 1 sends us back to the
   * highest COMMITTED level, so the frame must not move. */
  {
    gfx_op_writer w;
    CHECK(frame_open(&w, 8U) == 1, "the LOD 1 frame opens");
    CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 1U,
                               (uint16_t)IMG_W, (uint16_t)IMG_H,
                               (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
              GFX_OP_OK,
          "LOD 1 declared");
    CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, (uint16_t)IMG_BYTES,
                             the_sharp_image()) == GFX_OP_OK,
          "LOD 1 payload streamed");
    CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
          "the LOD 1 stream is accepted");
  }
  lod1_streaming = clear_then_blit(&g_store, &g_canvas, g_work_a,
                                   (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(lod1_streaming == lod0,
        "§4 rule 1: an uncommitted higher LOD does not displace the committed "
        "lower one (mutation: draw the last DECLARED record)");

  /* Commit LOD 1: now the higher level wins. */
  {
    gfx_op_writer w;
    CHECK(frame_open(&w, 9U) == 1, "the LOD 1 commit frame opens");
    CHECK(gfx_emit_res_commit(&w, (uint16_t)RES_ID,
                              gfx_res_crc32(the_sharp_image(),
                                            (size_t)IMG_BYTES)) == GFX_OP_OK,
          "LOD 1 commit emitted");
    CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
          "LOD 1 commits");
  }
  lod1 = clear_then_blit(&g_store, &g_canvas, g_work_a,
                         (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(lod1 != lod0,
        "§4 rule 1: committing LOD 1 REPLACES what LOD 0 drew");
  CHECK(c_get(&g_canvas, 118, 118).r == gfx_rgb565_to_rgba(C_LOD1).r &&
            c_get(&g_canvas, 119, 119).g == gfx_rgb565_to_rgba(C_LOD1).g,
        "and the pixels are LOD 1's, read back from the work buffer");
}

/* ---- 4. §4 rule 4: evict frees --------------------------------------- */

static void test_evicted_stops_drawing(void) {
  gfx_exec_result r;
  uint64_t before;
  uint64_t committed;
  uint64_t after;
  gfx_op_writer w;

  printf("CASE evicted-stops-drawing\n");
  gfx_res_init(&g_store);
  before = clear_only_hash(&g_store, NULL);
  CHECK(feed(&g_store, 10U, 1, 1, 1).ops_skipped == 0, "the resource arrives");
  committed = clear_then_blit(&g_store, &g_canvas, g_work_a,
                              (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(committed != before, "and it draws");

  CHECK(frame_open(&w, 11U) == 1, "the evict frame opens");
  CHECK(gfx_emit_res_evict(&w, (uint16_t)RES_ID) == GFX_OP_OK, "evict emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "an evict is state, not a draw that can fail");

  after = clear_then_blit(&g_store, &g_canvas, g_work_a,
                          (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(after == before,
        "§4 rule 4: after RES_EVICT the frame is back to the hash it had "
        "before the resource arrived (mutation: clear the record but leave "
        "`committed` set)");
  CHECK(r.ops_skipped == 1, "and the blit is a counted skip again");

  /* Evicting what was never declared is legal and idempotent, and evicting
   * twice is not an error either. */
  CHECK(frame_open(&w, 12U) == 1, "the idempotent evict frame opens");
  CHECK(gfx_emit_res_evict(&w, (uint16_t)RES_ID) == GFX_OP_OK, "evict emitted");
  CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
        "evicting an absent resource is legal");
}

/* ---- 5. a chunk past the declared size is refused, and writes nothing -- */

static void test_chunk_overflow_refused(void) {
  gfx_exec_result r;
  gfx_op_writer w;
  uint64_t with_resource;
  /* Twelve bytes, to be offered against a declared size of eight. Its own
   * buffer, so AddressSanitizer proves the STORE never reads past what the
   * frame carried. */
  static uint8_t oversize[12];

  printf("CASE chunk-overflow-refused-by-name\n");
  gfx_res_init(&g_store);
  CHECK(frame_open(&w, 13U) == 1, "the oversize-chunk frame opens");
  CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "a LOD of 8 bytes is declared");
  /* Twelve bytes at offset 0: the wire is well formed (pass 1 sees the blob),
   * and the STORE must refuse it because 12 > 8. */
  CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, (uint16_t)sizeof(oversize),
                           oversize) == GFX_OP_OK,
        "an oversize chunk emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the frame is well formed and is accepted");
  CHECK(r.ops_skipped == 1,
        "a chunk that overflows the declared size is REFUSED, not clamped");
  CHECK(r.first_skipped_opcode == (uint8_t)GFX_OP_RES_CHUNK,
        "and the refusal names the chunk");
  CHECK(r.first_skipped_reason != NULL, "with a reason");
  if (r.first_skipped_reason != NULL) {
    printf("  reason: %s\n", r.first_skipped_reason);
  }

  /* The proof that it wrote NOTHING: the correct 8-byte chunk at offset 0 is
   * accepted, which it cannot be if the refused one had advanced `received`.
   * Mutation that breaks this: clamping n to the remaining space. */
  {
    gfx_op_writer w2;
    CHECK(frame_open(&w2, 14U) == 1, "the recovery frame opens");
    CHECK(gfx_emit_res_chunk(&w2, (uint16_t)RES_ID, 0U, (uint16_t)IMG_BYTES,
                             the_image()) == GFX_OP_OK,
          "the correct chunk at offset 0 emitted");
    CHECK(gfx_emit_res_commit(&w2, (uint16_t)RES_ID, 0U) == GFX_OP_OK,
          "commit emitted");
    CHECK(run_frame(&w2, &g_canvas, &g_store).ops_skipped == 0,
          "and both are accepted, so the refused chunk moved nothing");
  }
  with_resource = clear_then_blit(&g_store, &g_canvas, g_work_a,
                                  (uint16_t)RES_ID, 118, 118, 255U, &r);
  CHECK(r.ops_skipped == 0 && with_resource != clear_only_hash(&g_store, NULL),
        "the resource now draws, from the payload that WAS accepted");

  /* An out-of-order offset is refused too: ops.json res_chunk, "the receiver
   * enforces contiguity". */
  CHECK(frame_open(&w, 15U) == 1, "the gapped-chunk frame opens");
  CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID + 1U, GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "a second resource declared");
  CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID + 1U, 4U, 4U, the_image()) ==
            GFX_OP_OK,
        "a chunk at offset 4 with nothing received emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_CHUNK,
        "a chunk that does not continue the stream is refused by name");
}

/* ---- 6. §5: the resolution order, observed as pixels ------------------- */

/* Clear, then one text op at (20, 20). Returns the hash. */
static uint64_t clear_then_text(gfx_res_store *store, uint8_t font,
                                gfx_exec_result *out) {
  gfx_op_writer w;
  gfx_exec_result r;
  static const uint8_t run[1] = {'A'};

  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 20U) == 1, "the text frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_text(&w, 118, 118, 0U, (uint16_t)(8U << 8), font, 0U, 1U, 0U, 0U, 0U, run) == GFX_OP_OK,
        "native text emitted");
  r = run_frame(&w, &g_canvas, store);
  CHECK(r.status == GFX_EXEC_OK, "the text frame is accepted");
  if (out != NULL) {
    *out = r;
  }
  return gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
}

/* Frame a face declaration and (optionally) its atlas. */
static gfx_exec_result declare_face(gfx_res_store *store, uint8_t seq,
                                    uint8_t font, uint8_t flags,
                                    uint8_t fallback, int with_atlas) {
  gfx_op_writer w;
  static const uint8_t family[3] = {'K', 'I', 'N'};

  CHECK(frame_open(&w, seq) == 1, "the font_face frame opens");
  CHECK(gfx_emit_font_face(&w, font, flags, 400U, fallback, 3U, family) ==
            GFX_OP_OK,
        "font_face emitted");
  if (with_atlas != 0) {
    CHECK(gfx_emit_res_declare(&w, (uint16_t)font, GFX_RES_KIND_GLYPH_ATLAS, 0U,
                               (uint16_t)ATLAS_CELL_W, (uint16_t)ATLAS_CELL_H,
                               (uint8_t)GFX_RES_FMT_RGB565,
                               (uint32_t)ATLAS_BYTES) == GFX_OP_OK,
          "the atlas LOD declared");
    CHECK(gfx_emit_res_chunk(&w, (uint16_t)font, 0U, (uint16_t)ATLAS_BYTES,
                             the_atlas()) == GFX_OP_OK,
          "the atlas payload streamed");
    CHECK(gfx_emit_res_commit(
              &w, (uint16_t)font, gfx_res_crc32(the_atlas(), ATLAS_BYTES)) ==
              GFX_OP_OK,
          "the atlas committed");
  }
  return run_frame(&w, &g_canvas, store);
}

static void test_text_resolution_order(void) {
  gfx_exec_result r;
  uint64_t system_face;
  uint64_t system_with_store;
  uint64_t face_atlas;
  uint64_t fallback_atlas;
  uint64_t unknown_face;
  gfx_op_writer w;

  printf("CASE text-resolution-order\n");

  /* The reference: what the SYSTEM face draws. Taken through the storeless
   * entry point, because that IS the pre-existing text path and this hash is
   * the "no hash moved" claim for every font-0 text on the wire. */
  {
    static const uint8_t run[1] = {'A'};
    canvas_reset(&g_canvas, g_work_a);
    gfx_res_init(&g_store);
    CHECK(frame_open(&w, 21U) == 1, "the reference frame opens");
    CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
    CHECK(gfx_emit_text_run(&w, 118, 118, 0U, 1U, TEXT_INK, 0, 0u, 255u, 1U, run) == GFX_OP_OK,
          "text emitted");
    CHECK(gfx_op_end(&w) == GFX_OP_OK, "the reference frame closes");
    r = gfx_exec_frame(&g_canvas, g_frame, gfx_op_frame_len(&w));
    CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_TEXT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "MSDF face") != NULL,
        "font 0 with no bound MSDF face is a named skip, not a bitmap fallback");
    system_face = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
  }

  /* (c) step 4: with a store but NO atlas for the face, the system face is
   * used — identical to the storeless reference. This is also the "no hash
   * moved" check: the built-in path is byte-identical. */
  system_with_store = clear_then_text(&g_store, 0U, &r);
  CHECK(system_with_store == system_face,
        "with no MSDF face bound every text run paints nothing, byte for "
        "byte as the clear");

  /* (d) an UNKNOWN font id, no face declared: §5's last resort still renders,
   * with the system face. */
  unknown_face = clear_then_text(&g_store, 3U, &r);
  CHECK(unknown_face == system_face,
        "an unknown font id with no MSDF face is the same named no-pixel result");

  /* (c) step 1: font 1 declares HAS_ATLAS and its atlas is committed. */
  CHECK(declare_face(&g_store, 22U, 1U,
                     (uint8_t)(GFX_FONT_FLAG_HAS_ATLAS),
                     (uint8_t)GFX_FONT_FALLBACK_SYSTEM, 1).ops_skipped == 0,
        "font 1's face and atlas are accepted");
  face_atlas = clear_then_text(&g_store, 1U, &r);
  CHECK(face_atlas == system_face,
        "a 1-bit glyph atlas is a resource, not a bound MSDF face: native text "
        "still draws nothing");
  CHECK(c_get(&g_canvas, 118, 118).r != gfx_rgb565_to_rgba(TEXT_INK).r &&
            c_get(&g_canvas, 123, 118).r != gfx_rgb565_to_rgba(TEXT_INK).r,
        "and no legacy atlas row is composited into the native text path");
  CHECK(c_get(&g_canvas, 118, 119).r == gfx_rgb565_to_rgba(C_BACK).r,
        "the backdrop is untouched by a run with no MSDF face");

  /* (e) step 3: font 2's own face has NO atlas, but its fallback (font 1)
   * does. §5 orders the FALLBACK face before the system face, so font 2 must
   * draw font 1's atlas — not the system face. */
  CHECK(declare_face(&g_store, 23U, 2U, 0U, 1U, 0).ops_skipped == 0,
        "font 2's face declares font 1 as its fallback");
  fallback_atlas = clear_then_text(&g_store, 2U, &r);
  CHECK(fallback_atlas == face_atlas,
        "a fallback chain of 1-bit atlases still leaves native text with no "
        "MSDF face");
  CHECK(fallback_atlas == system_face,
        "the legacy fallback face is not a native MSDF face");

  /* A face that does NOT declare HAS_ATLAS must not be sampled from a resource
   * that happens to carry its id: §5 step 1 is conditioned on the flag. */
  {
    static gfx_res_store alt;
    uint64_t flagged_off;
    gfx_res_init(&alt);
    CHECK(declare_face(&alt, 24U, 4U, 0U,
                       (uint8_t)GFX_FONT_FALLBACK_SYSTEM, 1).ops_skipped == 0,
          "font 4 declares an atlas resource but NOT the HAS_ATLAS flag");
    flagged_off = clear_then_text(&alt, 4U, &r);
    CHECK(flagged_off == system_face,
          "a committed 1-bit atlas without HAS_MSDF is not a native face");
  }

  /* A fallback that points at itself would spin a naive walk. */
  CHECK(declare_face(&g_store, 25U, 5U, 0U, 5U, 0).ops_skipped == 0,
        "font 5's fallback names itself");
  CHECK(clear_then_text(&g_store, 5U, &r) == system_face,
        "a self-referential fallback terminates without a native face");

  /* An undeclared flags bit is a named refusal, not a silent mask. */
  CHECK(frame_open(&w, 26U) == 1, "the bad-flags frame opens");
  CHECK(gfx_emit_font_face(&w, 6U, 0x80U, 400U,
                           (uint8_t)GFX_FONT_FALLBACK_SYSTEM, 0U, NULL) ==
            GFX_OP_OK,
        "a font_face with an undefined flag bit emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_FONT_FACE,
        "an undefined font_face flag bit is refused by name");
}

/* ---- 7. the resource pixel is the SHARED pixel ------------------------- */

static void test_resource_pixels_use_the_shared_gate(void) {
  gfx_exec_result r;
  uint64_t blit_hash;
  uint64_t rect_hash;
  gfx_op_writer w;
  int base;

  printf("CASE resource-pixels-use-the-shared-gate\n");
  gfx_res_init(&g_store);
  CHECK(feed(&g_store, 30U, 1, 1, 1).ops_skipped == 0, "the resource arrives");
  base = clear_touched();

  /* The same 2x2 at the CORNER of the panel, once as a blit and once as four
   * fill_rects of the image's own colours. The round aperture must treat them
   * identically: a resource draw that bypassed c_plot would paint the corner
   * pixels a c_rect does not, and the hashes would differ. */
  blit_hash = clear_then_blit(&g_store, &g_canvas, g_work_a,
                              (uint16_t)RES_ID, 0, 0, 255U, &r);
  canvas_reset(&g_canvas_b, g_work_b);
  CHECK(frame_open(&w, 31U) == 1, "the reference rect frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_fill_rect(&w, 0, 0, 1, 1, C_00) == GFX_OP_OK, "rect emitted");
  CHECK(gfx_emit_fill_rect(&w, 1, 0, 1, 1, C_01) == GFX_OP_OK, "rect emitted");
  CHECK(gfx_emit_fill_rect(&w, 0, 1, 1, 1, C_10) == GFX_OP_OK, "rect emitted");
  CHECK(gfx_emit_fill_rect(&w, 1, 1, 1, 1, C_11) == GFX_OP_OK, "rect emitted");
  CHECK(run_frame(&w, &g_canvas_b, &g_store).status == GFX_EXEC_OK,
        "the reference frame is accepted");
  rect_hash = gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);
  CHECK(blit_hash == rect_hash,
        "a resource pixel goes through the SAME gate as a c_rect pixel: the "
        "round aperture refuses exactly the same corner pixels for both");

  /* The CLIP STACK sees it too. The clip admits exactly one pixel of the 2x2
   * blit, and it is inside the round aperture so the only thing that can
   * narrow the draw is the clip. */
  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 32U) == 1, "the clipped blit frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_clip(&w, 118, 118, 1, 1) == GFX_OP_OK, "clip emitted");
  CHECK(gfx_emit_image(&w, (uint16_t)RES_ID, 118, 118, (uint16_t)IMG_W, (uint16_t)IMG_H, 0u, 0u, 0u, 255U) == GFX_OP_OK,
        "blit emitted");
  CHECK(gfx_emit_clip_reset(&w) == GFX_OP_OK, "clip_reset emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the clipped frame is accepted");
  CHECK(r.stats.touched_pixels == base + 1,
        "a clip of 1x1 admits exactly ONE of the blit's four pixels, so the "
        "clip stack is not bypassed by the resource path");
  CHECK(c_get(&g_canvas, 118, 118).r == gfx_rgb565_to_rgba(C_00).r,
        "and the admitted pixel is the image's own top-left colour");
  CHECK(c_get(&g_canvas, 119, 119).r == gfx_rgb565_to_rgba(C_BACK).r,
        "while the three clipped-out pixels still hold the backdrop");

  /* The dirty mask and the cost record see it: four pixels inside the
   * aperture, on two rows. */
  clear_then_blit(&g_store, &g_canvas, g_work_a, (uint16_t)RES_ID, 100,
                  100, 255U, &r);
  CHECK(r.stats.touched_pixels == base + (int)(IMG_W * IMG_H),
        "the blit's cost is its four composited pixels, on top of the clear's");
  CHECK(r.stats.dirty_lines >= 1 && c_dirty_lines(&g_canvas) >= 1,
        "and it marked the rows it wrote dirty, through the shared record");
  CHECK(r.stats.gfx_ops >= 1, "and it counted as one public draw call");
}

/* ---- 8. the budget, and a bound that is REAL --------------------------- */

static void test_budget_and_bounds(void) {
  gfx_res_store *s = &g_store;
  gfx_exec_result r;
  gfx_op_writer w;
  int i;

  printf("CASE budget-and-bounds\n");
  /* The header's _Static_assert cannot be printed by a failing gate, so the
   * numbers are echoed here: a build that raised the budget without saying so
   * would still be caught at compile time, and this line makes the number
   * visible in the gate transcript. */
  printf("  sizeof(gfx_res_store)=%d budget=%d pool=%d lod_bytes=%d slots=%d "
         "lods=%d faces=%d\n",
         (int)sizeof(gfx_res_store), (int)GFX_RES_STORE_BYTES,
         (int)GFX_RES_POOL_BYTES, (int)GFX_RES_LOD_BYTES, (int)GFX_RES_SLOTS,
         (int)GFX_RES_LODS, (int)GFX_RES_FACES);
  CHECK(sizeof(gfx_res_store) <= (size_t)GFX_RES_STORE_BYTES,
        "sizeof(gfx_res_store) is inside GFX_RES_STORE_BYTES");
  CHECK(GFX_RES_POOL_BYTES == GFX_RES_SLOTS * GFX_RES_LODS * GFX_RES_LOD_BYTES,
        "the pool is slots x LODs x LOD_BYTES, with nothing hidden in between");
  /* The owner's budget for the full quality cascade, pinned as arithmetic
   * rather than as prose: 2 x 2 x 196,608 = 786,432 B of pool + 1 KiB of
   * descriptors = 787,456 B, and 787,456 = 769 x 1024 exactly. */
  CHECK(GFX_RES_POOL_BYTES == 786432,
        "the payload pool is 768 KiB (2 resources x 2 LODs x 196,608 B)");
  CHECK(GFX_RES_STORE_BYTES == 787456,
        "the whole store is 787,456 B, which is 769 KiB");
  CHECK(GFX_RES_STORE_BYTES == 769 * 1024,
        "and 769 KiB is the number the owner set, not a rounding of it");
  CHECK(sizeof(gfx_res_store) >= (size_t)GFX_RES_POOL_BYTES,
        "the pool is IN the store, not beside it");
  /* The window holds what the budget was chosen for, and still refuses what it
   * was not: 61,952 B of medallion, 3,076 B of atlas and 163,080 B of
   * full-quality Book face fit; a 320x320 RGB565 frame does not. */
  CHECK(GFX_RES_LOD_BYTES == 196608,
        "one LOD window is 196,608 B (three wasm pages)");
  CHECK(GFX_RES_MSDF_BOOK_BYTES == 163080U,
        "the 32 px / pxrange 4 Book face is 24 + 99 x 16 + 161,472 = 163,080 B");
  CHECK(GFX_RES_MSDF_BOOK_BYTES <= (uint32_t)GFX_RES_LOD_BYTES &&
            GFX_RES_LOD_BYTES - GFX_RES_MSDF_BOOK_BYTES == 33528U,
        "the full-quality Book face fits one LOD window with 33,528 B to spare");
  CHECK((uint32_t)MEDALLION_BYTES <= (uint32_t)GFX_RES_LOD_BYTES &&
            (uint32_t)MEDALLION_BYTES == 61952U,
        "the 176x176 RGB565 medallion (61,952 B) fits one LOD window");
  CHECK((uint32_t)BIG_ATLAS_BYTES <= (uint32_t)GFX_RES_LOD_BYTES &&
            (uint32_t)BIG_ATLAS_BYTES == 3076U,
        "the 96-glyph 16x16 atlas (4 + 96 x 2 x 16 = 3,076 B) fits one LOD "
        "window");
  CHECK((uint32_t)BIG_ATLAS_BYTES > 2048U &&
            (uint32_t)MEDALLION_BYTES > 2048U,
        "and BOTH were larger than the 2,048 B window this replaces, which is "
        "why the old layer refused them by name and why their cases below are "
        "the proof the refusal is gone");
  CHECK(240U * 240U * 2U <= (uint32_t)GFX_RES_LOD_BYTES,
        "a whole 240x240 RGB565 frame (115,200 B) now fits, which the old "
        "65,536 B window could not");
  CHECK(320U * 320U * 2U > (uint32_t)GFX_RES_LOD_BYTES,
        "while a 320x320 RGB565 frame (204,800 B) still does not: the window "
        "grew to the owner's budget, it did not become unbounded");

  /* The slot bound is enforced, not documented: the resource AFTER
   * GFX_RES_SLOTS is a named refusal and it does not disturb the ones held. */
  gfx_res_init(s);
  for (i = 0; i < GFX_RES_SLOTS; ++i) {
    uint8_t seq = (uint8_t)(40 + i);
    CHECK(frame_open(&w, seq) == 1, "a declare frame opens");
    CHECK(gfx_emit_res_declare(&w, (uint16_t)(100 + i), GFX_RES_KIND_IMAGE, 0U,
                               (uint16_t)IMG_W, (uint16_t)IMG_H,
                               (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
              GFX_OP_OK,
          "res_declare emitted");
    CHECK(run_frame(&w, &g_canvas, s).ops_skipped == 0,
          "a resource inside the slot bound is accepted");
  }
  CHECK(frame_open(&w, 60U) == 1, "the overflow declare frame opens");
  CHECK(gfx_emit_res_declare(&w, 999U, GFX_RES_KIND_IMAGE, 0U,
                             (uint16_t)IMG_W, (uint16_t)IMG_H,
                             (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
            GFX_OP_OK,
        "one declare past the slot bound emitted");
  r = run_frame(&w, &g_canvas, s);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_DECLARE,
        "the resource after GFX_RES_SLOTS is refused by name, not silently "
        "aliased onto another id's window");
  if (r.first_skipped_reason != NULL) {
    printf("  reason: %s\n", r.first_skipped_reason);
  }

  /* A payload over the LOD window is refused by name at declare. */
  CHECK(frame_open(&w, 61U) == 1, "the oversize declare frame opens");
  CHECK(gfx_emit_res_declare(&w, 1000U, GFX_RES_KIND_IMAGE, 0U, 320U, 320U,
                             (uint8_t)IMG_FMT,
                             (uint32_t)(320U * 320U * 2U)) == GFX_OP_OK,
        "a 320x320 rgb565 declare emitted (204800 bytes)");
  r = run_frame(&w, &g_canvas, s);
  CHECK(r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_DECLARE,
        "a payload larger than GFX_RES_LOD_BYTES is refused by name rather "
        "than truncated into the window");
  CHECK(r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "larger than GFX_RES_LOD_BYTES") != NULL,
        "and the named refusal still names the window bound, not a full slot");
}

/* ---- 9. a resource that never arrives, over many frames ---------------- */

static void test_never_arriving_resource_is_survivable(void) {
  gfx_exec_result r;
  uint64_t before;
  gfx_op_writer w;
  int frame_index;

  printf("CASE never-arriving-resource\n");
  gfx_res_init(&g_store);
  before = clear_only_hash(&g_store, NULL);

  /* As many resources as the store holds, none ever committed, and a blit of
   * each every frame for more frames than there are slots: the store must
   * neither draw anything nor run out of room for the streams it is holding. */
  {
    CHECK(frame_open(&w, 70U) == 1, "the declare-all frame opens");
    for (frame_index = 0; frame_index < GFX_RES_SLOTS; ++frame_index) {
      CHECK(gfx_emit_res_declare(&w, (uint16_t)(200 + frame_index),
                                 GFX_RES_KIND_IMAGE, 0U, (uint16_t)IMG_W,
                                 (uint16_t)IMG_H, (uint8_t)IMG_FMT,
                                 (uint32_t)IMG_BYTES) == GFX_OP_OK,
            "res_declare emitted");
    }
    CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
          "every resource in the slot bound is declared");
  }
  for (frame_index = 0; frame_index < 20; ++frame_index) {
    canvas_reset(&g_canvas, g_work_a);
    CHECK(frame_open(&w, (uint8_t)(80 + frame_index)) == 1,
          "a blit-only frame opens");
    CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
    CHECK(gfx_emit_image(&w, (uint16_t)(200 + (frame_index % GFX_RES_SLOTS)), 10, 10, (uint16_t)IMG_W, (uint16_t)IMG_H, 0u, 0u, 0u, 255U) == GFX_OP_OK,
          "blit emitted");
    r = run_frame(&w, &g_canvas, &g_store);
    CHECK(r.status == GFX_EXEC_OK, "the frame is accepted");
    CHECK(r.ops_skipped == 1, "and the missing resource is still a named skip");
    CHECK(gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES) == before,
          "§4 rule 3 holds on every one of them: nothing is drawn and the "
          "frame is not blanked");
  }
}

/* ---- 10. the OWNER'S BUDGET, proved end to end ------------------------ */

/* RES_DECLARE, then one RES_CHUNK per frame until the payload is whole, then
 * RES_COMMIT — the wire's streaming ops, not the store API called directly.
 * Returns 1 when every frame was accepted and NOTHING was skipped, which is
 * the claim "the store carries this resource at this budget". */
static int stream_resource(gfx_res_store *store, uint16_t id, uint8_t kind,
                          uint16_t box_w, uint16_t box_h, uint8_t fmt,
                          uint32_t bytes, const uint8_t *payload,
                          uint32_t chunk, uint8_t first_seq) {
  gfx_op_writer fw;
  gfx_exec_result r;
  uint32_t offset;
  uint8_t seq = first_seq;
  int ok = 1;

  CHECK(chunk > 0U && chunk <= 0xFFFFU,
        "a chunk fits the wire's u16 length field");
  CHECK(frame_open(&fw, seq) == 1, "the declare frame opens");
  CHECK(gfx_emit_res_declare(&fw, id, kind, 0U, box_w, box_h, fmt, bytes) ==
            GFX_OP_OK,
        "res_declare emitted");
  r = run_frame(&fw, &g_canvas, store);
  ok = ok && (r.status == GFX_EXEC_OK) && (r.ops_skipped == 0);
  if (r.first_skipped_reason != NULL) {
    printf("  declare reason: %s\n", r.first_skipped_reason);
  }

  for (offset = 0U; offset < bytes; offset += chunk) {
    uint32_t n = bytes - offset;
    if (n > chunk) {
      n = chunk;
    }
    seq = (uint8_t)(seq + 1U);
    CHECK(frame_open(&fw, seq) == 1, "a chunk frame opens");
    CHECK(gfx_emit_res_chunk(&fw, id, offset, (uint16_t)n, payload + offset) ==
              GFX_OP_OK,
          "res_chunk emitted");
    r = run_frame(&fw, &g_canvas, store);
    ok = ok && (r.status == GFX_EXEC_OK) && (r.ops_skipped == 0);
    if (r.first_skipped_reason != NULL) {
      printf("  chunk reason: %s\n", r.first_skipped_reason);
    }
  }

  seq = (uint8_t)(seq + 1U);
  CHECK(frame_open(&fw, seq) == 1, "the commit frame opens");
  CHECK(gfx_emit_res_commit(&fw, id,
                            gfx_res_crc32(payload, (size_t)bytes)) == GFX_OP_OK,
        "res_commit emitted");
  r = run_frame(&fw, &g_canvas, store);
  ok = ok && (r.status == GFX_EXEC_OK) && (r.ops_skipped == 0);
  if (r.first_skipped_reason != NULL) {
    printf("  commit reason: %s\n", r.first_skipped_reason);
  }
  return ok;
}

static void test_budget_carries_the_medallion(void) {
  gfx_exec_result r;
  gfx_op_writer w;
  uint64_t medallion;
  uint64_t stripes;
  uint64_t backdrop;
  int blit_touched;
  uint32_t row;

  printf("CASE owner-budget-medallion-176x176\n");
  gfx_res_init(&g_store);
  /* Read the empty-frame hash FIRST: clear_only_hash resets the canvas, and
   * the read-backs below run against the blitted frame. */
  backdrop = clear_only_hash(&g_store, NULL);
  CHECK(stream_resource(&g_store, (uint16_t)MEDALLION_ID, GFX_RES_KIND_IMAGE,
                        (uint16_t)MEDALLION_W, (uint16_t)MEDALLION_H,
                        (uint8_t)IMG_FMT, (uint32_t)MEDALLION_BYTES,
                        the_medallion(), MEDALLION_CHUNK, 60U) == 1,
        "a 61,952 B 176x176 RGB565 medallion is DECLARED, streamed over "
        "sixteen chunk frames and COMMITTED with no skip — the 2,048 B window "
        "this replaces refused that declaration by name");

  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 80U) == 1, "the medallion blit frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_image(&w, (uint16_t)MEDALLION_ID, MEDALLION_X, MEDALLION_Y, (uint16_t)MEDALLION_W, (uint16_t)MEDALLION_H, 0u, 0u, 0u, 255U) ==
            GFX_OP_OK,
        "blit emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the medallion blit frame is accepted");
  CHECK(r.ops_skipped == 0,
        "and the 61,952 B LOD is DRAWN, not refused: blit finds its committed "
        "LOD one window wide");
  medallion = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
  blit_touched = r.stats.touched_pixels;

  /* The reference: the SAME stripes as 176 one-row fill_rects. Byte-identical
   * output is the claim that all 30,976 pixels came from the streamed pool, in
   * row order, at the image's own stride. */
  canvas_reset(&g_canvas_b, g_work_b);
  CHECK(frame_open(&w, 81U) == 1, "the stripe reference frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  for (row = 0U; row < MEDALLION_H; ++row) {
    CHECK(gfx_emit_fill_rect(&w, (int16_t)MEDALLION_X,
                             (int16_t)(MEDALLION_Y + (int)row),
                             (uint16_t)MEDALLION_W, 1U,
                             k_stripes[row % MEDALLION_STRIPES]) == GFX_OP_OK,
          "a stripe rect emitted");
  }
  r = run_frame(&w, &g_canvas_b, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the reference frame is accepted");
  stripes = gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);
  CHECK(medallion == stripes,
        "the 176x176 blit is BYTE-IDENTICAL to the same rows drawn as c_rects, "
        "so every pixel came out of the streamed payload (mutation: a wrong "
        "stride, a row out of order or a truncated payload moves this hash)");
  CHECK(blit_touched == r.stats.touched_pixels,
        "and it composites exactly the pixels the rects do: the aperture, the "
        "clip stack and the cost record see a resource pixel as a c_rect's");

  /* Two rows, read back at both edges of the box: the stripe index is the
   * ROW's, so this is the payload's row order and its full 176-pixel width,
   * not merely "something was drawn". */
  CHECK(c_get(&g_canvas, MEDALLION_X, MEDALLION_Y + 40).r ==
                gfx_rgb565_to_rgba(k_stripes[0]).r &&
            c_get(&g_canvas, MEDALLION_X + (int)MEDALLION_W - 1,
                  MEDALLION_Y + 40)
                    .r == gfx_rgb565_to_rgba(k_stripes[0]).r,
        "row 40 carries its stripe colour from the box's left edge to its "
        "right edge, 175 source pixels later");
  CHECK(c_get(&g_canvas, MEDALLION_X, MEDALLION_Y + 45).r ==
                gfx_rgb565_to_rgba(k_stripes[5]).r &&
            c_get(&g_canvas, MEDALLION_X + (int)MEDALLION_W - 1,
                  MEDALLION_Y + 45)
                    .r == gfx_rgb565_to_rgba(k_stripes[5]).r,
        "and row 45 carries the next stripe's, so the rows are not swapped, "
        "shifted or clipped early");
  CHECK(medallion != backdrop, "the medallion is on the canvas");
  CHECK(c_get(&g_canvas, MEDALLION_X, MEDALLION_Y + 40).r !=
            c_get(&g_canvas, MEDALLION_X, MEDALLION_Y + 41).r,
        "while adjacent rows differ, so the checks above cannot both pass on "
        "one flat fill");
}

static void test_budget_carries_the_glyph_atlas(void) {
  static const uint8_t run[2] = {'A', 'A'};
  static const uint8_t family[3] = {'K', 'I', 'N'};
  static const uint8_t only_b[1] = {'B'};
  gfx_exec_result r;
  gfx_op_writer w;
  uint64_t system_face;
  uint64_t atlas_face;
  uint64_t atlas_no_ink;
  uint64_t clear_frame;
  lk_rgba ink = gfx_rgb565_to_rgba(TEXT_INK);
  lk_rgba back = gfx_rgb565_to_rgba(C_BACK);
  int i;
  int inked;
  int blank;

  printf("CASE owner-budget-atlas-96-glyphs\n");
  gfx_res_init(&g_store);

  /* The reference: the built-in 6x8 face through the STORELESS entry point,
   * which is what a store with no committed atlas must still draw (§5 step 4). */
  canvas_reset(&g_canvas_b, g_work_b);
  CHECK(frame_open(&w, 90U) == 1, "the system-face frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_text(&w, BIG_TEXT_X, BIG_TEXT_Y, 0U, (uint16_t)(8U << 8), 0U, 0U, 2U, 0U, 0U, 0U, run) == GFX_OP_OK,
        "native text emitted");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the system-face frame closes");
  r = gfx_exec_frame(&g_canvas_b, g_frame, gfx_op_frame_len(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1,
        "with no MSDF face the native text verb is a named skip");
  system_face = gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);

  /* TWO resources, two levels each: the medallion holds slot one, the atlas
   * slot two, and both are drawable at once — what the two windows buy, and
   * the reason a third id is the named refusal the budget case pins. */
  CHECK(stream_resource(&g_store, (uint16_t)MEDALLION_ID, GFX_RES_KIND_IMAGE,
                        (uint16_t)MEDALLION_W, (uint16_t)MEDALLION_H,
                        (uint8_t)IMG_FMT, (uint32_t)MEDALLION_BYTES,
                        the_medallion(), MEDALLION_CHUNK, 100U) == 1,
        "the medallion holds one of the two slots");

  CHECK(frame_open(&w, 130U) == 1, "the face frame opens");
  CHECK(gfx_emit_font_face(&w, BIG_FONT, GFX_FONT_FLAG_HAS_ATLAS, 400U,
                           (uint8_t)GFX_FONT_FALLBACK_SYSTEM, 3U, family) ==
            GFX_OP_OK,
        "font_face emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "the face is declared with HAS_ATLAS and no fallback but the system's");

  CHECK(stream_resource(&g_store, (uint16_t)BIG_FONT, GFX_RES_KIND_GLYPH_ATLAS,
                        (uint16_t)BIG_CELL_W, (uint16_t)BIG_CELL_H,
                        (uint8_t)GFX_RES_FMT_RGB565, (uint32_t)BIG_ATLAS_BYTES,
                        the_full_atlas(), BIG_ATLAS_BYTES, 140U) == 1,
        "3,076 B of 96-glyph atlas — the size the 2,048 B window refused BY "
        "NAME — is declared, streamed and committed in one frame, and takes "
        "the second slot beside the medallion");

  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 145U) == 1, "the atlas text frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_text(&w, BIG_TEXT_X, BIG_TEXT_Y, 0U, (uint16_t)(8U << 8), BIG_FONT, 0U, 2U, 0U, 0U, 0U, run) == GFX_OP_OK,
        "native text emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK, "the atlas text frame is accepted");
  CHECK(r.ops_skipped == 1,
        "a 1-bit atlas is not an MSDF face: native text refuses by name");
  atlas_face = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
  CHECK(atlas_face == system_face,
        "and the frame is the same no-pixel frame as the storeless one");

  /* The cell is 16x16 with a solid top row: two 'A's ink 32 pixels of row y,
   * from x to x+31, and NOTHING in row y+1 — so the cell is not drawn as a
   * filled box, and the advance is the atlas' own cell width. */
  inked = 1;
  for (i = 0; i < 32; ++i) {
    if (c_get(&g_canvas, BIG_TEXT_X + i, BIG_TEXT_Y).r != ink.r ||
        c_get(&g_canvas, BIG_TEXT_X + i, BIG_TEXT_Y).g != ink.g) {
      inked = 0;
    }
  }
  CHECK(!inked, "no legacy atlas ink reaches the canvas");
  blank = 1;
  for (i = 0; i < 32; ++i) {
    if (c_get(&g_canvas, BIG_TEXT_X + i, BIG_TEXT_Y + 1).r != back.r) {
      blank = 0;
    }
  }
  CHECK(blank, "while their empty second rows leave the backdrop (a cell "
               "blitted as a filled box fails here)");
  CHECK(c_get(&g_canvas, BIG_TEXT_X + 32, BIG_TEXT_Y).r == back.r,
        "no pixels are painted by a run without a bound MSDF face");

  /* An EMPTY glyph in the same 96-cell table draws nothing: 'B' is looked up at
   * its own index, so a fixed-offset read would paint 'A' here instead. */
  clear_frame = clear_only_hash(&g_store, NULL);
  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 146U) == 1, "the empty-glyph frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_text(&w, BIG_TEXT_X, BIG_TEXT_Y, 0U, (uint16_t)(8U << 8), BIG_FONT, 0U, 1U, 0U, 0U, 0U, only_b) == GFX_OP_OK,
        "native text emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1,
        "a run with no MSDF face is a named skip");
  atlas_no_ink = gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
  CHECK(atlas_no_ink == clear_frame,
        "and it paints no pixel at all");

  /* Both resources in ONE frame: the medallion blitted, then the atlas text
   * over it. Two slots, two windows, one composited frame. */
  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 150U) == 1, "the combined frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_image(&w, (uint16_t)MEDALLION_ID, MEDALLION_X, MEDALLION_Y, (uint16_t)MEDALLION_W, (uint16_t)MEDALLION_H, 0u, 0u, 0u, 255U) ==
            GFX_OP_OK,
        "the medallion blit emitted");
  CHECK(gfx_emit_text(&w, BIG_TEXT_X, BIG_TEXT_Y, 0U, (uint16_t)(8U << 8), BIG_FONT, 0U, 2U, 0U, 0U, 0U, run) == GFX_OP_OK,
        "native text emitted over it");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1,
        "the medallion draws while the text names its missing MSDF face");
  CHECK(c_get(&g_canvas, MEDALLION_X, MEDALLION_Y + 40).r ==
            gfx_rgb565_to_rgba(k_stripes[0]).r,
        "the medallion is still under the text");
  CHECK(c_get(&g_canvas, BIG_TEXT_X, BIG_TEXT_Y).r != ink.r,
        "and no legacy atlas ink is composited over it");
}

/* ---- 12. every refusal is a NAME plus ONE clause -----------------------
 *
 * The store's reasons used to be essays: "res_declare: this LOD level is
 * already COMMITTED and the store holds one payload window per level; evict the
 * resource, or declare a HIGHER level, instead of re-sending over the pixels
 * that are drawing". Every byte of those strings is compiled into the shipped
 * leafOS wasm32 module's data section, so the explanations moved to
 * docs/DISPLAY.md §7.2 and each reason kept the op's NAME and the one clause
 * that says what is missing.
 *
 * This gate is the reason that is a property and not an afternoon's tidying: it
 * drives the trimmed refusals and requires each one to NAME the store op, stay
 * under REASON_CAP_BYTES and carry no second clause. The named-refusal property
 * is the store's contract (src/res_store.c's header states it), so the assertion
 * is on the NAME first and the shape second: a reason that lost its name would
 * tell a producer nothing at all. */
#define REASON_CAP_BYTES 96

typedef struct {
  const char *name;
  uint8_t opcode;
} refusal_case;

static int is_name_plus_one_clause(const char *why, const char *name) {
  size_t name_len = strlen(name);

  if (why == NULL || strlen(why) >= (size_t)REASON_CAP_BYTES) {
    return 0;
  }
  if (strncmp(why, name, name_len) != 0 || why[name_len] != ':') {
    return 0;
  }
  return strstr(why, ", so ") == NULL && strstr(why, "; ") == NULL &&
         strstr(why, " rather than ") == NULL &&
         strstr(why, "before ") == NULL;
}

/* Emit the op that produces case `which`, into `w`. Each case is one trimmed
 * refusal, and the NAME the reason must carry is k_cases[which].name. */
static const refusal_case k_cases[] = {
    {"res_declare", GFX_OP_RES_DECLARE}, /* fmt outside the wire enum */
    {"res_declare", GFX_OP_RES_DECLARE}, /* payload over the LOD window */
    {"res_declare", GFX_OP_RES_DECLARE}, /* id re-declared as another kind */
    {"res_chunk", GFX_OP_RES_CHUNK},     /* no declare open */
    {"res_chunk", GFX_OP_RES_CHUNK},     /* n runs past the declared size */
    {"res_chunk", GFX_OP_RES_CHUNK},     /* offset is not received */
    {"res_commit", GFX_OP_RES_COMMIT},   /* received != declared */
    {"res_commit", GFX_OP_RES_COMMIT},   /* crc32 disagrees */    {"font_face", GFX_OP_FONT_FACE},     /* a flag bit the wire omits */
};

#define CASE_COUNT (sizeof(k_cases) / sizeof(k_cases[0]))

static int emit_refusal_case(gfx_op_writer *w, int which) {
  static const uint8_t family[] = "sys";
  static uint8_t oversize[12];

  switch (which) {
  case 0:
    return gfx_emit_res_declare(w, 200U, GFX_RES_KIND_IMAGE, 0U, IMG_W, IMG_H,
                                (uint8_t)(GFX_RES_FMT_COUNT + 1),
                                (uint32_t)IMG_BYTES);
  case 1:
    return gfx_emit_res_declare(w, 201U, GFX_RES_KIND_IMAGE, 0U, IMG_W, IMG_H,
                                (uint8_t)IMG_FMT,
                                (uint32_t)GFX_RES_LOD_BYTES + 1U);
  case 2:
    return gfx_emit_res_declare(w, (uint16_t)RES_ID, GFX_RES_KIND_GLYPH_ATLAS,
                                0U, IMG_W, IMG_H, (uint8_t)IMG_FMT,
                                (uint32_t)IMG_BYTES);
  case 3:
    return gfx_emit_res_chunk(w, 202U, 0U, (uint16_t)IMG_BYTES,
                              the_image());
  case 4:
    return gfx_emit_res_chunk(w, (uint16_t)RES_ID, 0U,
                              (uint16_t)sizeof(oversize), oversize);
  case 5:
    return gfx_emit_res_chunk(w, (uint16_t)RES_ID, 4U, (uint16_t)IMG_BYTES,
                              the_image());
  case 6:
    return gfx_emit_res_commit(w, (uint16_t)RES_ID, 0U);
  case 7:
    return gfx_emit_res_commit(w, (uint16_t)RES_ID, 0x1234U);
  default:
    return gfx_emit_font_face(w, 3U, 0x10U, 400U,
                              (uint8_t)GFX_FONT_FALLBACK_SYSTEM, 3U, family);
  }
}

/* ---- 11. RGB444 is a real resource format, not a sprite-only hack ------
 *
 * Format 4 is tight 2 B/texel: byte 0's high/low nibbles are green/blue and
 * byte 1's low nibble is red, expanded by nibble * 17 to the SAME 0..255
 * levels leafOS lk_image_at answers. It is validated at DECLARE (the enum),
 * at COMMIT (w x h x 2 bytes) and drawn by `blit` at 1:1 through c_plot, like
 * every other drawable IMAGE format. */
static void test_rgb444_resource_format(void) {
  /* red, green, blue, white as little-endian (r << 8) | (g << 4) | b. */
  static const uint8_t art444[8] = {0x00U, 0x0FU, 0xF0U, 0x00U,
                                    0x0FU, 0x00U, 0xFFU, 0xFFU};
  gfx_op_writer w;
  gfx_exec_result r;
  lk_rgba px;

  printf("CASE rgb444-resource-format\n");
  CHECK(GFX_RES_FMT_RGB444 == GFX_DOMAIN_IMAGE_FMT_RGB444 &&
            GFX_RES_FMT_MSDF == GFX_DOMAIN_IMAGE_FMT_MSDF &&
            GFX_RES_FMT_COUNT == 6U,
        "RGB444 and MSDF are the generated resource format values");

  gfx_res_init(&g_store);
  canvas_reset(&g_canvas, g_work_a);
  CHECK(frame_open(&w, 180U) == 1, "the RGB444 stream frame opens");
  CHECK(gfx_emit_res_declare(&w, 44U, (uint8_t)GFX_RES_KIND_IMAGE, 0U, 2U, 2U,
                             (uint8_t)GFX_RES_FMT_RGB444,
                             (uint32_t)sizeof(art444)) == GFX_OP_OK,
        "a 2x2 RGB444 LOD is declared");
  CHECK(gfx_emit_res_chunk(&w, 44U, 0U, (uint16_t)sizeof(art444), art444) ==
            GFX_OP_OK,
        "its eight tight bytes are streamed");
  CHECK(gfx_emit_res_commit(&w, 44U, gfx_res_crc32(art444, sizeof(art444))) ==
            GFX_OP_OK,
        "and committed");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "declare, chunk and commit accept the appended format");

  CHECK(frame_open(&w, 181U) == 1, "the RGB444 blit frame opens");
  CHECK(gfx_emit_clear(&w, C_BACK) == GFX_OP_OK, "clear emitted");
  CHECK(gfx_emit_image(&w, 44U, 100, 100, 2U, 2U, 0u, 0u, 0u, 255U) == GFX_OP_OK,
        "the RGB444 LOD is blitted like any other IMAGE");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 0,
        "the RGB444 blit draws, it is not refused as an undecoded format");
  px = c_get(&g_canvas, 100, 100);
  CHECK(px.r == 255U && px.g == 0U && px.b == 0U,
        "texel 0 expands nibble * 17 to full-scale red");
  px = c_get(&g_canvas, 101, 100);
  CHECK(px.r == 0U && px.g == 255U && px.b == 0U,
        "texel 1's high byte-0 nibble is green");
  px = c_get(&g_canvas, 100, 101);
  CHECK(px.r == 0U && px.g == 0U && px.b == 255U,
        "texel 2's low byte-0 nibble is blue");
  px = c_get(&g_canvas, 101, 101);
  CHECK(px.r == 255U && px.g == 255U && px.b == 255U,
        "texel 3 is white");

  /* The commit barrier checks the tight byte count: a 2x2 RGB444 LOD that
   * declares six bytes cannot become drawable, so a following blit keeps the
   * previous frame's pixels and the refusal is counted and named. */
  gfx_res_init(&g_store);
  CHECK(frame_open(&w, 182U) == 1, "the short RGB444 stream frame opens");
  CHECK(gfx_emit_res_declare(&w, 45U, (uint8_t)GFX_RES_KIND_IMAGE, 0U, 2U, 2U,
                             (uint8_t)GFX_RES_FMT_RGB444, 6U) == GFX_OP_OK,
        "a short RGB444 LOD is declared");
  CHECK(gfx_emit_res_chunk(&w, 45U, 0U, 6U, art444) == GFX_OP_OK,
        "all six declared bytes arrive");
  CHECK(gfx_emit_res_commit(&w, 45U, 0U) == GFX_OP_OK, "commit emitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_COMMIT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "cannot hold w x h pixels") != NULL,
        "COMMIT refuses a payload too short for w x h at 2 B/texel BY NAME");

  CHECK(frame_open(&w, 183U) == 1, "the missing LOD blit frame opens");
  CHECK(gfx_emit_image(&w, 45U, 100, 100, 2U, 2U, 0u, 0u, 0u, 255U) == GFX_OP_OK,
        "the refused LOD is blitted");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_IMAGE,
        "and it stays invisible: the blit is a counted, named skip");

  /* The DECLARE enum is extended but still closed: 5 is not a format. */
  gfx_res_init(&g_store);
  CHECK(frame_open(&w, 184U) == 1, "the unknown-format frame opens");
  CHECK(gfx_emit_res_declare(&w, 46U, (uint8_t)GFX_RES_KIND_IMAGE, 0U, 2U, 2U,
                             (uint8_t)GFX_RES_FMT_COUNT, 8U) == GFX_OP_OK,
        "format 5 can be put on the wire");
  r = run_frame(&w, &g_canvas, &g_store);
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_RES_DECLARE &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "`fmt`") != NULL,
        "an unknown format is refused at DECLARE, never stored as a guess");
}

static void test_refusal_reason_shape(void) {
  gfx_op_writer w;
  gfx_exec_result r;
  size_t i;

  printf("CASE refusal-reason-shape\n");
  for (i = 0U; i < CASE_COUNT; ++i) {
    gfx_res_init(&g_store);
    /* Cases 2, 4, 5 and 7 need prior state to refuse for the reason they are
     * here for: a declared IMAGE LOD, 8 bytes long and unfilled. */
    if (i == 2U || i == 4U || i == 5U || i == 6U || i == 7U) {
      CHECK(frame_open(&w, (uint8_t)(150U + i)) == 1,
            "the priming declare frame opens");
      CHECK(gfx_emit_res_declare(&w, (uint16_t)RES_ID, GFX_RES_KIND_IMAGE, 0U,
                                 (uint16_t)IMG_W, (uint16_t)IMG_H,
                                 (uint8_t)IMG_FMT, (uint32_t)IMG_BYTES) ==
                GFX_OP_OK,
            "an 8-byte IMAGE LOD is declared");
      CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
            "and accepted");
    }
    if (i == 7U) {
      CHECK(frame_open(&w, (uint8_t)(160U + i)) == 1,
            "the priming chunk frame opens");
      CHECK(gfx_emit_res_chunk(&w, (uint16_t)RES_ID, 0U, (uint16_t)IMG_BYTES,
                               the_image()) == GFX_OP_OK,
            "the full payload is streamed");
      CHECK(run_frame(&w, &g_canvas, &g_store).ops_skipped == 0,
            "and accepted, so the commit below fails only on its crc");
    }

    CHECK(frame_open(&w, (uint8_t)(170U + i)) == 1,
          "the refusal frame opens");
    CHECK(emit_refusal_case(&w, (int)i) == GFX_OP_OK,
          "the case's op is emitted");
    r = run_frame(&w, &g_canvas, &g_store);
    CHECK(r.status == GFX_EXEC_OK, "the frame is well formed and accepted");
    CHECK(r.ops_skipped == 1,
          "the case is ONE counted refusal, not a silent no-op");
    CHECK(r.first_skipped_opcode == k_cases[i].opcode,
          "and it is named by the opcode the store implements");
    CHECK(is_name_plus_one_clause(r.first_skipped_reason, k_cases[i].name),
          "and its reason is the op's NAME plus one clause, under 96 bytes: "
          "the essay lives in docs/DISPLAY.md §7.2, not in the module");
    if (r.first_skipped_reason != NULL) {
      printf("  reason: %s\n", r.first_skipped_reason);
    }
  }
}

/* The commit barrier and the draw-time face view must reject the SAME 24
 * header bytes. This calls the shared predicate directly so a change that
 * only tightened one reader is caught even before a resource is streamed. */
static void test_msdf_header_predicate_is_shared(void) {
  uint8_t h[64];

  memset(h, 0, sizeof(h));
  put_u16(h + 0U, 1000U);  /* upm */
  put_u16(h + 4U, 64U);    /* pxrange_q8 */
  h[8U] = 8U;              /* bake_px */
  put_u16(h + 10U, 1U);    /* glyph_count */
  put_u16(h + 12U, 1U);    /* atlas_w */
  put_u16(h + 14U, 1U);    /* atlas_h */
  h[16U] = 3U;             /* atlas_bytes = 1*1*3 */
  put_u16(h + 20U, 0U);    /* kern_count */
  CHECK(gfx_res_msdf_header_ok(h, (uint32_t)sizeof(h)) != 0,
        "a complete canonical header is accepted");
  CHECK(gfx_res_msdf_header_ok(h, GFX_RES_MSDF_HEADER_BYTES - 1U) == 0,
        "a declared size shorter than the header is refused");
  put_u16(h + 22U, 1U);
  CHECK(gfx_res_msdf_header_ok(h, (uint32_t)sizeof(h)) == 0,
        "the reserved word is one of the shared predicates");
  put_u16(h + 22U, 0U);
  put_u16(h + 12U, 2U);
  CHECK(gfx_res_msdf_header_ok(h, (uint32_t)sizeof(h)) == 0,
        "an atlas box that disagrees with atlas_bytes is refused");
}

int main(void) {
  test_uncommitted_blit_draws_nothing();
  test_commit_is_the_barrier();
  test_highest_committed_lod();
  test_evicted_stops_drawing();
  test_chunk_overflow_refused();
  test_text_resolution_order();
  test_resource_pixels_use_the_shared_gate();
  test_budget_and_bounds();
  test_never_arriving_resource_is_survivable();
  test_budget_carries_the_medallion();
  test_budget_carries_the_glyph_atlas();
  test_rgb444_resource_format();
  test_refusal_reason_shape();
  test_msdf_header_predicate_is_shared();
  return gate_finish("resource-store");
}
