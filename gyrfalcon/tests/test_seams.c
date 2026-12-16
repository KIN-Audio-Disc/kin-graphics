/* test_seams.c — gate `shared-surface-seams`.
 *
 * `include/gyrfalcon.h` is the shared surface every colour TU and every
 * consumer links against: the BAM16 sine table, the sincos wrapper, the frame
 * hasher and the two `gfxi_*` seams. Each carries a numeric contract in its
 * header comment, and each is used by code whose output is pinned by a golden
 * — but a hash cannot tell "sin is scaled x2" from "sin is scaled x1.5 and the
 * goldens were regenerated". These are the contracts themselves:
 *
 *  1. gyrfalcon_color.h — "`lk_bam_sincos` ... 0 = +x/3 o'clock, +16384 =
 *     +y/6 o'clock on the y-down screen ... sampled from the committed
 *     256-entry sine table gfx_bam_sin_q15 (index (ang>>8)&0xFF, cos =
 *     sin(ang + 16384)), scaled x2 so table entry 32767 maps to 65534 ...
 *     NULL outputs are skipped."
 *  2. gyrfalcon.h — "sin(2*pi*i/256) * 32767, rounded; i = 64 is +1."
 *  3. gyrfalcon.h — "FNV-1a 64 over a packed framebuffer in memory order (D5):
 *     byte-order independent." Pinned against the published FNV-1a 64 vectors.
 *  4/5. gyrfalcon.h — the `gfxi_clip_test` (canvas box + pushed clip, index
 *     clamped to the deepest stored rect) and `gfxi_dirty_stats` (popcount,
 *     panel_bytes = lines * stride) seam contracts. test_color.c only reaches
 *     them through the canvas; nothing calls them as the public functions they
 *     are.
 *  6. gyrfalcon.h / gyrfalcon_color.h — "LK_COLOR_CLIP_MAX. Must equal
 *     GFX_CLIP_MAX: the shared gfxi_clip_test clamps its index against that
 *     bound" (a compile-time `_Static_assert` in ccanvas.c; this gate is the
 *     runtime twin, so the claim is visible from the test suite too).
 *  7. gyrfalcon_color.h — c_cd_disc's fixed-point contract: "Radii below 8 or
 *     above 128 no-op"; "gain is u8 with 128 = 1.0 (clamped 0..255)"; "seed is
 *     ... masked to 8 bits"; "maxOrder[1:0] (0 decodes as 1)"; "lod 2 => orders
 *     <= 1 + no groove"; "One draw call; touched pixels equal the plotted disc
 *     pixels." The CD face is the one region with TU-static state and the
 *     largest golden surface, and none of those clamps is gated.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gate.h"
#include "gyrfalcon_color.h"

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];

static void fresh(lk_ccanvas *c) {
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    g_work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    g_fb[i] = 0;
  c_init(c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

static uint64_t work_hash(void) {
  return gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES);
}

/* The documented lattice count of a radius-r disc (c_disc's rule). */
static int lattice_count(int r) {
  int n = 0;
  for (int dy = -r; dy <= r; dy++) {
    int rem = r * r - dy * dy;
    int dx = 0;
    while ((dx + 1) * (dx + 1) <= rem)
      dx++;
    n += 2 * dx + 1;
  }
  return n;
}

int main(void) {
  lk_ccanvas c;

  /* ---- 1. lk_bam_sincos: the numeric contract ------------------------- */
  {
    int32_t s, co;
    lk_bam_sincos(0, &s, &co);
    CHECK(s == 0 && co == 65534,
          "BAM 0 is +x (sin 0, cos 65534 = table 32767 scaled x2)");
    lk_bam_sincos(16384, &s, &co);
    CHECK(s == 65534 && co == 0,
          "BAM 16384 is +y on the y-down screen (sin 65534, cos 0)");
    lk_bam_sincos(32768, &s, &co);
    CHECK(s == 0 && co == -65534, "BAM 32768 is -x");
    lk_bam_sincos(49152, &s, &co);
    CHECK(s == -65534 && co == 0, "BAM 49152 is -y");

    /* Every table step: sin = 2*gfx_bam_sin_q15[idx], cos = sin(idx+64). */
    {
      int bad = 0;
      for (int idx = 0; idx < 256; idx++) {
        int32_t gs, gc;
        lk_bam_sincos(idx * 256, &gs, &gc);
        if (gs != (int32_t)gfx_bam_sin_q15[idx] * 2)
          bad++;
        if (gc != (int32_t)gfx_bam_sin_q15[(idx + 64) & 0xFF] * 2)
          bad++;
      }
      CHECK(bad == 0,
            "gyrfalcon_color.h: sin/cos are the committed table, index "
            "(ang>>8)&0xFF with cos = sin(idx+64), scaled x2");
    }

    /* NULL outputs are skipped, never dereferenced. */
    lk_bam_sincos(16384, 0, 0);
    lk_bam_sincos(16384, &s, 0);
    CHECK(s == 65534, "lk_bam_sincos writes sin alone when cos_q16 is NULL");
    lk_bam_sincos(16384, 0, &co);
    CHECK(co == 0, "lk_bam_sincos writes cos alone when sin_q16 is NULL");

    /* Angle normalisation: any representative of the same angle is equal. */
    {
      int bad = 0;
      for (int a = 0; a < LK_TURN; a += 1024) {
        int32_t s0, c0, s1, c1, s2, c2;
        lk_bam_sincos(a, &s0, &c0);
        lk_bam_sincos(a + LK_TURN, &s1, &c1);
        lk_bam_sincos(a - 3 * LK_TURN, &s2, &c2);
        if (s0 != s1 || c0 != c1 || s0 != s2 || c0 != c2)
          bad++;
      }
      CHECK(bad == 0,
            "lk_bam_sincos normalises any int angle into [0, LK_TURN)");
    }
  }

  /* ---- 2. the committed sine table's own invariants ------------------- */
  {
    int bad = 0, hi = 0, lo = 0;
    CHECK(gfx_bam_sin_q15[0] == 0, "gfx_bam_sin_q15[0] is 0");
    CHECK(gfx_bam_sin_q15[64] == 32767, "gyrfalcon.h: table index 64 is +1 (32767)");
    CHECK(gfx_bam_sin_q15[192] == -32767, "table index 192 is -1 (-32767)");
    for (int i = 0; i < 256; i++) {
      /* sin(x + pi) = -sin(x) and sin(pi - x) = sin(x), on the quarter-index. */
      if (gfx_bam_sin_q15[i] != -gfx_bam_sin_q15[(i + 128) & 0xFF])
        bad++;
      if (gfx_bam_sin_q15[i] != gfx_bam_sin_q15[(128 - i) & 0xFF])
        bad++;
      if (i < 64 && gfx_bam_sin_q15[i] > gfx_bam_sin_q15[i + 1])
        bad++;
      /* The table is int16_t, so "< 32768" would be a vacuous comparison and
       * gcc rejects it under -Werror=type-limits (clang does not, which is why
       * this only ever failed on the Linux CI). Assert the stronger, portable
       * claim instead: the table REACHES the Q1.15 rails exactly, so it is
       * scaled to +-32767 and nothing was silently clamped to a 16-bit limit. */
      if (gfx_bam_sin_q15[i] == 32767)
        hi++;
      if (gfx_bam_sin_q15[i] == -32767)
        lo++;
    }
    CHECK(bad == 0,
          "the BAM16 table is a rounded Q1.15 sine: antisymmetric, "
          "quarter-symmetric, monotone on the first quarter");
    CHECK(hi >= 1 && lo >= 1,
          "the table reaches the Q1.15 rails exactly (+-32767), so it is "
          "scaled rather than clamped");
  }

  /* ---- 3. gfx_hash_frame is FNV-1a 64 (published test vectors) -------- */
  {
    static const struct {
      const char *s;
      uint64_t want;
    } vectors[4] = {
        {"", 0xcbf29ce484222325ULL},        /* the FNV offset basis */
        {"a", 0xaf63dc4c8601ec8cULL},
        {"foobar", 0x85944171f73967e8ULL},
        {"hello", 0xa430d84680aabd0bULL},
    };
    for (int i = 0; i < 4; i++) {
      size_t n = 0;
      while (vectors[i].s[n] != '\0')
        n++;
      CHECK(gfx_hash_frame((const uint8_t *)vectors[i].s, n) == vectors[i].want,
            "gyrfalcon.h: gfx_hash_frame is FNV-1a 64 over the bytes in memory "
            "order (published vector)");
    }
    /* Length 0 must not read through the pointer. */
    CHECK(gfx_hash_frame(0, 0) == 0xcbf29ce484222325ULL,
          "hashing zero bytes is the FNV offset basis (NULL, 0 is legal)");
  }

  /* ---- 4. gfxi_clip_test: box + clip, clamped past capacity ----------- */
  {
    lk_rect clip[GFX_CLIP_MAX];
    for (int i = 0; i < GFX_CLIP_MAX; i++) {
      clip[i].x = 100 + i;
      clip[i].y = 100 + i;
      clip[i].w = 50;
      clip[i].h = 50;
    }
    CHECK(gfxi_clip_test(0, 0, 240, 240, clip, 0) == 1,
          "gfxi_clip_test accepts an in-box pixel at depth 0");
    CHECK(gfxi_clip_test(-1, 0, 240, 240, clip, 0) == 0 &&
              gfxi_clip_test(0, -1, 240, 240, clip, 0) == 0 &&
              gfxi_clip_test(240, 0, 240, 240, clip, 0) == 0 &&
              gfxi_clip_test(0, 240, 240, 240, clip, 0) == 0,
          "gfxi_clip_test rejects all four canvas-box edges");
    CHECK(gfxi_clip_test(0, 0, 240, 240, clip, 1) == 0,
          "gfxi_clip_test honours the innermost stored clip rect");
    CHECK(gfxi_clip_test(156, 156, 240, 240, clip, 8) == 1 &&
              gfxi_clip_test(157, 149, 240, 240, clip, 8) == 0,
          "gfxi_clip_test clamps to the deepest stored rect (index 7)");
    CHECK(gfxi_clip_test(101, 101, 240, 240, clip, 9) == 0,
          "gyrfalcon.h: a clip_depth past GFX_CLIP_MAX still reads only index "
          "GFX_CLIP_MAX-1 (never out of bounds)");
    CHECK(gfxi_clip_test(107, 107, 240, 240, clip, 9) == 1,
          "an over-deep clip keeps the stored rect, not a looser one");
  }

  /* ---- 5. gfxi_dirty_stats: popcount and the panel cost -------------- */
  {
    uint32_t dirty[LK_COLOR_DIRTY_WORDS];
    gfx_stats s;
    for (int i = 0; i < LK_COLOR_DIRTY_WORDS; i++)
      dirty[i] = 0;
    s = gfxi_dirty_stats(dirty, LK_COLOR_DIRTY_WORDS, LK_COLOR_STRIDE, 3, 7);
    CHECK(s.dirty_lines == 0 && s.panel_bytes == 0 && s.gfx_ops == 3 &&
              s.touched_pixels == 7,
          "gfxi_dirty_stats passes gfx_ops/touched_pixels through unchanged");
    dirty[0] = (1u << 0) | (1u << 31); /* gate lines 0 and 31 */
    dirty[7] = (1u << 0);              /* gate line 224 */
    s = gfxi_dirty_stats(dirty, LK_COLOR_DIRTY_WORDS, LK_COLOR_STRIDE, 0, 0);
    CHECK(s.dirty_lines == 3, "gfxi_dirty_stats counts every set bit (incl. 31)");
    CHECK(s.panel_bytes == 3 * LK_COLOR_STRIDE,
          "DISPLAY §3: panel_bytes == dirty_lines * stride (240 B per line)");
  }

  /* ---- 6. the clip-stack capacities must agree at runtime too -------- */
  CHECK(LK_COLOR_CLIP_MAX == GFX_CLIP_MAX,
        "gyrfalcon_color.h: LK_COLOR_CLIP_MAX must equal GFX_CLIP_MAX");

  /* DISPLAY.md §7's memory table and §2's aperture geometry, as constants. */
  CHECK(LK_COLOR_STRIDE == 240 && LK_COLOR_WORK_BYTES == 172800,
        "DISPLAY §7: the working buffer is 240x240x3 = 172,800 B");
  CHECK(LK_COLOR_FB_BYTES == 57600,
        "DISPLAY §7: one packed RGB222 frame is 57,600 B");
  CHECK(LK_COLOR_CX == 120 && LK_COLOR_CY == 120 && LK_COLOR_R == 120 &&
            LK_COLOR_R2 == 14400,
        "DISPLAY §2: the aperture is centre (120,120), radius 120, r² = 14,400");

  /* ---- 7. c_cd_disc's documented clamp/decode contract -------------- */
  {
    uint64_t ref;

    /* Radius gate: below 8 and above 128 draw nothing; 8 and 128 draw. */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 7, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == 0, "c_cd_disc: a radius below 8 no-ops");
    c_cd_disc(&c, 120, 120, -5, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == 0, "c_cd_disc: a negative radius no-ops");
    c_cd_disc(&c, 120, 120, 129, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == 0, "c_cd_disc: a radius above 128 no-ops");
    CHECK(c.gfx_ops == 3, "a no-op c_cd_disc still counts one op each");
    fresh(&c);
    c_cd_disc(&c, 120, 120, 8, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == lattice_count(8),
          "c_cd_disc at the minimum radius plots exactly the lattice");
    fresh(&c);
    c_cd_disc(&c, 120, 120, 128, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == 45223,
          "c_cd_disc at the maximum radius is clipped by the round aperture");

    /* touched == plotted disc pixels, for the middle radii too. */
    for (int r = 8; r <= 108; r += 50) {
      fresh(&c);
      c_cd_disc(&c, 120, 120, r, 20000, 9000, 160, 0x1F, 7);
      CHECK(c.touched_pixels == lattice_count(r),
            "gyrfalcon_color.h: c_cd_disc touches exactly the plotted disc");
    }

    /* gain is clamped to 0..255. */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 0, 0x1F, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, -5, 0x1F, 7);
    CHECK(work_hash() == ref, "c_cd_disc clamps gain below 0 to 0");
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 255, 0x1F, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 300, 0x1F, 7);
    CHECK(work_hash() == ref, "c_cd_disc clamps gain above 255 to 255");

    /* seed is masked to 8 bits. */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x1F, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x1F, 0x107);
    CHECK(work_hash() == ref, "c_cd_disc masks seed to 8 bits");

    /* maxOrder 0 decodes as 1. */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x00, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x01, 7);
    CHECK(ref == work_hash(), "c_cd_disc: maxOrder 0 decodes as 1");
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x03, 7);
    CHECK(work_hash() != ref, "c_cd_disc: maxOrder 3 is not maxOrder 1");

    /* LOD 2 keeps one order and drops the groove: equal to flags 0x41. */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x43, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x41, 7);
    CHECK(ref == work_hash(),
          "c_cd_disc: lod 2 caps orders at 1 and drops the groove (bit 4)");

    /* The frame is a pure function of the parameters (D5). */
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x1F, 7);
    ref = work_hash();
    fresh(&c);
    c_cd_disc(&c, 120, 120, 40, 20000, 9000, 160, 0x1F, 7);
    CHECK(work_hash() == ref, "c_cd_disc is a pure function of its arguments");
  }

  return gate_finish("shared-surface-seams");
}
