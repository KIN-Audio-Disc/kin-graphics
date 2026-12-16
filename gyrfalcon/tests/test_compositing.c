/* test_compositing.c — gate `compositing-and-packings`.
 *
 * The colour refactor's whole reason to exist is the composite-then-quantise
 * split. Four claims carry it, and none of them is proven by a golden hash
 * (a hash pins whatever the code does; it cannot say "blending happened in the
 * working format"):
 *
 *  1. docs/GYRFALCON_MERGE.md §3 — "The engine blends in panel depth — 50 %
 *     red over black yields 123 that way, versus 170 when composited in RGB888
 *     and quantised once." docs/DISPLAY.md §8.1: "`c_composite` does integer
 *     source-over into the RGB888 `work` buffer and `c_quantize_frame` packs
 *     to RGB222 exactly once per frame. The in-depth blend ... is retired."
 *     gyrfalcon_color.h: "out = (s*sa + d*(255-sa) + 127)/255 per channel."
 *
 *  2. docs/DISPLAY.md §1 — "**Single-writer rule:** only the frame writer
 *     packs. Nothing else writes a packed panel buffer." gyrfalcon_color.h:
 *     "`work` is the only source of pixels; `fb` is one possible destination."
 *     A fast path that wrote `fb` directly would keep every golden's *content*
 *     green while breaking the rule, so the gate watches the bytes, not the
 *     hash.
 *
 *  3. gyrfalcon_color.h — "`c_clear` ... opaque fill, alpha ignored"; the paint
 *     vocabulary contract: "TEXEL belongs to `c_blit`" (every other verb draws
 *     nil), "unknown values render transparent black", "Out-of-range selectors
 *     mask to 2 bits", "GRADIENT interpolates lo->hi with t = (x*255)/239".
 *
 *  4. gyrfalcon_color.h — the wire `dither` field is frozen and inert for
 *     every packing: RGB222 and RGB565 share one blue-noise policy at (x, y),
 *     RGBA8888 copies, and neither flag value forks an algorithm.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gate.h"
#include "gyrfalcon_color.h"

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
/* The widest destination any packing needs: 240*240*4 = 230,400 B (RGBA8888). */
enum { TC_DST_BYTES = LK_COLOR_W * LK_COLOR_H * 4 };
static uint8_t g_dst[TC_DST_BYTES];
static uint8_t g_work2[TC_DST_BYTES];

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

/* Working pixel channel `ch` at (x, y). */
static int wpix(const lk_ccanvas *c, int x, int y, int ch) {
  return (int)c->work[((size_t)y * (size_t)c->stride + (size_t)x) * 3u +
                      (size_t)ch];
}

/* Count non-black working pixels (the ink set). */
static int painted(const lk_ccanvas *c) {
  int n = 0;
  for (int y = 0; y < c->h; y++) {
    for (int x = 0; x < c->w; x++) {
      const uint8_t *px =
          c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
      if (px[0] != 0u || px[1] != 0u || px[2] != 0u)
        n++;
    }
  }
  return n;
}

int main(void) {
  lk_ccanvas c;
  const lk_rgba white = rgba8(255, 255, 255, 255);

  /* ---- 1. composite in RGB888, quantise ONCE -------------------------- */
  {
    /* 50 % red over black: the working value is (128,0,0) — the panel-depth
     * blend produced 123, which is the defect class DISPLAY §1 exists to
     * remove. (128*3+127)/255 = 2 => RGB222 level 2 => 170 expanded. */
    fresh(&c);
    c_rect(&c, 120, 120, 1, 1, lk_cpaint_solid(rgba8(255, 0, 0, 128)));
    CHECK(wpix(&c, 120, 120, 0) == 128,
          "GYRFALCON_MERGE §3: 50% red over black composites to 128 in work");
    CHECK(wpix(&c, 120, 120, 0) != 123,
          "GYRFALCON_MERGE §3: the retired in-panel-depth blend value (123) is gone");
    c_quantize_frame(&c, 0);
    CHECK(g_fb[120 * 240 + 120] == 0x20,
          "GYRFALCON_MERGE §3: it quantises once to RGB222 level 2 (0x20)");
    CHECK(lk_rgba_from222(0x20, 255).r == 170,
          "GYRFALCON_MERGE §3: RGB222 level 2 displays as 170");
    CHECK(lk_color_quant_px(123, 0, 0, 0, 0, 0) == 0x10,
          "GYRFALCON_MERGE §3: the old 123 would have been level 1 (0x10)");
    /* White has the same shape in every channel. */
    fresh(&c);
    c_rect(&c, 120, 120, 1, 1, lk_cpaint_solid(rgba8(255, 255, 255, 128)));
    c_quantize_frame(&c, 0);
    /* Channel thresholds 150/73/198 at (120,120) give (2,1,2) = 0x26. */
    CHECK(wpix(&c, 120, 120, 0) == 128 && g_fb[120 * 240 + 120] == 0x26,
          "50% white over black composites to 128 and packs by tile to 0x26");

    /* An already-panel-exact fill must survive composite+quantise untouched:
     * this is what "exact levels snap" protects end to end. */
    fresh(&c);
    c_rect(&c, 100, 100, 40, 40,
           lk_cpaint_solid(lk_rgba_from222(0x1B, 255)));
    c_quantize_frame(&c, 1); /* dither on: an exact level must still snap */
    {
      int off = 0;
      for (int y = 100; y < 140; y++)
        for (int x = 100; x < 140; x++)
          if (g_fb[y * 240 + x] != 0x1B)
            off++;
      CHECK(off == 0,
            "DISPLAY §4: an exact RGB222 level is byte-identical under dither");
    }
  }

  /* ---- 2. source-over arithmetic: the documented formula, every alpha -- */
  {
    const lk_rgba src = rgba8(77, 201, 13, 0);
    const lk_rgba dst = rgba8(200, 40, 250, 255);
    int bad = 0, alpha0_touched = 0, alpha0_wrote = 0;
    for (int a = 0; a <= 255; a++) {
      lk_rgba s = src;
      int want[3];
      int ch;
      s.a = (uint8_t)a;
      fresh(&c);
      c_point(&c, 120, 120, dst);
      c_point(&c, 120, 120, s);
      for (ch = 0; ch < 3; ch++) {
        int sc = ch == 0 ? (int)src.r : (ch == 1 ? (int)src.g : (int)src.b);
        int dc = ch == 0 ? (int)dst.r : (ch == 1 ? (int)dst.g : (int)dst.b);
        want[ch] = (a == 0) ? dc : (sc * a + dc * (255 - a) + 127) / 255;
        if (wpix(&c, 120, 120, ch) != want[ch])
          bad++;
      }
      if (a == 0) {
        alpha0_touched = c.touched_pixels;
        alpha0_wrote = wpix(&c, 120, 120, 0) != (int)dst.r;
      }
    }
    CHECK(bad == 0,
          "gyrfalcon_color.h: source-over is (s*a + d*(255-a) + 127)/255 per channel");
    CHECK(alpha0_touched == 2 && alpha0_wrote == 0,
          "alpha 0 accepts the pixel (counts as touched) but writes nothing");
  }

  /* ---- 3. the single-writer rule -------------------------------------- */
  {
    const uint8_t sentinel = 0xA5;
    static const uint8_t bits[2] = {0xFFu, 0xFFu};
    static const lk_rgba pal[2] = {{255, 255, 255, 255}, {0, 0, 0, 255}};
    int untouched = 0, agree = 0;
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = 0;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = sentinel;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    /* Every verb, over the whole canvas, at alpha 255 and alpha 128. */
    c_clear(&c, rgba8(9, 9, 40, 255));
    c_rect(&c, -10, -10, 260, 260, lk_cpaint_gradient(rgba8(0, 0, 0, 255),
                                                      rgba8(255, 128, 64, 255), 1));
    c_rect_outline(&c, 20, 20, 200, 200, 4, lk_cpaint_solid(white));
    c_disc(&c, 120, 120, 70, lk_cpaint_solid(rgba8(255, 255, 255, 128)));
    c_line(&c, 0, 120, 239, 120, lk_cpaint_solid(white));
    c_ring(&c, 120, 120, 100, 3, lk_cpaint_solid(white));
    c_arc(&c, 120, 120, 90, 2, 0, LK_TURN / 2, lk_cpaint_solid(white));
    c_point(&c, 120, 120, rgba8(255, 255, 255, 64));
    c_text(&c, 20, 20, LK_FONT_6X8, "single writer", white, white, 1);
    c_blit(&c, 100, 100, 2, 1, bits, lk_cpaint_texel(pal, 1, 0, 0));
    c_cd_disc(&c, 120, 120, 60, 20000, 9000, 160, 0x1F, 7);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      if (g_fb[i] == sentinel)
        untouched++;
    CHECK(untouched == LK_COLOR_FB_BYTES,
          "DISPLAY §1 single-writer rule: no draw verb writes the packed frame");
    /* The frame writer is a pure function of `work`: pack into a second buffer
     * through c_quantize_to and compare with what c_quantize_frame produced. */
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work2[i] = g_work[i];
    {
      lk_ccanvas c2;
      c_init(&c2, g_work2, 0, LK_COLOR_W, LK_COLOR_H);
      c_quantize_frame(&c, 1);
      c_quantize_to(&c2, LK_PACK_RGB222, g_dst, LK_COLOR_STRIDE, 1);
      agree = 1;
      for (int i = 0; i < LK_COLOR_FB_BYTES; i++) {
        if (g_dst[i] != g_fb[i]) {
          agree = 0;
          break;
        }
      }
      CHECK(agree,
            "gyrfalcon_color.h: `work` is the only source of pixels (`fb` is one "
            "destination)");
    }
    /* c_get reads `work`, never the packed frame. */
    fresh(&c);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0x55;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    {
      lk_rgba got = c_get(&c, 120, 120);
      CHECK(got.r == 0 && got.g == 0 && got.b == 0 && got.a == 255,
            "c_get reads the working buffer, never `fb`");
    }
  }

  /* ---- 4. c_clear: opaque fill, alpha ignored, overwrite not blend ---- */
  {
    fresh(&c);
    c_clear(&c, rgba8(10, 20, 30, 0)); /* alpha 0 must still clear */
    CHECK(wpix(&c, 120, 120, 0) == 10 && wpix(&c, 120, 120, 1) == 20 &&
              wpix(&c, 120, 120, 2) == 30,
          "gyrfalcon_color.h: c_clear is an opaque fill — alpha is ignored");
    CHECK(c.touched_pixels == 45223, "c_clear accepts the aperture");
    fresh(&c);
    c_rect(&c, 100, 100, 40, 40, lk_cpaint_solid(white));
    c_clear(&c, rgba8(0, 0, 0, 128)); /* would grey the white if it blended */
    CHECK(wpix(&c, 110, 110, 0) == 0,
          "c_clear overwrites (a half-alpha clear does not blend over the pixel)");
  }

  /* ---- 5. the paint vocabulary: TEXEL is c_blit only ------------------ */
  {
    static const lk_rgba pal[4] = {{255, 0, 0, 255},
                                   {0, 255, 0, 255},
                                   {0, 0, 255, 255},
                                   {255, 255, 255, 255}};
    lk_cpaint texel = lk_cpaint_texel(pal, 2, 0, 0);
    fresh(&c);
    c_rect(&c, 100, 100, 20, 20, texel);
    c_rect_outline(&c, 100, 100, 20, 20, 2, texel);
    c_disc(&c, 120, 120, 20, texel);
    c_line(&c, 100, 100, 140, 140, texel);
    c_ring(&c, 120, 120, 20, 2, texel);
    c_arc(&c, 120, 120, 20, 2, 0, LK_TURN / 2, texel);
    CHECK(c.gfx_ops == 6, "six paint-sampling verbs each count one op");
    CHECK(c.touched_pixels == 0 && painted(&c) == 0,
          "gyrfalcon_color.h: TEXEL belongs to c_blit — every other verb draws nil");

    /* Unknown paint kind: transparent black, but the pixels are still visited
     * (the documented PATTERN "off" behaviour is the same shape). */
    fresh(&c);
    {
      lk_cpaint odd = lk_cpaint_solid(white);
      odd.kind = 99;
      c_rect(&c, 100, 100, 10, 10, odd);
      CHECK(c.touched_pixels == 100,
            "a draw visits every gated pixel even for an unknown paint kind");
      CHECK(painted(&c) == 0,
            "gyrfalcon_color.h: unknown paint kinds render transparent black");
    }

    /* Pattern selector is masked to 2 bits, never rejected. */
    {
      lk_cpaint p7 = lk_cpaint_pattern(white, 7);
      lk_cpaint p3 = lk_cpaint_pattern(white, LK_CPAT_MAX);
      int same = 1;
      CHECK(p7.pattern == LK_CPAT_MAX,
            "gyrfalcon_color.h: an out-of-range pattern selector masks to 2 bits");
      for (int y = 60; y < 70; y++)
        for (int x = 60; x < 70; x++) {
          lk_rgba a = c_paint_at(p7, x, y), b = c_paint_at(p3, x, y);
          if (a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a)
            same = 0;
        }
      CHECK(same, "pattern selector 7 resolves exactly as selector 3");
    }
  }

  /* ---- 6. GRADIENT: the documented interpolation, every position ------ */
  {
    struct {
      lk_rgba lo, hi;
    } stops[3];
    int bad = 0, endpoint_bad = 0, clamp_bad = 0;
    stops[0].lo = rgba8(0, 0, 0, 255);
    stops[0].hi = rgba8(255, 128, 64, 255);
    stops[1].lo = rgba8(200, 10, 90, 255);
    stops[1].hi = rgba8(5, 240, 30, 255);
    stops[2].lo = rgba8(1, 2, 3, 255);
    stops[2].hi = rgba8(4, 5, 6, 255);
    for (int s = 0; s < 3; s++) {
      lk_cpaint gx = lk_cpaint_gradient(stops[s].lo, stops[s].hi, 0);
      lk_cpaint gy = lk_cpaint_gradient(stops[s].lo, stops[s].hi, 1);
      for (int pos = 0; pos <= 239; pos++) {
        long t = ((long)pos * 255L) / 239L;
        int want[3];
        lk_rgba gotx = c_paint_at(gx, pos, 100);
        lk_rgba goty = c_paint_at(gy, 100, pos);
        int ch;
        for (ch = 0; ch < 3; ch++) {
          int lo = ch == 0 ? (int)stops[s].lo.r
                           : (ch == 1 ? (int)stops[s].lo.g : (int)stops[s].lo.b);
          int hi = ch == 0 ? (int)stops[s].hi.r
                           : (ch == 1 ? (int)stops[s].hi.g : (int)stops[s].hi.b);
          want[ch] = (int)((long)lo + (((long)hi - (long)lo) * t) / 255L);
        }
        if ((int)gotx.r != want[0] || (int)gotx.g != want[1] ||
            (int)gotx.b != want[2])
          bad++;
        if ((int)goty.r != want[0] || (int)goty.g != want[1] ||
            (int)goty.b != want[2])
          bad++;
      }
      if ((int)c_paint_at(gx, 239, 0).r != (int)stops[s].hi.r ||
          (int)c_paint_at(gx, 0, 0).r != (int)stops[s].lo.r ||
          (int)c_paint_at(gy, 0, 239).r != (int)stops[s].hi.r)
        endpoint_bad++;
      if ((int)c_paint_at(gx, -7, 0).r != (int)c_paint_at(gx, 0, 0).r ||
          (int)c_paint_at(gx, 240, 0).r != (int)c_paint_at(gx, 239, 0).r ||
          (int)c_paint_at(gy, 0, -1).g != (int)c_paint_at(gy, 0, 0).g)
        clamp_bad++;
    }
    CHECK(bad == 0,
          "gyrfalcon_color.h: GRADIENT is lo + (hi-lo)*((pos*255)/239)/255");
    CHECK(endpoint_bad == 0,
          "a gradient reaches both stops exactly at pos 0 and 239");
    CHECK(clamp_bad == 0,
          "a gradient position outside 0..239 clamps to the span ends");
  }

  /* ---- 7. the wire dither flag is inert for every packing ------------- */
  {
    lk_ccanvas c2;
    int same565 = 1, same888 = 1, same222 = 1;
    /* A work buffer full of in-between values: the case dither would move. */
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = (uint8_t)((i * 37 + 11) & 0xFF);
    c_init(&c2, g_work, 0, LK_COLOR_W, LK_COLOR_H);
    c_quantize_to(&c2, LK_PACK_RGB565, g_dst, (size_t)LK_COLOR_STRIDE * 2u, 0);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_work2[i] = g_dst[i];
    c_quantize_to(&c2, LK_PACK_RGB565, g_dst, (size_t)LK_COLOR_STRIDE * 2u, 1);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      if (g_dst[i] != g_work2[i])
        same565 = 0;
    c_quantize_to(&c2, LK_PACK_RGBA8888, g_dst, (size_t)LK_COLOR_STRIDE * 4u, 0);
    for (int i = 0; i < TC_DST_BYTES; i++)
      g_work2[i] = g_dst[i];
    c_quantize_to(&c2, LK_PACK_RGBA8888, g_dst, (size_t)LK_COLOR_STRIDE * 4u, 1);
    for (int i = 0; i < TC_DST_BYTES; i++)
      if (g_dst[i] != g_work2[i])
        same888 = 0;
    c_quantize_to(&c2, LK_PACK_RGB222, g_dst, LK_COLOR_STRIDE, 0);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_work2[i] = g_dst[i];
    c_quantize_to(&c2, LK_PACK_RGB222, g_dst, LK_COLOR_STRIDE, 1);
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      if (g_dst[i] != g_work2[i])
        same222 = 0;
    CHECK(same565, "the wire flag is inert for RGB565");
    CHECK(same888, "the wire flag is inert for RGBA8888");
    CHECK(same222, "the wire flag is inert for RGB222 as well");
    /* Non-vacuous control: the mode is inert, but the tile is not. 42 at
     * (2,0) sees 0xff and rounds up; at (0,0) it sees 0x00 and rounds down. */
    CHECK(lk_color_quant_px(42, 0, 0, 2, 0, 0) ==
              0x10u &&
              lk_color_quant_px(42, 0, 0, 2, 0, 1) ==
                  0x10u &&
              lk_color_quant_px(42, 0, 0, 0, 0, 0) == 0x00u,
          "RGB222 still moves in-between values across tile positions");
  }

  /* ---- 8. the compositing MODE (gyrfalcon_color.h "Compositing mode") - */
  {
    /* The wire enum is frozen at 0/1/2 and everything since is appended: a
     * renumbering would silently re-mean every encoded stream. */
    CHECK(LK_BLEND_SRC == 0 && LK_BLEND_SRC_OVER == 1 && LK_BLEND_SRC_IN == 2,
          "gyrfalcon_color.h: 0 SRC, 1 SRC_OVER, 2 SRC_IN keep their wire "
          "positions");
    CHECK(LK_BLEND_MAX == LK_BLEND_DESTINATION_OUT,
          "every mode this build composites is inside LK_BLEND_MAX");
    /* The two reserved wire values, and an unknown value, are not modes. The
     * predicate is the ONE authority the setter and the op executor share. */
    CHECK(!lk_blend_mode_supported(LK_BLEND_SRC) &&
              !lk_blend_mode_supported(LK_BLEND_SRC_IN) &&
              !lk_blend_mode_supported(-1) &&
              !lk_blend_mode_supported(LK_BLEND_MAX + 1),
          "SRC, SRC_IN and anything out of range are not supported modes");
    {
      /* 0..LK_BLEND_MAX is 17 wire values, of which exactly the two reserved
       * Porter-Duff ones are undrawable: 15 modes. Counted rather than
       * asserted one by one, so a mode added to the header without a blend
       * function fails HERE and not in a comment. */
      int unsupported = 0, supported = 0;
      for (int m = 0; m <= LK_BLEND_MAX; m++) {
        if (lk_blend_mode_supported(m))
          supported++;
        else if (m != LK_BLEND_SRC && m != LK_BLEND_SRC_IN)
          unsupported++;
      }
      CHECK(unsupported == 0,
            "every LK_BLEND_* between SRC and DESTINATION_OUT, other than the "
            "two reserved ones, is drawable");
      CHECK(supported == LK_BLEND_MAX - 1,
            "15 of the 17 wire values are modes (SRC and SRC_IN stay "
            "reserved)");
    }
  }

  /* 8a. per-mode pixel truth: an opaque 128 backdrop with an opaque 128
   * source. Every expected value below is the mode's OWN closed form from
   * "Compositing mode" evaluated at Cb = Cs = 128, not a value this build
   * produced — 128 is the pair where the modes disagree with each other most
   * visibly, and the constants are the claim. */
  {
    static const struct {
      int mode;
      const char *name;
      int want;
    } k_modes[] = {
        {LK_BLEND_SRC_OVER, "SRC_OVER", 128},
        {LK_BLEND_MULTIPLY, "MULTIPLY", 64},
        {LK_BLEND_SCREEN, "SCREEN", 192},
        {LK_BLEND_DARKEN, "DARKEN", 128},
        {LK_BLEND_LIGHTEN, "LIGHTEN", 128},
        {LK_BLEND_DIFFERENCE, "DIFFERENCE", 0},
        /* 127, not 128. The closed form is Cb + Cs - 2*Cb*Cs/255 rounded ONCE; at
         * 128/128 that is 256 - round(128.502) = 127. The old 128 came from
         * rounding the product first and then doubling it — the value this build
         * produced, which is what made this row not an independent expectation. */
        {LK_BLEND_EXCLUSION, "EXCLUSION", 127},
        {LK_BLEND_HARD_LIGHT, "HARD_LIGHT", 128},
        {LK_BLEND_OVERLAY, "OVERLAY", 128},
        {LK_BLEND_COLOR_DODGE, "COLOR_DODGE", 255},
        {LK_BLEND_COLOR_BURN, "COLOR_BURN", 2},
        {LK_BLEND_SOFT_LIGHT, "SOFT_LIGHT", 128},
        {LK_BLEND_LIGHTER, "LIGHTER", 255},
        {LK_BLEND_COPY, "COPY", 128},
        {LK_BLEND_DESTINATION_OUT, "DESTINATION_OUT", 0},
    };
    const int n = (int)(sizeof(k_modes) / sizeof(k_modes[0]));
    const lk_rgba mid = rgba8(128, 128, 128, 255);

    for (int i = 0; i < n; i++) {
      char msg[160];
      int ok = 1;
      fresh(&c);
      c_clear(&c, mid); /* a clear OVERWRITES: the backdrop, then the mode */
      c_blend_mode(&c, k_modes[i].mode);
      c_rect(&c, 110, 110, 20, 20, lk_cpaint_solid(mid)); /* span writer */
      c_point(&c, 105, 105, mid);                         /* per-pixel writer */
      for (int ch = 0; ch < 3; ch++) {
        if (wpix(&c, 120, 120, ch) != k_modes[i].want)
          ok = 0;
        if (wpix(&c, 105, 105, ch) != k_modes[i].want)
          ok = 0;
      }
      snprintf(msg, sizeof(msg),
               "gyrfalcon_color.h Compositing mode: %s of 128 over 128 yields "
               "%d, from both writers",
               k_modes[i].name, k_modes[i].want);
      CHECK(ok, msg);
    }
  }

  /* 8b. an asymmetric pair splits the modes that agree at 128/128 (HARD_LIGHT
   * branches on the SOURCE, OVERLAY on the BACKDROP), and pins two more. */
  {
    struct {
      int mode;
      const char *name;
      int cb, cs, want;
    } k_asym[] = {
        {LK_BLEND_MULTIPLY, "MULTIPLY", 128, 64, 32},
        {LK_BLEND_SCREEN, "SCREEN", 128, 64, 160},
        {LK_BLEND_HARD_LIGHT, "HARD_LIGHT", 128, 64, 64},
        {LK_BLEND_OVERLAY, "OVERLAY", 128, 64, 65},
        {LK_BLEND_SOFT_LIGHT, "SOFT_LIGHT", 128, 64, 96},
    };
    const int n = (int)(sizeof(k_asym) / sizeof(k_asym[0]));

    for (int i = 0; i < n; i++) {
      char msg[160];
      int ok = 1;
      lk_rgba back = rgba8(k_asym[i].cb, k_asym[i].cb, k_asym[i].cb, 255);
      lk_rgba src = rgba8(k_asym[i].cs, k_asym[i].cs, k_asym[i].cs, 255);
      fresh(&c);
      c_clear(&c, back);
      c_blend_mode(&c, k_asym[i].mode);
      c_rect(&c, 110, 110, 20, 20, lk_cpaint_solid(src));
      for (int ch = 0; ch < 3; ch++)
        if (wpix(&c, 120, 120, ch) != k_asym[i].want)
          ok = 0;
      snprintf(msg, sizeof(msg),
               "gyrfalcon_color.h Compositing mode: %s of %d over %d yields "
               "%d",
               k_asym[i].name, k_asym[i].cs, k_asym[i].cb, k_asym[i].want);
      CHECK(ok, msg);
    }
  }

  /* 8c. the identities each blend is defined by ------------------------- */
  {
    /* MULTIPLY: white is the identity, black is black. SCREEN is the mirror
     * image: black is the identity, white is white. */
    fresh(&c);
    c_clear(&c, rgba8(37, 200, 5, 255));
    c_blend_mode(&c, LK_BLEND_MULTIPLY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(white));
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(rgba8(0, 0, 0, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 37 && wpix(&c, 105, 105, 1) == 200 &&
              wpix(&c, 105, 105, 2) == 5,
          "MULTIPLY with white is the identity on every channel");
    CHECK(wpix(&c, 125, 105, 0) == 0 && wpix(&c, 125, 105, 1) == 0 &&
              wpix(&c, 125, 105, 2) == 0,
          "MULTIPLY with black is black");

    fresh(&c);
    c_clear(&c, rgba8(37, 200, 5, 255));
    c_blend_mode(&c, LK_BLEND_SCREEN);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(0, 0, 0, 255)));
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(white));
    CHECK(wpix(&c, 105, 105, 0) == 37 && wpix(&c, 105, 105, 1) == 200 &&
              wpix(&c, 105, 105, 2) == 5,
          "SCREEN with black is the identity on every channel");
    CHECK(wpix(&c, 125, 105, 0) == 255 && wpix(&c, 125, 105, 1) == 255 &&
              wpix(&c, 125, 105, 2) == 255,
          "SCREEN with white is white");

    /* DIFFERENCE: a value with itself is 0, the extremes are 255. */
    fresh(&c);
    c_clear(&c, rgba8(173, 0, 255, 255));
    c_blend_mode(&c, LK_BLEND_DIFFERENCE);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(173, 255, 0, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 0,
          "DIFFERENCE of a value with itself is 0");
    CHECK(wpix(&c, 105, 105, 1) == 255 && wpix(&c, 105, 105, 2) == 255,
          "DIFFERENCE of 0 and 255 is 255");

    /* The extremes of DODGE and BURN (the two branches each one has). */
    fresh(&c);
    c_clear(&c, rgba8(0, 200, 255, 255));
    c_blend_mode(&c, LK_BLEND_COLOR_DODGE);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(128, 255, 128, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 0,
          "COLOR_DODGE leaves a zero backdrop at 0 (0 is the fixed point)");
    CHECK(wpix(&c, 105, 105, 1) == 255,
          "COLOR_DODGE with a white source saturates to 255");
    fresh(&c);
    c_clear(&c, rgba8(255, 200, 128, 255));
    c_blend_mode(&c, LK_BLEND_COLOR_BURN);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(128, 0, 255, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 255,
          "COLOR_BURN leaves a full backdrop at 255 (255 is the fixed point)");
    CHECK(wpix(&c, 105, 105, 1) == 0,
          "COLOR_BURN with a black source burns to 0");

    /* SOFT_LIGHT: black darkens to Cb^2, white follows D(Cb) = sqrt(Cb). */
    fresh(&c);
    c_clear(&c, rgba8(128, 64, 128, 255));
    c_blend_mode(&c, LK_BLEND_SOFT_LIGHT);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(0, 255, 128, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 64,
          "SOFT_LIGHT with black on a 128 backdrop darkens to Cb*Cb (64)");
    /* sqrt(255*64) = 127.75, ROUNDED to 128. The upper branch rounds to nearest;
     * it used to floor, which made soft-light systematically one unit dark. */
    CHECK(wpix(&c, 105, 105, 1) == 128,
          "SOFT_LIGHT with white on a 64 backdrop rounds sqrt to 128");
    CHECK(wpix(&c, 105, 105, 2) == 128,
          "SOFT_LIGHT with a mid source leaves a mid backdrop at its value");

    /* LIGHTER is additive, clamped. */
    fresh(&c);
    c_clear(&c, rgba8(200, 10, 0, 255));
    c_blend_mode(&c, LK_BLEND_LIGHTER);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(128, 20, 0, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 255 && wpix(&c, 105, 105, 1) == 30,
          "LIGHTER adds source and backdrop and clamps at 255");
  }

  /* 8d. alpha lives in the compositing step, not in the blend ------------ */
  {
    /* Half-alpha MULTIPLY: Co = (as*B + (1-as)*Cb). B(200,100) = 78, so
     * (128*78 + 127*200 + 127)/255 = 139. */
    fresh(&c);
    c_clear(&c, rgba8(200, 200, 200, 255));
    c_blend_mode(&c, LK_BLEND_MULTIPLY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(100, 100, 100, 128)));
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(rgba8(100, 100, 100, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 139,
          "a half-alpha MULTIPLY is as*B + (1-as)*Cb, not a half of the blend");
    CHECK(wpix(&c, 125, 105, 0) == 78,
          "an opaque MULTIPLY is the blend function alone");

    /* Alpha 0 leaves the backdrop exactly, in a blend and in the erase. */
    fresh(&c);
    c_clear(&c, rgba8(128, 128, 128, 255));
    c_blend_mode(&c, LK_BLEND_MULTIPLY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(200, 200, 200, 0)));
    c_blend_mode(&c, LK_BLEND_DESTINATION_OUT);
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(rgba8(200, 200, 200, 0)));
    CHECK(wpix(&c, 105, 105, 0) == 128 && wpix(&c, 125, 105, 0) == 128,
          "alpha 0 with a blend, or with the erase, leaves the backdrop");
    CHECK(c.touched_pixels == 2 * 100 + 45223,
          "both alpha-0 draws still accepted every gated pixel (plus the "
          "clear's aperture)");
  }

  /* 8e. DESTINATION_OUT is the erase; COPY is the replace ----------------- */
  {
    int copy_red[3];
    /* The buffer has no alpha plane (c_get reports 255 in-box), so "erased"
     * is the RGB an erased pixel has: black. A half-alpha erase
     * scales the backdrop, which is the same formula at a smaller amount. */
    fresh(&c);
    c_clear(&c, rgba8(200, 40, 90, 255));
    c_blend_mode(&c, LK_BLEND_DESTINATION_OUT);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(white));
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(rgba8(255, 255, 255, 128)));
    CHECK(wpix(&c, 105, 105, 0) == 0 && wpix(&c, 105, 105, 1) == 0 &&
              wpix(&c, 105, 105, 2) == 0,
          "DESTINATION_OUT with an opaque source erases the backdrop to "
          "transparent (black in a buffer with no alpha plane)");
    CHECK(wpix(&c, 125, 105, 0) == 100 && wpix(&c, 125, 105, 1) == 20 &&
              wpix(&c, 125, 105, 2) == 45,
          "a half-alpha DESTINATION_OUT leaves half the backdrop");

    /* COPY replaces regardless of what was there: two different backdrops
     * and one source give one answer, the source. */
    fresh(&c);
    c_clear(&c, rgba8(255, 0, 0, 255));
    c_blend_mode(&c, LK_BLEND_COPY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(17, 200, 33, 255)));
    copy_red[0] = wpix(&c, 105, 105, 0);
    copy_red[1] = wpix(&c, 105, 105, 1);
    copy_red[2] = wpix(&c, 105, 105, 2);
    fresh(&c);
    c_clear(&c, rgba8(0, 0, 255, 255));
    c_blend_mode(&c, LK_BLEND_COPY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(17, 200, 33, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 17 && wpix(&c, 105, 105, 1) == 200 &&
              wpix(&c, 105, 105, 2) == 33,
          "COPY replaces whatever the backdrop was with the source");
    CHECK(copy_red[0] == 17 && copy_red[1] == 200 && copy_red[2] == 33,
          "COPY over a red backdrop lands on the same pixel as over a blue "
          "one: the backdrop takes no part");

    /* Two overlapping shapes through COPY: the overlap is the second shape's
     * source, not a blend of the two. */
    fresh(&c);
    c_rect(&c, 100, 100, 20, 20, lk_cpaint_solid(rgba8(255, 0, 0, 255)));
    c_blend_mode(&c, LK_BLEND_COPY);
    c_rect(&c, 110, 110, 20, 20, lk_cpaint_solid(rgba8(0, 0, 255, 255)));
    CHECK(wpix(&c, 115, 115, 0) == 0 && wpix(&c, 115, 115, 2) == 255,
          "two shapes overlapping through COPY leave the source in the "
          "overlap, not a mix");
    CHECK(wpix(&c, 105, 105, 0) == 255 && wpix(&c, 105, 105, 2) == 0,
          "the part of the first shape COPY did not visit keeps its colour");
  }

  /* 8f. the mode is canvas STATE: it survives draws and a refused set --- */
  {
    fresh(&c);
    CHECK(c.blend == LK_BLEND_SRC_OVER, "c_init starts the canvas at SRC_OVER");
    c_clear(&c, rgba8(128, 128, 128, 255));
    c_blend_mode(&c, LK_BLEND_MULTIPLY);
    c_rect(&c, 100, 100, 10, 10, lk_cpaint_solid(rgba8(128, 128, 128, 255)));
    /* A second draw, with no new set, still multiplies: this is state, not a
     * one-shot flag. */
    c_rect(&c, 120, 100, 10, 10, lk_cpaint_solid(rgba8(128, 128, 128, 255)));
    CHECK(wpix(&c, 105, 105, 0) == 64 && wpix(&c, 125, 105, 0) == 64,
          "gyrfalcon_color.h: the blend mode is canvas state and applies to "
          "every later draw");
    c_blend_mode(&c, LK_BLEND_SRC_OVER);
    c_rect(&c, 140, 100, 10, 10, lk_cpaint_solid(rgba8(128, 128, 128, 255)));
    CHECK(wpix(&c, 145, 105, 0) == 128,
          "setting SRC_OVER back returns the next draw to source-over");

    /* A REFUSED mode keeps the mode the canvas had — it is never coerced to
     * source-over, which is the whole point of refusing loudly. */
    c_blend_mode(&c, LK_BLEND_MULTIPLY);
    c_blend_mode(&c, 9999);
    c_blend_mode(&c, LK_BLEND_SRC);
    c_blend_mode(&c, LK_BLEND_SRC_IN);
    c_blend_mode(&c, -7);
    CHECK(c.blend == LK_BLEND_MULTIPLY,
          "an unknown or reserved mode is refused: the canvas keeps the mode "
          "it had, it does not fall back to source-over");
    c_rect(&c, 160, 100, 10, 10, lk_cpaint_solid(rgba8(128, 128, 128, 255)));
    CHECK(wpix(&c, 165, 105, 0) == 64,
          "after the refusals the next draw still MULTIPLIES (the refusal "
          "was not a silent source-over)");

    /* A state set is not a draw: it writes no pixel and does not count. */
    fresh(&c);
    c_blend_mode(&c, LK_BLEND_SCREEN);
    CHECK(c.gfx_ops == 0 && c.touched_pixels == 0,
          "c_blend_mode is canvas state: no pixel written, no op counted");
    /* c_clear overwrites, so it ignores the mode (it is a fill, not a layer). */
    c_clear(&c, rgba8(9, 8, 7, 255));
    CHECK(wpix(&c, 120, 120, 0) == 9 && wpix(&c, 120, 120, 1) == 8,
          "c_clear still overwrites with the mode set (a fill, not a blend)");
  }

  return gate_finish("compositing-and-packings");
}
