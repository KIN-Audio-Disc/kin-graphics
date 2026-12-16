/* test_cross_engine.c — gate `cross-engine-byte-identity`.
 *
 * A flagged frame emitted by kdp is executed by the ONE rasteriser,
 * gyrfalcon's gfx_exec_frame_res, and compared with the same picture emitted
 * directly through gyrfalcon's writers/emitters and run by gfx_exec_frame.
 * Work buffer, cost record (including touched pixels), RGB222 pixels and both
 * frame hashes must agree byte for byte.
 *
 * The first frame carries only fixed-walk core ops and proves that the flag
 * bit alone changes no byte or pixel. The second frame carries a known
 * extension, an unknown extension and a core op: gyrfalcon now walks the
 * flagged dialect with the same generated table as kdp, validates the known
 * length, skips the unknown one by name, and produces the same picture as the
 * direct emitters. Both raster paths stay byte-identical.
 */
#include <stdio.h>
#include <string.h>

#include "gyrfalcon.h"
#include "gyrfalcon_ops.h"
#include "gyrfalcon_res.h"
#include "kdp_frame.h"
#include "ops_wire.h"

#define FRAME_CAP 512

static int failures = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      printf("CHECK FAILED: %s [%s:%d]\n", (msg), __FILE__, __LINE__);        \
      failures++;                                                             \
    }                                                                         \
  } while (0)

static uint8_t g_kdp_frame[FRAME_CAP];
static uint8_t g_direct_frame[FRAME_CAP];
static size_t g_kdp_len;
static size_t g_direct_len;
static uint8_t g_work_kdp[LK_COLOR_WORK_BYTES];
static uint8_t g_work_direct[LK_COLOR_WORK_BYTES];
static uint8_t g_fb_kdp[LK_COLOR_FB_BYTES];
static uint8_t g_fb_direct[LK_COLOR_FB_BYTES];
static gfx_res_store g_res;
static int g_handed;

static void note_op(uint8_t opcode, const uint8_t *payload, size_t len,
                    void *ctx) {
  (void)opcode;
  (void)payload;
  (void)len;
  (void)ctx;
  g_handed++;
}

static void reset_canvas(lk_ccanvas *c, uint8_t *work, uint8_t *fb) {
  memset(work, 0, LK_COLOR_WORK_BYTES);
  memset(fb, 0, LK_COLOR_FB_BYTES);
  c_init(c, work, fb, LK_COLOR_W, LK_COLOR_H);
}

/* v6 ink authority: one 18-byte style row. Both producers write the same
 * bytes; the style is core, so the dialect flag does not add a length byte. */
static void put_style(uint8_t *p, uint8_t mask, uint8_t r, uint8_t g,
                      uint8_t b) {
  uint8_t i;
  for (i = 0U; i < (size_t)GFX_OP_STYLE_PAYLOAD; ++i) {
    p[i] = 0U;
  }
  p[GFX_OP_STYLE_MASK_OFF] = mask;
  p[GFX_OP_STYLE_FILL_R_OFF] = r;
  p[GFX_OP_STYLE_FILL_G_OFF] = g;
  p[GFX_OP_STYLE_FILL_B_OFF] = b;
  p[GFX_OP_STYLE_FILL_A_OFF] = 255U;
  p[GFX_OP_STYLE_STROKE_A_OFF] = 255U;
  p[GFX_OP_STYLE_TEXT_A_OFF] = 255U;
  p[GFX_OP_STYLE_BLEND_OFF] = (uint8_t)LK_BLEND_SRC_OVER;
}

static void test_emit(void) {
  kdp_frame_writer kw;
  gfx_op_writer dw;
  uint8_t p[GFX_OP_STYLE_PAYLOAD + 16U];
  size_t klen;
  size_t dlen;
  size_t i;

  /* Same picture, two producers. kdp gets raw table payload bytes; the
   * length-prefix decision stays inside its writer. */
  CHECK(kdp_frame_begin(&kw, g_kdp_frame, sizeof(g_kdp_frame), 7U,
                        KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "kdp begins a flagged frame");
  p[0] = 0x41U; /* clear colour 0x0841, little-endian on the wire */
  p[1] = 0x08U;
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_CLEAR, p,
                         GFX_OP_CLEAR_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the clear op");
  put_style(p, 0x01U, 248U, 0U, 0U);
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_STYLE, p,
                         GFX_OP_STYLE_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the fill-ink style row");
  gfxi_put_i16(p + GFX_OP_RECT_X_OFF, 20);
  gfxi_put_i16(p + GFX_OP_RECT_Y_OFF, 20);
  gfxi_put_u16(p + GFX_OP_RECT_W_OFF, 60U);
  gfxi_put_u16(p + GFX_OP_RECT_H_OFF, 50U);
  gfxi_put_u8(p + GFX_OP_RECT_RADIUS_OFF, 0U);
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_RECT, p,
                         GFX_OP_RECT_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the rect op");
  put_style(p, 0x01U, 7U, 224U, 0U);
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_STYLE, p,
                         GFX_OP_STYLE_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the circle's ink");
  gfxi_put_i16(p + GFX_OP_ELLIPSE_CX_OFF, 110);
  gfxi_put_i16(p + GFX_OP_ELLIPSE_CY_OFF, 110);
  gfxi_put_u16(p + GFX_OP_ELLIPSE_RX_OFF, 40U);
  gfxi_put_u16(p + GFX_OP_ELLIPSE_RY_OFF, 40U);
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_ELLIPSE, p,
                         GFX_OP_ELLIPSE_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the equal-radii ellipse op");
  CHECK(kdp_frame_end(&kw) == KDP_FRAME_OK, "kdp closes the frame");
  klen = kdp_frame_len(&kw);

  CHECK(gfx_op_begin(&dw, g_direct_frame, sizeof(g_direct_frame), 7U) ==
            GFX_OP_OK,
        "gyrfalcon begins the same frame");
  CHECK(gfx_emit_clear(&dw, 0x0841U) == GFX_OP_OK &&
        gfx_emit_style(&dw, 0x01U, 248U, 0U, 0U, 255U, 0U, 0U, 0U, 255U,
                       0U, 0U, 0U, 255U, 0U, 0U, 0U, 0U,
                       (uint8_t)LK_BLEND_SRC_OVER) == GFX_OP_OK &&
        gfx_emit_rect(&dw, 20, 20, 60, 50, 0U) == GFX_OP_OK &&
        gfx_emit_style(&dw, 0x01U, 7U, 224U, 0U, 255U, 0U, 0U, 0U, 255U,
                       0U, 0U, 0U, 255U, 0U, 0U, 0U, 0U,
                       (uint8_t)LK_BLEND_SRC_OVER) == GFX_OP_OK &&
        gfx_emit_ellipse(&dw, 110, 110, 40U, 40U) == GFX_OP_OK,
        "the direct emitters append the same style and geometry ops");
  CHECK(gfx_op_end(&dw) == GFX_OP_OK, "gyrfalcon closes the frame");
  dlen = gfx_op_frame_len(&dw);

  g_kdp_len = klen;
  g_direct_len = dlen;
  CHECK(klen == dlen && klen > (size_t)KDP_FRAME_MIN_BYTES,
        "flagged and direct frames have the same length");
  if (klen != dlen || klen <= (size_t)KDP_FRAME_MIN_BYTES) {
    return;
  }
  CHECK(g_kdp_frame[KDP_HDR_FLAGS] == (uint8_t)KDP_FLAG_EXTENSIONS &&
        g_direct_frame[KDP_HDR_FLAGS] == 0U,
        "only the kdp frame carries the dialect flag");
  for (i = 0U; i < dlen; ++i) {
    /* Two bytes may differ, and only these two: the dialect flag itself, and
     * the CRC — a flagged frame authenticates the header that declares its
     * walk, so its CRC covers 6 more bytes than the flag-clear one. */
    if (i == (size_t)KDP_HDR_FLAGS || i + 3U >= dlen) {
      continue;
    }
    CHECK(g_kdp_frame[i] == g_direct_frame[i],
          "only the flags byte and the CRC distinguish the two dialects");
    if (g_kdp_frame[i] != g_direct_frame[i]) {
      printf("  first byte difference at %zu: %02x vs %02x\n", i,
             g_kdp_frame[i], g_direct_frame[i]);
      break;
    }
  }
  CHECK(g_kdp_frame[dlen - 2U] != g_direct_frame[dlen - 2U] ||
            g_kdp_frame[dlen - 1U] != g_direct_frame[dlen - 1U],
        "the flagged frame's CRC covers its header, so the CRC bytes differ");
  CHECK(gfx_crc16(g_kdp_frame + KDP_WIRE_HEADER_BYTES,
                  klen - (size_t)KDP_WIRE_HEADER_BYTES - 3U) ==
        kdp_crc16(g_kdp_frame + KDP_WIRE_HEADER_BYTES,
                  klen - (size_t)KDP_WIRE_HEADER_BYTES - 3U),
        "both implementations compute the same CRC over the shared payload");
}

static void test_execute(void) {
  lk_ccanvas via_kdp;
  lk_ccanvas direct;
  gfx_exec_result kdp_result;
  gfx_exec_result direct_result;
  uint64_t kdp_work_hash;
  uint64_t direct_work_hash;
  uint64_t kdp_fb_hash;
  uint64_t direct_fb_hash;
  kdp_frame_result decoded;

  reset_canvas(&via_kdp, g_work_kdp, g_fb_kdp);
  reset_canvas(&direct, g_work_direct, g_fb_direct);
  gfx_res_init(&g_res);

  /* The two public executor forms; with no resource ops in the picture, the
   * caller-owned store cannot change a pixel. */
  kdp_result = gfx_exec_frame_res(&via_kdp, &g_res, g_kdp_frame, g_kdp_len);
  direct_result = gfx_exec_frame(&direct, g_direct_frame, g_direct_len);
  CHECK(kdp_result.status == GFX_EXEC_OK &&
        direct_result.status == GFX_EXEC_OK,
        "both frames execute cleanly");
  CHECK(kdp_result.ops_seen == 5 && kdp_result.ops_drawn == 5 &&
        kdp_result.ops_skipped == 0 &&
        direct_result.ops_seen == 5 && direct_result.ops_drawn == 5 &&
        direct_result.ops_skipped == 0,
        "the same five core ops are seen and drawn by both paths");
  CHECK(direct_result.stats.touched_pixels > 1000,
        "the picture actually marks pixels, so the comparison is meaningful");

  CHECK(kdp_result.stats.gfx_ops == direct_result.stats.gfx_ops &&
        kdp_result.stats.touched_pixels == direct_result.stats.touched_pixels &&
        kdp_result.stats.dirty_lines == direct_result.stats.dirty_lines &&
        kdp_result.stats.panel_bytes == direct_result.stats.panel_bytes,
        "gfx_stats, including touched pixels, are byte-identical");
  CHECK(memcmp(g_work_kdp, g_work_direct, LK_COLOR_WORK_BYTES) == 0,
        "the whole RGB888 work buffer is byte-identical");

  c_quantize_frame(&via_kdp, 0);
  c_quantize_frame(&direct, 0);
  CHECK(memcmp(g_fb_kdp, g_fb_direct, LK_COLOR_FB_BYTES) == 0,
        "every touched pixel of the RGB222 panel frame is identical");

  kdp_work_hash = gfx_hash_frame(g_work_kdp, LK_COLOR_WORK_BYTES);
  direct_work_hash = gfx_hash_frame(g_work_direct, LK_COLOR_WORK_BYTES);
  kdp_fb_hash = gfx_hash_frame(g_fb_kdp, LK_COLOR_FB_BYTES);
  direct_fb_hash = gfx_hash_frame(g_fb_direct, LK_COLOR_FB_BYTES);
  CHECK(kdp_work_hash == direct_work_hash,
        "the work-buffer frame hashes match");
  CHECK(kdp_fb_hash == direct_fb_hash,
        "the packed-frame hashes match");

  g_handed = 0;
  decoded = kdp_frame_decode(g_kdp_frame, g_kdp_len, note_op, NULL);
  CHECK(decoded.status == KDP_FRAME_OK &&
        decoded.flags == KDP_FLAG_EXTENSIONS &&
        decoded.ext_ops == 0 && decoded.ops_skipped == 0 &&
        decoded.ops_seen == 5 && g_handed == 5,
        "kdp's flag-aware decoder accepts the same flagged core-only frame");
  CHECK(strcmp(kdp_frame_flag_blind(g_kdp_frame, g_kdp_len),
               "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME") == 0,
        "a flag-blind decoder refuses it by name, without reading its ops");
}

static void test_extension_walk(void) {
  static uint8_t kdp_frame[FRAME_CAP];
  static uint8_t direct_frame[FRAME_CAP];
  static uint8_t work_kdp[LK_COLOR_WORK_BYTES];
  static uint8_t work_direct[LK_COLOR_WORK_BYTES];
  static uint8_t fb_kdp[LK_COLOR_FB_BYTES];
  static uint8_t fb_direct[LK_COLOR_FB_BYTES];
  kdp_frame_writer kw;
  gfx_op_writer dw;
  lk_ccanvas via_kdp;
  lk_ccanvas direct;
  gfx_exec_result kr;
  gfx_exec_result dr;
  uint8_t p[GFX_OP_STYLE_PAYLOAD];
  uint8_t unknown[3] = {0xDEU, 0xADU, 0xBEU};

  CHECK(kdp_frame_begin(&kw, kdp_frame, sizeof(kdp_frame), 9U,
                        KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "extension walk begins a flagged kdp frame");
  put_style(p, 0x02U, 255U, 0U, 0U);
  p[GFX_OP_STYLE_STROKE_R_OFF] = 255U;
  p[GFX_OP_STYLE_STROKE_A_OFF] = 255U;
  p[GFX_OP_STYLE_STROKE_WEIGHT_OFF] = 1U;
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_STYLE, p,
                         GFX_OP_STYLE_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends the style row");
  gfxi_put_i16(p + GFX_OP_POINT_X_OFF, 30);
  gfxi_put_i16(p + GFX_OP_POINT_Y_OFF, 30);
  CHECK(kdp_frame_append(&kw, (uint8_t)GFX_OP_POINT, p,
                         GFX_OP_POINT_PAYLOAD) == KDP_FRAME_OK,
        "kdp appends a known length-prefixed extension");
  CHECK(kdp_frame_append_unknown_ext(&kw, 0xFEU, unknown,
                                     sizeof(unknown)) == KDP_FRAME_OK,
        "kdp appends an unknown extension");
  CHECK(kdp_frame_end(&kw) == KDP_FRAME_OK, "flagged extension frame closes");

  CHECK(gfx_op_begin(&dw, direct_frame, sizeof(direct_frame), 9U) == GFX_OP_OK,
        "direct frame begins");
  CHECK(gfx_emit_style(&dw, 0x02U, 255U, 0U, 0U, 255U, 255U, 0U, 0U, 255U,
                       0U, 0U, 0U, 255U, 1U, 0U, 0U, 0U,
                       (uint8_t)LK_BLEND_SRC_OVER) == GFX_OP_OK &&
            gfx_emit_point(&dw, 30, 30) == GFX_OP_OK,
        "direct emitters append the same style and picture");
  CHECK(gfx_op_end(&dw) == GFX_OP_OK, "direct frame closes");

  reset_canvas(&via_kdp, work_kdp, fb_kdp);
  reset_canvas(&direct, work_direct, fb_direct);
  kr = gfx_exec_frame_res(&via_kdp, NULL, kdp_frame, kdp_frame_len(&kw));
  dr = gfx_exec_frame(&direct, direct_frame, gfx_op_frame_len(&dw));

  CHECK(kr.status == GFX_EXEC_OK && dr.status == GFX_EXEC_OK,
        "the flagged extension frame and its direct picture both execute");
  CHECK(kr.ops_seen == 3 && kr.ops_drawn == 2 && kr.ops_skipped == 1,
        "style and known extension draw, unknown extension is one skip");
  CHECK(kr.first_skipped_opcode == 0xFEU &&
            kr.first_skipped_reason != NULL &&
            strcmp(kr.first_skipped_reason,
                   "GFX_UNKNOWN_EXTENSION_SKIPPED") == 0,
        "the unknown extension is skipped by name");
  CHECK(dr.ops_seen == 2 && dr.ops_drawn == 2 && dr.ops_skipped == 0,
        "the direct frame sees only the style and picture ops");
  CHECK(kr.stats.gfx_ops == dr.stats.gfx_ops &&
            kr.stats.touched_pixels == dr.stats.touched_pixels &&
            memcmp(work_kdp, work_direct, LK_COLOR_WORK_BYTES) == 0,
        "the extension walk draws the same pixels as the direct path");
}

/* One generated body, two instantiations: prove they agree for EVERY row.
 *
 * ops_core.inc is compiled once into kdp and once into gyrfalcon with different
 * type and function names, so the arithmetic is the same text. This row is the
 * belt: it walks the table and demands that both instantiated copies return the
 * same size and the same CRC for the same bytes, including the LEN16 path that
 * goes through each engine's own u16 reader. */
static void test_shared_core(void) {
  static uint8_t payload[512];
  size_t count = gfx_op_layout_count();
  size_t i;

  CHECK(count > 0U, "the generated layout table has rows");
  for (i = 0U; i < count; ++i) {
    const gfx_op_layout *layout = gfx_op_layout_at(i);
    size_t available;
    size_t mine;
    size_t reference;
    size_t j;

    for (j = 0U; j < sizeof(payload); ++j) {
      /* A non-zero, varied byte at every position so a length field reads a
       * real value rather than the zero that hides a wrong offset. */
      payload[j] = (uint8_t)((j * 7U + 3U) & 0xFFU);
    }
    for (available = 0U; available <= (size_t)layout->fixed + 64U;
         available += 17U) {
      mine = kdp_op_payload_size(layout->opcode, payload, available);
      reference = gfx_op_payload_size(layout, payload, available);
      CHECK(mine == reference,
            "both engines size every row identically");
      if (mine != reference) {
        printf("  row %s 0x%02X available=%zu kdp=%zu gfx=%zu\n",
               layout->name, layout->opcode, available, mine, reference);
        return;
      }
    }
  }
  CHECK(kdp_crc16(payload, sizeof(payload)) == gfx_crc16(payload, sizeof(payload)),
        "both engines compute the same CRC over the same bytes");
}

int main(void) {
  test_emit();
  if (g_kdp_len != g_direct_len || g_kdp_len == 0U) {
    return failures == 0 ? 1 : failures;
  }
  test_execute();
  test_extension_walk();
  test_shared_core();
  if (failures != 0) {
    printf("FAILURES: %d (gate cross-engine-byte-identity)\n", failures);
    return 1;
  }
  printf("OK cross-engine-byte-identity\n");
  return 0;
}
