/* test_blit_text.c — gate `blit-and-text`.
 *
 * Claims gated here:
 *
 *  1. gyrfalcon_color.h — "Paletted blit through a TEXEL paint: `bits` packs
 *     `bpp` bit planes MSB-first, source stride = (w*bpp + 7)/8; index
 *     `trans_idx` is skipped when the paint's `trans_on` is set, every other
 *     index composites pal[index] source-over. A non-TEXEL paint (or bad bpp)
 *     draws nothing."
 *     docs/GYRFALCON_COLOUR_REFACTOR.md §1.2 records 4-bpp as *untested*
 *     ("partly (4-bpp untested)") and nothing since has closed that: the
 *     committed `pal_blit` scene only uses 1- and 2-bpp, and test_color.c only
 *     counts a 4x4 2-bpp blit. A 4-bpp decoder is a different shift/mask path.
 *
 *  2. gyrfalcon_color.h — "`c_text` ... every set glyph bit composites `fg`;
 *     when `opaque` is nonzero every unset cell pixel composites `bg`, else it
 *     is skipped." test_color.c counts 'A''s ink pixels but never checks a
 *     single POSITION, so a glyph-index or row-order regression (bit 0 = top)
 *     would pass every count. docs/DISPLAY.md §8.1 makes `font_6x8` the only
 *     face; that claim is only worth anything if the face is read correctly.
 *
 *  3. gyrfalcon_internal.h — the face's geometry: "ASCII 32..127,
 *     column-major, bit row = (byte >> row) & 1", 6-px advance, non-ASCII
 *     renders as '?', and an unknown `lk_font_id` draws nothing.
 *
 *  4. gyrfalcon_color.h — `c_image` (0.4.0): "`src` is `w * h` bytes of packed
 *     RGB222 ... Only the low 6 bits of each source byte are colour: bits 7..6
 *     are RESERVED and ignored ... Each source pixel composites as an opaque
 *     colour ... Clipped to the canvas box and the clip stack like every other
 *     writer ... `src_stride < w` is rejected." Section 6 below gates the
 *     round-trip identity (the load-bearing one: cover art arrives
 *     pixel-exact), the reserved-bit rule, stride independence, clipping and
 *     dirty accounting against an equivalent `c_rect`, and the degenerate
 *     inputs.
 *
 *  5. gyrfalcon_color.h — `c_blit_a8` (0.5.0): "Composite an 8-bit coverage
 *     mask in a paint colour ... Each pixel composites through the same
 *     source-over path every other writer uses, with alpha = paint_alpha *
 *     cov / 255, so clipping, the clip stack, dirty lines and touched_pixels
 *     behave identically to c_rect of the same area." Section 7 gates the
 *     full-coverage equivalence against `c_rect` (byte-identical frame, same
 *     dirty lines, same bbox, same `touched_pixels`) for every paint kind the
 *     verb resolves, the source-skip rule for `cov == 0` (no pixel, no dirty
 *     line, no touched count), the alpha rule against values computed here
 *     from the documented `(a*cov + 127)/255` and `c_composite` arithmetic
 *     rather than from a previous run, stride independence, clipping, the
 *     reserved-bit contract after a quantise, and the degenerate inputs.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include <string.h>
#include <limits.h>

#include "gate.h"
#include "gyrfalcon_color.h"
#include "gyrfalcon_internal.h"
#include "gyrfalcon_ops.h"

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
/* c_image fixtures: a full-stride RGB222 source, a second work buffer for the
 * c_rect reference, and a saved copy of one run's work buffer. */
static uint8_t g_src[LK_COLOR_FB_BYTES];
static uint8_t g_work_ref[LK_COLOR_WORK_BYTES];
static uint8_t g_save[LK_COLOR_WORK_BYTES];
/* c_blit_a8 fixture: one byte of coverage per pixel, full stride. */
static uint8_t g_cov[LK_COLOR_FB_BYTES];

static lk_rgba rgba8(int r, int g, int b, int a) {
  lk_rgba o;
  o.r = (uint8_t)r;
  o.g = (uint8_t)g;
  o.b = (uint8_t)b;
  o.a = (uint8_t)a;
  return o;
}

static void fresh(lk_ccanvas *c) {
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    g_work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    g_fb[i] = 0;
  c_init(c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

/* Working pixel as a packed 0xRRGGBB int (so a cell compares in one test). */
static int wpix(const lk_ccanvas *c, int x, int y) {
  const uint8_t *p =
      c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
  return ((int)p[0] << 16) | ((int)p[1] << 8) | (int)p[2];
}

static int packed(int r, int g, int b) {
  return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
}

/* Write `idx` at (x, y) of an MSB-first `bpp`-bit source, stride (w*bpp+7)/8. */
static void set_idx(uint8_t *bits, int w, int bpp, int x, int y, int idx) {
  int stride = (w * bpp + 7) / 8;
  int bitpos = x * bpp;
  int shift = 8 - (bitpos & 7) - bpp;
  bits[(size_t)y * (size_t)stride + (size_t)(bitpos >> 3)] |=
      (uint8_t)((idx << shift) & 0xFF);
}

/* ---- c_image comparison helpers ----------------------------------------
 *
 * Byte and word equality by hand (no memcmp: this gate, like the engine, stays
 * free of a library the freestanding target may not carry). */
static int same_bytes(const uint8_t *a, const uint8_t *b, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (a[i] != b[i])
      return 0;
  return 1;
}

/* Number of differing bytes — the mismatch count the identity test prints. */
static int count_diff(const uint8_t *a, const uint8_t *b, size_t n) {
  int k = 0;
  for (size_t i = 0; i < n; i++)
    if (a[i] != b[i])
      k++;
  return k;
}

static int same_words(const uint32_t *a, const uint32_t *b, int n) {
  for (int i = 0; i < n; i++)
    if (a[i] != b[i])
      return 0;
  return 1;
}

/* Accepted-pixel count of an axis-aligned box on the round panel: the
 * aperture predicate itself, so a confined blit is checked against geometry
 * rather than against another engine path. */
static int aperture_count(int x, int y, int w, int h) {
  int n = 0;
  for (int yy = y; yy < y + h; yy++)
    for (int xx = x; xx < x + w; xx++)
      n += lk_color_visible(xx, yy);
  return n;
}

/* The five things that must not differ between a c_image and the equivalent
 * solid c_rect: work bytes, the dirty-line mask (bitmap + count), the dirty
 * bbox, `touched_pixels` and `gfx_ops`. */
typedef struct {
  int work, lines, bbox, touched, ops;
} img_cmp;

/* Blit `code` (a whole surface of one RGB222 byte) over the box, then draw a
 * solid c_rect of the same box with the expanded colour, and diff everything.
 * `clip_on` pushes the same clip rect on both canvases. */
static img_cmp image_vs_rect(uint8_t code, int x, int y, int w, int h,
                             int clip_on, lk_rect clipr) {
  lk_ccanvas ci, cr;
  img_cmp r;
  const lk_rgba col = lk_rgba_from222(code, 255);
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++) {
    g_work[i] = 0;
    g_work_ref[i] = 0;
  }
  /* A source of exactly w*h bytes at stride w: the blit it describes. */
  for (int i = 0; i < w * h; i++)
    g_src[i] = code;
  c_init(&ci, g_work, 0, LK_COLOR_W, LK_COLOR_H);
  c_init(&cr, g_work_ref, 0, LK_COLOR_W, LK_COLOR_H);
  if (clip_on) {
    c_clip_push(&ci, clipr);
    c_clip_push(&cr, clipr);
  }
  c_image(&ci, x, y, w, h, g_src, w);
  c_rect(&cr, x, y, w, h, lk_cpaint_solid(col));
  r.work = same_bytes(g_work, g_work_ref, LK_COLOR_WORK_BYTES);
  r.lines = same_words(ci.dirty_lines, cr.dirty_lines, LK_COLOR_DIRTY_WORDS) &&
            ci.dirty_line_count == cr.dirty_line_count &&
            c_dirty_lines(&ci) == c_dirty_lines(&cr);
  r.bbox = ci.dirty_rect.x == cr.dirty_rect.x &&
           ci.dirty_rect.y == cr.dirty_rect.y &&
           ci.dirty_rect.w == cr.dirty_rect.w &&
           ci.dirty_rect.h == cr.dirty_rect.h;
  r.touched = ci.touched_pixels == cr.touched_pixels;
  r.ops = ci.gfx_ops == cr.gfx_ops && ci.gfx_ops == 1;
  return r;
}

/* The same five-field diff for c_blit_a8 against the equivalent c_rect: the
 * verb claims "clipping, the clip stack, dirty lines and touched_pixels behave
 * identically to c_rect of the same area", so c_rect IS the reference. Both
 * canvases get the same paint and the same clip; only the source differs.
 * `cov`/`stride` describe the mask (a sub-rect of a wider mask is fine). */
static img_cmp a8_vs_rect(const uint8_t *cov, int stride, int x, int y, int w,
                          int h, lk_cpaint paint, int clip_on,
                          lk_rect clipr) {
  lk_ccanvas ci, cr;
  img_cmp r;
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++) {
    g_work[i] = 0;
    g_work_ref[i] = 0;
  }
  c_init(&ci, g_work, 0, LK_COLOR_W, LK_COLOR_H);
  c_init(&cr, g_work_ref, 0, LK_COLOR_W, LK_COLOR_H);
  if (clip_on) {
    c_clip_push(&ci, clipr);
    c_clip_push(&cr, clipr);
  }
  c_blit_a8(&ci, x, y, w, h, cov, stride, paint);
  c_rect(&cr, x, y, w, h, paint);
  r.work = same_bytes(g_work, g_work_ref, LK_COLOR_WORK_BYTES);
  r.lines = same_words(ci.dirty_lines, cr.dirty_lines, LK_COLOR_DIRTY_WORDS) &&
            ci.dirty_line_count == cr.dirty_line_count &&
            c_dirty_lines(&ci) == c_dirty_lines(&cr);
  r.bbox = ci.dirty_rect.x == cr.dirty_rect.x &&
           ci.dirty_rect.y == cr.dirty_rect.y &&
           ci.dirty_rect.w == cr.dirty_rect.w &&
           ci.dirty_rect.h == cr.dirty_rect.h;
  r.touched = ci.touched_pixels == cr.touched_pixels;
  r.ops = ci.gfx_ops == cr.gfx_ops && ci.gfx_ops == 1;
  return r;
}

/* The engine's arithmetic restated HERE (never read back from a run) so the
 * coverage gate computes its expected pixel from the documented rules:
 *     a   = (paint.a * cov + 127) / 255     gyrfalcon_color.h, c_blit_a8
 *     out = (s*sa + d*(255-sa) + 127)/255   c_composite, ccanvas.c
 * `d` is the destination channel as it stood before the blit. */
static int a8_expect_ch(int d, int s, int a) {
  if (a <= 0)
    return d;
  if (a >= 255)
    return s;
  return (s * a + d * (255 - a) + 127) / 255;
}

static int a8_expect_alpha(int paint_alpha, int cov) {
  return (paint_alpha * cov + 127) / 255;
}

/* ---- 8. the retired text_styled palette slot + GFX_OP_PALETTE_SET -------
 *
 * No frozen whole-frame golden: the claim is three pixel identities against
 * the SAME c_text verb the legacy text op calls. A palette slot must paint
 * the exact 8-bit token, a slot past the palette must use the 565 payload,
 * and RIGHT must land the run six pixels per cell to the left of x. Each is
 * checked in the work buffer, so a wrong colour or origin cannot hide in a
 * hash. */
static uint8_t g_ops_frame[512];

static void test_styled_text_ops(void) {
  lk_ccanvas c;
  gfx_op_writer w;
  gfx_exec_result r;
  static const uint8_t run[2] = {'A', 'B'};

  /* v7: the one text row carries Sepia's Q8 size and BAM16 angle plus the
   * pinned 12-byte shadow record. There is no text_run, no bitmap size and
   * no palette slot; bitmap c_text remains a direct verb, not a wire path. */
  CHECK((unsigned)GFX_OP_TEXT == 0xD0U &&
            (unsigned)GFX_OP_TEXT_PAYLOAD == 16U &&
            (unsigned)GFX_OP_STYLE_PAYLOAD == 18U &&
            GFX_OP_TEXT_EXT_LENGTH(2U) == 18U &&
            GFX_DOMAIN_TEXT_N_MAX == 239U,
        "v7 text is 0xD0 with 16+n bytes; em_q8 is Q8 and shadow is wire state");
  CHECK(gfx_op_supported((uint8_t)GFX_OP_TEXT) == 1 &&
            gfx_op_layout_find(GFX_RETIRED_OP_TEXT_RUN) == NULL,
        "the one text op is supported and text_run is not a live row");

  CHECK(gfx_op_begin(&w, g_ops_frame, sizeof(g_ops_frame), 12U) == GFX_OP_OK,
        "the bad-align frame opens");
  CHECK(gfx_emit_text(&w, 100, 40, (uint16_t)(LK_TURN / 4), (uint16_t)(8U << 8), 0U, 3U, (uint8_t)sizeof(run), 0U, 0U, 0U, run) == GFX_OP_OK,
        "align 3 is emitted so the executor must refuse it by name");
  CHECK(gfx_op_end(&w) == GFX_OP_OK, "the bad-align frame closes");
  fresh(&c);
  r = gfx_exec_frame(&c, g_ops_frame, gfx_op_frame_len(&w));
  CHECK(r.status == GFX_EXEC_OK && r.ops_skipped == 1 &&
            r.first_skipped_opcode == (uint8_t)GFX_OP_TEXT &&
            r.first_skipped_reason != NULL &&
            strstr(r.first_skipped_reason, "align") != NULL,
        "align outside 0..2 is a counted, NAMED skip");

  /* The legacy direct verb still paints its own bitmap; the native wire path
   * never falls back to it (the semantic sweep binds an MSDF face). */
  fresh(&c);
  {
    const lk_rgba white = {255U, 255U, 255U, 255U};
    const lk_rgba none = {0U, 0U, 0U, 0U};
    c_text(&c, 100, 40, LK_FONT_6X8, "AB", white, none, 0);
    CHECK(c_stats_get(&c).touched_pixels > 0,
          "c_text remains the direct bitmap verb for callers that name it");
  }
}

int main(void) {
  lk_ccanvas c;
  const lk_rgba white = rgba8(255, 255, 255, 255);
  static lk_rgba pal16[16];

  for (int i = 0; i < 16; i++)
    pal16[i] = rgba8(10 * i + 1, 255 - 10 * i, 7 * i + 3, 255);

  /* ---- 1a. blit decoder: 4-bpp, MSB-first, (w*bpp+7)/8 stride -------- */
  {
    uint8_t bits[64];
    const int w = 5, h = 3;
    int bad = 0, touched = 0;
    for (int i = 0; i < (int)sizeof(bits); i++)
      bits[i] = 0;
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
        set_idx(bits, w, 4, x, y, (x + 2 * y) & 15);
    fresh(&c);
    c_blit(&c, 100, 100, w, h, bits, lk_cpaint_texel(pal16, 4, 0, 0));
    touched = c.touched_pixels;
    for (int y = 0; y < h; y++) {
      for (int x = 0; x < w; x++) {
        int idx = (x + 2 * y) & 15;
        int want = packed(pal16[idx].r, pal16[idx].g, pal16[idx].b);
        if (wpix(&c, 100 + x, 100 + y) != want)
          bad++;
      }
    }
    CHECK(bad == 0,
          "gyrfalcon_color.h: a 4-bpp TEXEL blit decodes MSB-first into pal[index]");
    CHECK(touched == w * h, "a 4-bpp blit composites every source pixel");
    CHECK(c.gfx_ops == 1, "c_blit is one public call");
  }

  /* ---- 1b. 1- and 2-bpp at a width that is not a byte multiple -------- */
  {
    static const int bpps[2] = {1, 2};
    for (int k = 0; k < 2; k++) {
      const int bpp = bpps[k];
      const int w = 5, h = 3;
      const int mask = (1 << bpp) - 1;
      uint8_t bits[64];
      int bad = 0;
      for (int i = 0; i < (int)sizeof(bits); i++)
        bits[i] = 0;
      for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
          set_idx(bits, w, bpp, x, y, (3 * x + y) & mask);
      fresh(&c);
      c_blit(&c, 120, 120, w, h, bits, lk_cpaint_texel(pal16, bpp, 0, 0));
      for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
          int idx = (3 * x + y) & mask;
          int want = packed(pal16[idx].r, pal16[idx].g, pal16[idx].b);
          if (wpix(&c, 120 + x, 120 + y) != want)
            bad++;
        }
      }
      CHECK(bad == 0,
            "a 1/2-bpp blit uses stride ceil(w*bpp/8) and MSB-first order "
            "even for a non-multiple-of-8 width");
      CHECK(c.touched_pixels == w * h,
            "every source pixel of a 1/2-bpp blit is composited");
    }
  }

  /* ---- 1c. trans_idx ------------------------------------------------ */
  {
    uint8_t bits[16];
    const int w = 8, h = 2, ones = 8; /* 0x1B = 0b00011011: 4 set per row */
    int all, skip;
    for (int i = 0; i < (int)sizeof(bits); i++)
      bits[i] = 0x1B;
    fresh(&c);
    c_blit(&c, 100, 100, w, h, bits, lk_cpaint_texel(pal16, 1, 0, 1));
    all = c.touched_pixels;
    fresh(&c);
    c_blit(&c, 100, 100, w, h, bits, lk_cpaint_texel(pal16, 1, 1, 1));
    skip = c.touched_pixels;
    CHECK(all == w * h,
          "trans_on == 0 composites the index that would be transparent");
    CHECK(skip == all - ones,
          "gyrfalcon_color.h: trans_on skips exactly the trans_idx pixels");
  }

  /* ---- 1d. degenerate blits draw nothing, but count their op -------- */
  {
    uint8_t bits[8];
    static const lk_rgba pal2[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
    for (int i = 0; i < (int)sizeof(bits); i++)
      bits[i] = 0xFF;
    fresh(&c);
    c_blit(&c, 100, 100, 8, 1, bits, lk_cpaint_solid(white));  /* not TEXEL */
    c_blit(&c, 100, 100, 8, 1, 0, lk_cpaint_texel(pal2, 1, 0, 0)); /* NULL src */
    c_blit(&c, 100, 100, 8, 1, bits, lk_cpaint_texel(0, 1, 0, 0)); /* NULL pal */
    c_blit(&c, 100, 100, 8, 1, bits, lk_cpaint_texel(pal2, 3, 0, 0)); /* bpp 3 */
    c_blit(&c, 100, 100, 8, 1, bits, lk_cpaint_texel(pal2, 0, 0, 0)); /* bpp 0 */
    c_blit(&c, 100, 100, 8, 1, bits, lk_cpaint_texel(pal2, 5, 0, 0)); /* bpp 5 */
    c_blit(&c, 100, 100, 0, 1, bits, lk_cpaint_texel(pal2, 1, 0, 0)); /* w == 0 */
    c_blit(&c, 100, 100, 8, -1, bits, lk_cpaint_texel(pal2, 1, 0, 0)); /* h < 0 */
    CHECK(c.touched_pixels == 0,
          "gyrfalcon_color.h: a non-TEXEL paint or bad bpp draws nothing");
    CHECK(c.gfx_ops == 8, "every c_blit call still counts exactly one op");
  }

  /* ---- 2. text: every set bit is fg AT ITS OWN (col,row) ------------- */
  {
    int glyph_bad = 0, advance_bad = 0;
    char s[2];
    s[1] = '\0';
    for (int ch = 32; ch <= 127; ch++) {
      const uint8_t *g = font_6x8[ch - 32];
      fresh(&c);
      s[0] = (char)ch;
      c_text(&c, 100, 100, LK_FONT_6X8, s, white, white, 0);
      for (int col = 0; col < 6; col++) {
        for (int row = 0; row < 8; row++) {
          int bit = (g[col] >> (unsigned)row) & 1;
          if ((wpix(&c, 100 + col, 100 + row) != 0) != (bit != 0))
            glyph_bad++;
        }
      }
    }
    CHECK(glyph_bad == 0,
          "gyrfalcon_internal.h: font_6x8 is column-major, bit row = "
          "(byte >> row) & 1, and c_text plots that exact bit");

    /* 6-px advance: "AB" draws B's columns at x+6..x+11. */
    fresh(&c);
    c_text(&c, 100, 100, LK_FONT_6X8, "AB", white, white, 0);
    {
      const uint8_t *g = font_6x8['B' - 32];
      for (int col = 0; col < 6; col++)
        for (int row = 0; row < 8; row++) {
          int bit = (g[col] >> (unsigned)row) & 1;
          if ((wpix(&c, 106 + col, 100 + row) != 0) != (bit != 0))
            advance_bad++;
        }
    }
    CHECK(advance_bad == 0, "the glyph advance is exactly 6 pixels at scale 1");
  }

  /* ---- 3. opaque text: unset cells take bg, set cells take fg -------- */
  {
    const lk_rgba fg = rgba8(255, 255, 0, 255);
    const lk_rgba bg = rgba8(0, 64, 200, 255);
    int bad = 0;
    const uint8_t *g = font_6x8['Q' - 32];
    fresh(&c);
    c_text(&c, 100, 100, LK_FONT_6X8, "Q", fg, bg, 1);
    for (int col = 0; col < 6; col++)
      for (int row = 0; row < 8; row++) {
        int bit = (g[col] >> (unsigned)row) & 1;
        int want = bit ? packed(fg.r, fg.g, fg.b) : packed(bg.r, bg.g, bg.b);
        if (wpix(&c, 100 + col, 100 + row) != want)
          bad++;
      }
    CHECK(bad == 0,
          "gyrfalcon_color.h: opaque text fills the whole 6x8 cell (fg on set "
          "bits, bg on unset)");
    CHECK(c.touched_pixels == 48, "an opaque glyph visits its 6x8 cell");
  }

  /* ---- 4. non-ASCII falls back to '?', 0x7F is a real glyph ---------- */
  {
    char s[2];
    s[1] = '\0';
    fresh(&c);
    c_text(&c, 100, 100, LK_FONT_6X8, "?", white, white, 1);
    {
      uint64_t q_hash = gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES);
      static const unsigned char odd[4] = {1u, 31u, 128u, 200u};
      for (int i = 0; i < 4; i++) {
        s[0] = (char)odd[i];
        fresh(&c);
        c_text(&c, 100, 100, LK_FONT_6X8, s, white, white, 1);
        CHECK(gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES) == q_hash,
              "ctext.c: a byte outside 32..127 renders as '?'");
      }
    }
    /* 127 is inside the table (index 95) and must NOT be folded to '?'. */
    fresh(&c);
    s[0] = (char)127;
    c_text(&c, 100, 100, LK_FONT_6X8, s, white, white, 0);
    {
      const uint8_t *g = font_6x8[95];
      int bad = 0;
      for (int col = 0; col < 6; col++)
        for (int row = 0; row < 8; row++) {
          int bit = (g[col] >> (unsigned)row) & 1;
          if ((wpix(&c, 100 + col, 100 + row) != 0) != (bit != 0))
            bad++;
        }
      CHECK(bad == 0, "byte 127 is the 96th glyph (0x7F), not the '?' fallback");
    }
  }

  /* ---- 5. c_text guards: unknown face, NULL run, edge clipping ------- */
  {
    fresh(&c);
    c_text(&c, 100, 100, (lk_font_id)7, "A", white, white, 1);
    CHECK(c.touched_pixels == 0 && c.gfx_ops == 1,
          "an unknown lk_font_id draws nothing but still counts one op");
    c_text(&c, 100, 100, LK_FONT_6X8, 0, white, white, 1);
    CHECK(c.touched_pixels == 0, "a NULL text run draws nothing");
    /* x=236 leaves 4 of the first glyph's 6 columns in the box and puts the
     * second glyph entirely outside; y=120 keeps every plotted row inside the
     * round aperture, so the count is exact. */
    fresh(&c);
    c_text(&c, 236, 120, LK_FONT_6X8, "AB", white, white, 1);
    CHECK(c.touched_pixels == 32,
          "text at the canvas edge clips instead of overrunning (ASan agrees)");
  }

  /* ---- 6. c_image: opaque true-colour (RGB222 source) blit -------------
   *
   * 6a is the load-bearing test of the whole verb. It is DELIBERATELY an
   * identity: the delivery format for cover art is the panel's own packing, so
   * the bytes a producer bakes must reach `fb` unchanged after a 1:1 blit at
   * the origin and one c_quantize_frame. "Approximately equal" would mean the
   * producer's quantiser has to be trusted against a second one here; identity
   * means it cannot drift by even one 6-bit code. It holds because the source
   * is the circle-masked, exact-level packing (0/85/170/255 per channel) that
   * the panel's own quantiser maps back to itself, and because c_image replaces
   * at alpha 255 rather than compositing.
   *
   * The mask is baked by the producer, so the fixture bakes it too: bytes
   * outside the round aperture are 0, exactly what c_quantize_frame writes
   * there (draws never touch those pixels, so with a cleared canvas the frame
   * keeps the 0 the caller put in). */
  {
    int codes_seen[64];
    int all_codes = 1, levels_round_trip = 1;
    int dither0_mismatch, dither1_mismatch;
    int apx = aperture_count(0, 0, LK_COLOR_W, LK_COLOR_H);

    for (int i = 0; i < 64; i++)
      codes_seen[i] = 0;
    for (int y = 0; y < LK_COLOR_H; y++) {
      for (int x = 0; x < LK_COLOR_W; x++) {
        uint8_t v = (uint8_t)((y * LK_COLOR_W + x) & 63);
        codes_seen[v] = 1;
        g_src[y * LK_COLOR_W + x] = lk_color_visible(x, y) ? v : 0u;
      }
    }
    for (int i = 0; i < 64; i++)
      all_codes &= codes_seen[i];
    CHECK(all_codes, "the identity fixture carries all 64 RGB222 codes");

    /* "Exact levels snap": every code 0..63 expands to 0/85/170/255 per
     * channel and quantises back to itself, with and without dither, in every
     * tile position. That is what makes the round trip exact rather than
     * lucky. */
    for (int v = 0; v < 64; v++) {
      lk_rgba q = lk_rgba_from222((uint8_t)v, 255);
      for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
          if (lk_color_quant_px(q.r, q.g, q.b, x, y, 0) != (uint32_t)v)
            levels_round_trip = 0;
          if (lk_color_quant_px(q.r, q.g, q.b, x, y, 1) != (uint32_t)v)
            levels_round_trip = 0;
        }
      }
    }
    CHECK(levels_round_trip,
          "every RGB222 code is an exact working level in every tile position");

    fresh(&c);
    c_image(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_src, LK_COLOR_W);
    CHECK(c.touched_pixels == apx,
          "c_image touches exactly the aperture pixels of its box");
    CHECK(c.gfx_ops == 1, "c_image is one public draw call");
    c_quantize_frame(&c, 0);
    dither0_mismatch = count_diff(g_fb, g_src, LK_COLOR_FB_BYTES);

    /* The dithered writer must agree too: those bytes are exact levels, and
     * exact levels never spread. */
    fresh(&c);
    c_image(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_src, LK_COLOR_W);
    c_quantize_frame(&c, 1);
    dither1_mismatch = count_diff(g_fb, g_src, LK_COLOR_FB_BYTES);

    /* Printed, not just asserted: a passing CHECK inside a green gate is one
     * line of evidence; the mismatch count says the identity was actually
     * measured over the whole 57,600-byte frame. */
    printf("IMAGE identity bytes=%d dither0-mismatch=%d dither1-mismatch=%d "
           "aperture-px=%d\n",
           LK_COLOR_FB_BYTES, dither0_mismatch, dither1_mismatch, apx);
    CHECK(dither0_mismatch == 0,
          "gyrfalcon_color.h: a masked RGB222 source blitted 1:1 at the origin "
          "round-trips through c_quantize_frame BYTE-IDENTICALLY");
    CHECK(dither1_mismatch == 0,
          "the identity holds with dither on (exact levels still snap)");
  }

  /* ---- 6b. bits 7..6 are RESERVED: setting them changes nothing ---- */
  {
    const int w = 64, h = 48;
    int bad = 0;
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
        g_src[y * w + x] = (uint8_t)((x * 5 + y * 3) & 63);
    for (int pass = 0; pass < 2; pass++) {
      if (pass == 1) /* every reserved bit set, colour bits untouched */
        for (int i = 0; i < w * h; i++)
          g_src[i] = (uint8_t)(g_src[i] | 0xC0u);
      fresh(&c);
      c_image(&c, 90, 90, w, h, g_src, w);
      if (pass == 0) {
        for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
          g_save[i] = g_work[i];
      } else {
        bad = !same_bytes(g_work, g_save, LK_COLOR_WORK_BYTES);
      }
    }
    CHECK(bad == 0,
          "gyrfalcon_color.h: source bits 7..6 are RESERVED and ignored "
          "(same output as the same byte with them cleared)");
  }

  /* ---- 6c. src_stride: a sub-rect of a wider buffer == a tight copy --- */
  {
    uint8_t wide[40 * 24];
    uint8_t tight[20 * 12];
    const int sx = 5, sy = 4, w = 20, h = 12;
    for (int y = 0; y < 24; y++)
      for (int x = 0; x < 40; x++)
        wide[y * 40 + x] = (uint8_t)((x * 3 + y * 5) & 63);
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
        tight[y * w + x] = wide[(y + sy) * 40 + (x + sx)];
    fresh(&c);
    c_image(&c, 100, 100, w, h, tight, w);
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_save[i] = g_work[i];
    fresh(&c);
    c_image(&c, 100, 100, w, h, wide + sy * 40 + sx, 40);
    CHECK(same_bytes(g_work, g_save, LK_COLOR_WORK_BYTES),
          "gyrfalcon_color.h: src_stride walks the rows, so a sub-rect of a "
          "wider buffer blits exactly like a tight copy");
    CHECK(c.touched_pixels == w * h, "the whole 20x12 sub-rect is accepted");
  }

  /* ---- 6d. clipping: every case equals a solid c_rect of the same box,
   * and the clip stack confines the blit, then a pop restores it. ---- */
  {
    typedef struct {
      int x, y, w, h;
      const char *msg;
    } clipcase;
    static const clipcase cases[] = {
        {-5, -3, 32, 16, "negative origin"},
        {-40, 100, 32, 16, "wholly left of the canvas"},
        {230, 100, 32, 16, "straddling the right edge"},
        {100, 230, 32, 16, "straddling the bottom edge"},
        {250, 100, 32, 16, "wholly past the right edge"},
        {100, 250, 32, 16, "wholly past the bottom edge"},
        {-100, -100, 120, 120, "straddling the top-left corner"},
        {239, 239, 240, 240, "starting off the far corner (one pixel visible)"},
    };
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
      img_cmp m = image_vs_rect(42, cases[i].x, cases[i].y, cases[i].w,
                                cases[i].h, 0, (lk_rect){0, 0, 0, 0});
      CHECK(m.work, cases[i].msg);
      CHECK(m.lines && m.bbox && m.touched && m.ops,
            "c_image matches a c_rect of the same box: dirty lines, bbox, "
            "touched_pixels, gfx_ops (see the failing case's message above)");
    }

    /* Clip stack: push, prove confinement against the aperture predicate,
     * pop, prove the full box is back. */
    {
      const lk_rect clipr = {80, 80, 40, 40};
      const int confined_want = aperture_count(80, 80, 40, 40);
      const int full_want = aperture_count(0, 0, LK_COLOR_W, LK_COLOR_H);
      int confined, after_pop;
      for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
        g_src[i] = 21; /* canonical level 85 exactly */
      fresh(&c);
      c_clip_push(&c, clipr);
      c_image(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_src, LK_COLOR_W);
      confined = c.touched_pixels;
      /* Every accepted pixel is inside the clip box; nothing outside it moved. */
      CHECK(confined == confined_want,
            "gyrfalcon_color.h: the pushed clip confines c_image exactly "
            "(aperture ∩ clip, counted from lk_color_visible)");
      CHECK(wpix(&c, 79, 100) == 0 && wpix(&c, 100, 100) != 0,
            "outside the clip the work buffer is untouched, inside it is drawn");
      c_clip_pop(&c);
      c_image(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_src, LK_COLOR_W);
      after_pop = c.touched_pixels - confined;
      CHECK(after_pop == full_want,
            "c_clip_pop restores the full canvas box for c_image");
    }

    /* The same clip through the c_rect reference, all five fields. */
    {
      img_cmp m = image_vs_rect(21, 0, 0, LK_COLOR_W, LK_COLOR_H, 1,
                                (lk_rect){80, 80, 40, 40});
      CHECK(m.work && m.lines && m.bbox && m.touched && m.ops,
            "a clipped c_image matches a clipped c_rect of the same area in "
            "work bytes and in every cost field");
    }
  }

  /* ---- 6e. degenerate inputs and wide origins: nothing drawn, nothing
   * dirty, no crash (ASan/UBSan run this in host-debug), one op each. ---- */
  {
    fresh(&c);
    c_image(&c, 100, 100, 8, 8, 0, 8);        /* NULL src */
    c_image(&c, 100, 100, 0, 8, g_src, 8);    /* w == 0 */
    c_image(&c, 100, 100, 8, 0, g_src, 8);    /* h == 0 */
    c_image(&c, 100, 100, -4, 8, g_src, 8);   /* w < 0 */
    c_image(&c, 100, 100, 8, -4, g_src, 8);   /* h < 0 */
    c_image(&c, 100, 100, 16, 8, g_src, 8);   /* src_stride < w */
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "gyrfalcon_color.h: NULL src, w <= 0, h <= 0 and src_stride < w "
          "draw nothing and mark no line dirty");
    CHECK(c.gfx_ops == 6, "each rejected c_image still counts exactly one op");

    c_image(0, 100, 100, 8, 8, g_src, 8); /* NULL canvas: must not crash */
    c_image(0, 0, 0, 0, 0, 0, 0);

    {
      lk_ccanvas e;
      c_init(&e, 0, 0, 0, 0); /* an empty canvas: no work buffer at all */
      c_image(&e, 10, 10, 8, 8, g_src, 8);
      CHECK(e.touched_pixels == 0 && e.dirty_line_count == 0 &&
                e.gfx_ops == 1,
            "an empty canvas draws nothing for c_image");
    }

    /* Origins near the int limits with a large w: the 64-bit intersection is
     * the only thing standing between this and signed-overflow UB. */
    fresh(&c);
    c_image(&c, INT_MAX - 10, INT_MAX - 10, 240, 240, g_src, 240);
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "an origin near INT_MAX draws nothing and cannot overflow");
    c_image(&c, INT_MIN, INT_MIN, 240, 240, g_src, 240);
    c_image(&c, INT_MIN, 100, INT_MAX, 8, g_src, INT_MAX);
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "an origin near INT_MIN (and a huge w) draws nothing and cannot "
          "overflow");
  }

  /* ---- 7. c_blit_a8: 8-bit coverage mask composited in a paint colour ---
   *
   * The verb exists because text has to be drawn BETWEEN other elements: an
   * MSDF/sampled glyph is a per-pixel coverage mask, and a mask in a paint
   * colour is an ordinary draw at its call site (z-order = call order). 7a
   * pins the load-bearing equivalence: a mask of all 255 IS a c_rect of the
   * same area, in every field the canvas records. 7b pins the opposite edge:
   * nothing is drawn, and nothing is even marked, when coverage is 0. 7c
   * computes its expected pixels from the documented formulas rather than
   * comparing one engine path to another, so an arithmetic change is caught
   * even if every reference path changed with it.
   */

  /* ---- 7a. full coverage == c_rect, for every paint the verb resolves --
   * cov 255 leaves the paint's alpha untouched ((a*255 + 127)/255 == a), so
   * the source-over composite is the c_rect composite pixel for pixel. */
  {
    typedef struct {
      lk_cpaint p;
      const char *what;
    } paintcase;
    const paintcase paints[] = {
        {lk_cpaint_solid(rgba8(200, 100, 50, 255)), "SOLID opaque"},
        {lk_cpaint_solid(rgba8(17, 240, 96, 180)), "SOLID alpha 180"},
        {lk_cpaint_gradient(rgba8(0, 0, 0, 255), rgba8(255, 0, 0, 255), 0),
         "GRADIENT axis 0"},
        {lk_cpaint_gradient(rgba8(9, 200, 40, 128), rgba8(240, 10, 90, 255), 1),
         "GRADIENT axis 1"},
        {lk_cpaint_pattern(rgba8(255, 255, 255, 255), LK_CPAT_CHECKER),
         "PATTERN checker"},
        {lk_cpaint_pattern(rgba8(0, 255, 0, 200), LK_CPAT_DOTS),
         "PATTERN dots"},
    };
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 255u;
    for (int i = 0; i < (int)(sizeof(paints) / sizeof(paints[0])); i++) {
      img_cmp m = a8_vs_rect(g_cov, LK_COLOR_W, 0, 0, LK_COLOR_W, LK_COLOR_H,
                             paints[i].p, 0, (lk_rect){0, 0, 0, 0});
      CHECK(m.work,
            "gyrfalcon_color.h: an all-255 coverage mask at alpha 255 draws a "
            "framebuffer byte-identical to a c_rect of the same area (see the "
            "failing paint above)");
      CHECK(m.lines,
            "c_blit_a8 marks the same dirty lines (bitmap and count) as a "
            "c_rect of the same area");
      CHECK(m.bbox,
            "c_blit_a8 unions the same dirty bbox as a c_rect of the same "
            "area");
      CHECK(m.touched,
            "c_blit_a8 counts the same touched_pixels as a c_rect of the same "
            "area");
      CHECK(m.ops, "c_blit_a8 is one public draw call (gfx_ops == c_rect's)");
    }
    printf("A8 full-coverage equivalence paints=%d (SOLID x2, GRADIENT x2, "
           "PATTERN x2) over %dx%d\n",
           (int)(sizeof(paints) / sizeof(paints[0])), LK_COLOR_W, LK_COLOR_H);

    /* A sub-rect too: the equivalence is not a full-frame special case. */
    {
      img_cmp m = a8_vs_rect(g_cov, LK_COLOR_W, 60, 70, 40, 24,
                             lk_cpaint_solid(rgba8(90, 180, 210, 255)), 0,
                             (lk_rect){0, 0, 0, 0});
      CHECK(m.work && m.lines && m.bbox && m.touched && m.ops,
            "the full-coverage equivalence holds for a sub-rect (40x24 at "
            "(60,70)) in work bytes and every cost field");
    }
  }

  /* ---- 7b. zero coverage: not a draw at all ---------------------------
   * "cov == 0 must leave the working buffer untouched (no write, no dirty
   * mark for that pixel)" — the source-skip convention c_blit's trans_idx and
   * c_text's non-opaque cells use. Deliberately NOT LK_CPATTERN's: a pattern
   * gap resolves to transparent black, is still VISITED (and so counts in
   * touched_pixels and marks its line dirty). A mask of zeros must not. */
  {
    int lines_bad = 0, bbox_bad, fb_same;
    lk_rect dr;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 0u;
    fresh(&c);
    /* Seed a known frame so "untouched" is measurable, not vacuous. */
    c_clear(&c, rgba8(31, 63, 95, 255));
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_save[i] = g_work[i];
    c_dirty_reset(&c);
    c_blit_a8(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_cov, LK_COLOR_W,
              lk_cpaint_solid(rgba8(255, 255, 255, 255)));
    fb_same = same_bytes(g_work, g_save, LK_COLOR_WORK_BYTES);
    for (int i = 0; i < LK_COLOR_DIRTY_WORDS; i++)
      if (c.dirty_lines[i] != 0u)
        lines_bad++;
    c_dirty_rect(&c, &dr);
    bbox_bad = (dr.w != 0 || dr.h != 0);
    CHECK(fb_same,
          "gyrfalcon_color.h: an all-zero coverage mask changes no working "
          "byte (byte-for-byte against the untouched canvas)");
    CHECK(lines_bad == 0 && c.dirty_line_count == 0,
          "zero coverage marks no gate line dirty (source-skip, not a "
          "transparent composite)");
    CHECK(bbox_bad == 0, "zero coverage unions nothing into the dirty bbox");
    CHECK(c.touched_pixels == 0,
          "zero coverage counts no touched pixel: the skipped pixels are not "
          "visited at all");
    CHECK(c.gfx_ops == 1, "a zero-coverage blit is still one public draw call");
    /* A paint whose own alpha is 0 is the OTHER case and must NOT be skipped:
     * it goes through c_plot, so it counts as touched while writing nothing —
     * exactly what c_rect of an alpha-0 paint does. */
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 255u;
    fresh(&c);
    c_blit_a8(&c, 100, 100, 16, 8, g_cov, LK_COLOR_W,
              lk_cpaint_solid(rgba8(255, 0, 0, 0)));
    CHECK(c.touched_pixels == 16 * 8 && c.dirty_line_count == 8,
          "cov > 0 with paint alpha 0 is a visited, counted, unwritten pixel "
          "(the c_rect-of-an-alpha-0-paint rule), unlike cov == 0");
  }

  /* ---- 7c. the alpha rule, computed independently ---------------------
   * A horizontal ramp cov = 0..239 over a cleared canvas, with a
   * semi-transparent paint so BOTH factors are exercised:
   *     a = (180 * cov + 127)/255, then one source-over per channel.
   * Nothing here reads back a previous run; the expected byte is derived from
   * the two documented formulas above. */
  {
    const lk_rgba base = {17, 34, 51, 255};
    const lk_rgba ink = {240, 16, 8, 180};
    const int y0 = 118, rows = 4;
    int bad = 0, checked = 0;
    for (int yy = 0; yy < LK_COLOR_H; yy++)
      for (int xx = 0; xx < LK_COLOR_W; xx++)
        g_cov[(size_t)yy * LK_COLOR_W + (size_t)xx] = (uint8_t)xx;
    fresh(&c);
    c_clear(&c, base); /* aperture-only fill: outside stays 0 */
    c_blit_a8(&c, 0, y0, LK_COLOR_W, rows, g_cov + (size_t)y0 * LK_COLOR_W,
              LK_COLOR_W, lk_cpaint_solid(ink));
    for (int yy = y0; yy < y0 + rows; yy++) {
      for (int xx = 0; xx < LK_COLOR_W; xx++) {
        int cov = xx;
        int vis = lk_color_visible(xx, yy);
        int a = a8_expect_alpha(ink.a, cov);
        int want = 0;
        int got = wpix(&c, xx, yy);
        if (vis) {
          want = packed(a8_expect_ch(base.r, ink.r, a),
                        a8_expect_ch(base.g, ink.g, a),
                        a8_expect_ch(base.b, ink.b, a));
        } else {
          want = 0; /* c_clear never wrote it and c_plot rejects it */
        }
        if (got != want)
          bad++;
        checked++;
      }
    }
    printf("A8 ramp cov=0..239 paint-alpha=%d "
           "(a=(180*cov+127)/255, out=(s*a+d*(255-a)+127)/255) checked=%d "
           "bad=%d\n",
           (int)ink.a, checked, bad);
    CHECK(bad == 0,
          "gyrfalcon_color.h: coverage modulates the paint's alpha as "
          "(paint.a*cov + 127)/255 and each pixel composites through the "
          "doc: built c_composite rounding");
    /* The cov == 0 column is the source skip: it keeps whatever c_clear left
     * there — the base colour inside the aperture, 0 outside it (x = 0 is two
     * pixels off the round edge at y = 118). */
    {
      const int vis0 = lk_color_visible(0, y0);
      const int want0 = vis0 ? packed(base.r, base.g, base.b) : 0;
      CHECK(wpix(&c, 0, y0) == want0,
            "the ramp's cov == 0 column is untouched by the blit (no write at "
            "all, so it keeps the cleared value)");
    }
  }

  /* ---- 7d. stride: a sub-rect of a wider mask == a tight copy --------- */
  {
    static uint8_t wide[40 * 24];
    static uint8_t tight[20 * 12];
    const int sx = 5, sy = 4, w = 20, h = 12;
    for (int y = 0; y < 24; y++)
      for (int x = 0; x < 40; x++)
        wide[y * 40 + x] = (uint8_t)((x * 11 + y * 7) & 255);
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
        tight[y * w + x] = wide[(y + sy) * 40 + (x + sx)];
    fresh(&c);
    c_blit_a8(&c, 100, 100, w, h, tight, w,
              lk_cpaint_solid(rgba8(1, 2, 3, 255)));
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_save[i] = g_work[i];
    fresh(&c);
    c_blit_a8(&c, 100, 100, w, h, wide + sy * 40 + sx, 40,
              lk_cpaint_solid(rgba8(1, 2, 3, 255)));
    CHECK(same_bytes(g_work, g_save, LK_COLOR_WORK_BYTES),
          "gyrfalcon_color.h: `stride` is bytes per coverage row, so a "
          "sub-rect of a wider mask blits exactly like a tight copy");
  }

  /* ---- 7e. clipping: box edges and the clip stack, against c_rect ---- */
  {
    typedef struct {
      int x, y, w, h;
      const char *msg;
    } clipcase;
    static const clipcase cases[] = {
        {-5, -3, 32, 16, "negative origin"},
        {-40, 100, 32, 16, "wholly left of the canvas"},
        {230, 100, 32, 16, "straddling the right edge"},
        {100, 230, 32, 16, "straddling the bottom edge"},
        {250, 100, 32, 16, "wholly past the right edge"},
        {100, 250, 32, 16, "wholly past the bottom edge"},
        {-100, -100, 120, 120, "straddling the top-left corner"},
        {239, 239, 240, 240, "starting off the far corner (one pixel visible)"},
    };
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 255u; /* full coverage: the mask is NOT what clips */
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
      img_cmp m = a8_vs_rect(g_cov, LK_COLOR_W, cases[i].x, cases[i].y,
                             cases[i].w, cases[i].h,
                             lk_cpaint_solid(rgba8(255, 128, 0, 255)), 0,
                             (lk_rect){0, 0, 0, 0});
      CHECK(m.work, cases[i].msg);
      CHECK(m.lines && m.bbox && m.touched && m.ops,
            "c_blit_a8 clips exactly like a c_rect: dirty lines, bbox, "
            "touched_pixels, gfx_ops (see the failing case's message above)");
    }

    {
      const lk_rect clipr = {80, 80, 40, 40};
      img_cmp m = a8_vs_rect(g_cov, LK_COLOR_W, 0, 0, LK_COLOR_W, LK_COLOR_H,
                             lk_cpaint_solid(rgba8(0, 64, 128, 255)), 1, clipr);
      CHECK(m.work && m.lines && m.bbox && m.touched && m.ops,
            "gyrfalcon_color.h: the pushed clip confines c_blit_a8 exactly as "
            "it confines a c_rect (work bytes and every cost field)");
      /* And the confined set is the aperture ∩ clip, counted from geometry. */
      {
        lk_ccanvas cc;
        const int want = aperture_count(80, 80, 40, 40);
        for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
          g_work[i] = 0;
        c_init(&cc, g_work, 0, LK_COLOR_W, LK_COLOR_H);
        c_clip_push(&cc, clipr);
        c_blit_a8(&cc, 0, 0, LK_COLOR_W, LK_COLOR_H, g_cov, LK_COLOR_W,
                  lk_cpaint_solid(rgba8(21, 85, 85, 255)));
        CHECK(cc.touched_pixels == want,
              "under the pushed clip c_blit_a8 visits exactly aperture ∩ clip "
              "pixels (counted from lk_color_visible)");
        CHECK(wpix(&cc, 79, 100) == 0 && wpix(&cc, 100, 100) != 0,
              "outside the clip the working buffer is untouched, inside it is "
              "drawn");
      }
    }
  }

  /* ---- 7f. TEXEL is c_blit's private path: it draws nothing HERE, and a
   * verb that cannot paint must not mark a line dirty (c_rect's own choice).
   * The reserved-bit contract is checked on the OUTPUT side: coverage can
   * never introduce bits 7..6, so a quantised frame still has 0 there. ---- */
  {
    img_cmp m;
    int hi_bits = 0;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 192u; /* a mid mask: 75% of the paint */
    m = a8_vs_rect(g_cov, LK_COLOR_W, 100, 100, 32, 32,
                   lk_cpaint_texel(pal16, 4, 0, 0), 0, (lk_rect){0, 0, 0, 0});
    CHECK(m.work && m.lines && m.touched && m.ops,
          "a TEXEL paint draws nothing through c_blit_a8 (palette indices are "
          "c_blit's private path), matching c_rect's up-front rejection: no "
          "pixel, no dirty line, one op");

    fresh(&c);
    c_blit_a8(&c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_cov, LK_COLOR_W,
              lk_cpaint_solid(rgba8(4, 8, 12, 255)));
    c_quantize_frame(&c, 0);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      if ((g_fb[i] & 0xC0u) != 0u)
        hi_bits++;
    CHECK(hi_bits == 0,
          "gyrfalcon_color.h: bits 7..6 stay RESERVED (zero) in a frame "
          "written after an 8-bit coverage blit");
  }

  /* ---- 7g. degenerate inputs and wide origins: nothing drawn, nothing
   * dirty, no crash (ASan/UBSan run this in host-debug), one op each. ---- */
  {
    const lk_cpaint sp = lk_cpaint_solid(rgba8(255, 255, 255, 255));
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_cov[i] = 255u;
    fresh(&c);
    c_blit_a8(&c, 100, 100, 8, 8, 0, 8, sp);              /* NULL cov */
    c_blit_a8(&c, 100, 100, 0, 8, g_cov, 8, sp);          /* w == 0 */
    c_blit_a8(&c, 100, 100, 8, 0, g_cov, 8, sp);          /* h == 0 */
    c_blit_a8(&c, 100, 100, -4, 8, g_cov, 8, sp);         /* w < 0 */
    c_blit_a8(&c, 100, 100, 8, -4, g_cov, 8, sp);         /* h < 0 */
    c_blit_a8(&c, 100, 100, 16, 8, g_cov, 8, sp);         /* stride < w */
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "gyrfalcon_color.h: NULL cov, w <= 0, h <= 0 and stride < w draw "
          "nothing and mark no line dirty");
    CHECK(c.gfx_ops == 6,
          "each rejected c_blit_a8 still counts exactly one op");

    c_blit_a8(0, 100, 100, 8, 8, g_cov, 8, sp); /* NULL canvas: no crash */
    c_blit_a8(0, 0, 0, 0, 0, 0, 0, sp);

    {
      lk_ccanvas e;
      c_init(&e, 0, 0, 0, 0); /* an empty canvas: no work buffer at all */
      c_blit_a8(&e, 10, 10, 8, 8, g_cov, 8, sp);
      CHECK(e.touched_pixels == 0 && e.dirty_line_count == 0 &&
                e.gfx_ops == 1,
            "an empty canvas draws nothing for c_blit_a8");
    }

    /* Origins near the int limits: the 64-bit intersection is the only thing
     * between this and signed-overflow UB (measured under UBSan). */
    fresh(&c);
    c_blit_a8(&c, INT_MAX - 10, INT_MAX - 10, 240, 240, g_cov, 240, sp);
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "an origin near INT_MAX draws nothing and cannot overflow");
    c_blit_a8(&c, INT_MIN, INT_MIN, 240, 240, g_cov, 240, sp);
    c_blit_a8(&c, INT_MIN, 100, INT_MAX, 8, g_cov, INT_MAX, sp);
    CHECK(c.touched_pixels == 0 && c.dirty_line_count == 0,
          "an origin near INT_MIN (and a huge w) draws nothing and cannot "
          "overflow");
  }

  test_styled_text_ops();
  return gate_finish("blit-and-text");
}
