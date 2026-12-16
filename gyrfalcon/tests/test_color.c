/* test_color.c — colour golden-frame runner + self-checks (KIN_SPEC O14).
 *
 * Prints one `CSCENE <name> frame=<hex16> dirty_lines=<n> gfx_ops=<n>
 * touched_pixels=<n>` line per colour scene (raw RGB222 FNV-1a over the
 * 57600-byte fb), and asserts the invariants that do NOT depend on the
 * committed hashes — plus the committed hashes themselves (GOLDEN_*), so
 * ctest has teeth even without the JSON gate. Exit non-zero on failure.
 *
 * Gates carried here:
 *   1. quantise/aperture/composite unit pins,
 *   2. per-scene invariants (ops counts, spot pixels, cost fields),
 *   3. the committed RGB222 goldens (byte-identity),
 *   4. the CD parity negative control (c_cd_perturb_set must move the hash),
 *   5. the clip stack: nested intersection + balanced pushes past capacity,
 *   6. c_init never writes the caller's buffers,
 *   7. two-buffer determinism (every scene renders twice, byte-identical),
 *   8. the added verbs (line, rect outline, ring, arc, point/get, pattern
 *      paint): geometry with teeth — endpoints, contiguous spans, untouched
 *      interiors, inward thickness, greedy clip, gap-freeness, alpha
 *      round-trip — not just a hash,
 *   9. the packer seam: RGB222 parity between c_quantize_to and
 *      c_quantize_frame for every scene (the refactor is output-neutral),
 *      committed RGB565 / RGBA8888 goldens with spot checks,
 *      aperture-outside zeroing in every packing's own width, and a
 *      framebuffer-less canvas (fb == NULL) that renders and packs.
 *  10. the output-side palette LUT (c_quantize_frame_lut): identity
 *      equivalence with c_quantize_frame for EVERY committed scene (the
 *      stage cannot silently alter the renderer), exhaustive 64-code
 *      coverage, the table's own masking, a remap that provably bites, the
 *      RESERVED field in bits 7..6 surviving the pack, and the
 *      NULL/degenerate contracts.
 */
#include <stdio.h>

#include "gyrfalcon_color.h"
#include "gyrfalcon_internal.h"
#include "scenes_color.h"
#include "../tools/blue_noise/out/blue_noise_32x32.h"

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
static uint8_t g_work2[LK_COLOR_WORK_BYTES];
static uint8_t g_fb2[LK_COLOR_FB_BYTES];
static int g_failures = 0;

/* Committed raw-RGB222 FNV-1a goldens (57600-byte fb, memory order).
 * Regenerate only by re-running this binary and eyeballing the diff. */
#define GOLDEN_CHART64 0x6592116b4eb40ee5ULL
#define GOLDEN_PAL_BLIT 0x4258083b7ae9c725ULL
#define GOLDEN_TEXT_COLOR 0xd8e9fc086aaa8cbeULL
#define GOLDEN_GRADIENTS 0x9c18ef5a11caf4adULL
#define GOLDEN_HOME 0x273bce73acef0036ULL
#define GOLDEN_CD_DISC 0x89c403ff3adaa3ecULL
/* Added with the ported mono verbs (appended after the six originals). */
#define GOLDEN_LINES 0x6f752b2dbdf0f581ULL
#define GOLDEN_OUTLINE 0x5d51b7d2bc5a0693ULL
#define GOLDEN_RINGS 0x8c60fcea33d7ed77ULL /* blue-noise coverage */
#define GOLDEN_POINTS 0xb84739ad99eea760ULL
#define GOLDEN_PATTERN 0x3a6345c1935b161aULL

/* Packer goldens (added with the packer seam). Same scene, same `work` buffer
 * as the RGB222 goldens above; only the destination packing differs.
 *   RGB565   `chart64`: 240*240*2 = 115,200 B in memory order.
 *   RGBA8888 `home`:    240*240*4 = 230,400 B in memory order.
 * Regenerate only by re-running this binary and eyeballing the diff. */
#define GOLDEN_RGB565_CHART64 0x62ab44bb768e8bcfULL
#define GOLDEN_RGBA8888_HOME 0xee2390ae46e0da08ULL

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("CHECK FAILED: %s\n", (msg));                                     \
      g_failures++;                                                            \
    }                                                                          \
  } while (0)

static void report(int idx, gfx_stats *s) {
  uint64_t h = gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES);
  printf("CSCENE %s frame=0x%016llx dirty_lines=%d gfx_ops=%d "
         "touched_pixels=%d\n",
         scene_color_names[idx], (unsigned long long)h, s->dirty_lines,
         s->gfx_ops, s->touched_pixels);
  CHECK(s->panel_bytes == s->dirty_lines * LK_COLOR_STRIDE,
        "panel_bytes == dirty_lines*stride");
  CHECK(s->dirty_lines >= 0 && s->dirty_lines <= LK_COLOR_H,
        "dirty_lines within [0,240]");
  CHECK(s->touched_pixels >= 0, "touched_pixels non-negative");
}

/* ---- 3f helpers: a zeroed canvas and two working-buffer readouts ------- */

static void tc_reset(lk_ccanvas *c) {
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    g_work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    g_fb[i] = 0;
  c_init(c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

/* Red channel of a working pixel (0 when nothing drew there). */
static int tc_red(const lk_ccanvas *c, int x, int y) {
  return (int)c->work[((size_t)y * (size_t)c->stride + (size_t)x) * 3u];
}

/* Analytic accepted-pixel count for an axis-aligned box on this canvas: the
 * round-aperture predicate itself, so a fill that under-draws cannot pass by
 * agreeing with its own implementation. */
static int tc_box_count(int x, int y, int w, int h) {
  int n = 0;
  for (int yy = y; yy < y + h; yy++) {
    for (int xx = x; xx < x + w; xx++)
      n += lk_color_visible(xx, yy);
  }
  return n;
}

/* Exact integer lattice count of a radius-r disc (c_disc's documented rule). */
static int tc_disc_count(int r) {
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

/* Bitmap popcount of the dirty-line record (the cost-model authority). */
static int tc_dirty_popcount(const lk_ccanvas *c) {
  int n = 0;
  for (int i = 0; i < LK_COLOR_DIRTY_WORDS; i++) {
    uint32_t v = c->dirty_lines[i];
    while (v != 0u) {
      n += (int)(v & 1u);
      v >>= 1;
    }
  }
  return n;
}

/* Count working pixels that are no longer all-zero. */
static int tc_painted(const lk_ccanvas *c) {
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

/* Is the painted set ONE 8-connected blob? A 1-pixel gap anywhere on a ring
 * splits it into two blobs, so this is the decisive gap test: flood 8-adjacency
 * over painted pixels only, starting from (sx, sy), and count. */
static int tc_painted_connected(const lk_ccanvas *c, int sx, int sy) {
  static uint8_t seen[LK_COLOR_W * LK_COLOR_H];
  static int queue[LK_COLOR_W * LK_COLOR_H];
  int head = 0, tail = 0, reached = 0;
  const int total = tc_painted(c);
  for (int i = 0; i < LK_COLOR_W * LK_COLOR_H; i++)
    seen[i] = 0;
  queue[tail++] = sy * LK_COLOR_W + sx;
  seen[sy * LK_COLOR_W + sx] = 1;
  while (head < tail) {
    int p = queue[head++];
    int px = p % LK_COLOR_W, py = p / LK_COLOR_W;
    reached++;
    for (int dy = -1; dy <= 1; dy++) {
      for (int dx = -1; dx <= 1; dx++) {
        int xx = px + dx, yy = py + dy, q;
        if (xx < 0 || yy < 0 || xx >= LK_COLOR_W || yy >= LK_COLOR_H)
          continue;
        q = yy * LK_COLOR_W + xx;
        if (seen[q] || tc_red(c, xx, yy) == 0)
          continue;
        seen[q] = 1;
        queue[tail++] = q;
      }
    }
  }
  return reached == total;
}

/* The solid core of the stroke band is the pixel-centre annulus
 * [r-t+1, r-1]: at least one pixel in from both edges, so subpixel coverage
 * there is 255 and a pixel is inked iff its blue-noise threshold is < 255.
 * These two diagnostics separate a hole in that core from the old one-pixel
 * black notch (a core hole whose four orthogonal neighbours are all inked). */
static int tc_ring_core_holes(const lk_ccanvas *c, int cx, int cy, int r,
                              int t, int *core) {
  int lo = r - t + 1, hi = r - 1;
  int holes = 0;
  if (core != 0)
    *core = 0;
  if (lo > hi)
    return 0;
  for (int dy = -hi; dy <= hi; dy++) {
    for (int dx = -hi; dx <= hi; dx++) {
      int64_t d2 = (int64_t)dx * dx + (int64_t)dy * dy;
      int x, y;
      if (d2 < (int64_t)lo * lo || d2 > (int64_t)hi * hi)
        continue;
      x = cx + dx;
      y = cy + dy;
      if (x < 0 || y < 0 || x >= LK_COLOR_W || y >= LK_COLOR_H)
        continue;
      if (core != 0)
        (*core)++;
      if (tc_red(c, x, y) == 0)
        holes++;
    }
  }
  return holes;
}

static int tc_ring_core_notches(const lk_ccanvas *c, int cx, int cy, int r,
                                int t) {
  int lo = r - t + 1, hi = r - 1;
  int notches = 0;
  if (lo > hi)
    return 0;
  for (int dy = -hi; dy <= hi; dy++) {
    for (int dx = -hi; dx <= hi; dx++) {
      int64_t d2 = (int64_t)dx * dx + (int64_t)dy * dy;
      int x, y, full = 1;
      if (d2 < (int64_t)lo * lo || d2 > (int64_t)hi * hi)
        continue;
      x = cx + dx;
      y = cy + dy;
      if (x < 1 || y < 1 || x >= LK_COLOR_W - 1 || y >= LK_COLOR_H - 1)
        continue;
      if (tc_red(c, x, y) != 0)
        continue;
      /* The shipped symptom is a pixel with all four ORTHOGONAL neighbours
       * inked (and usually 7 of 8); requiring all eight would miss it. */
      if (tc_red(c, x - 1, y) == 0 || tc_red(c, x + 1, y) == 0 ||
          tc_red(c, x, y - 1) == 0 || tc_red(c, x, y + 1) == 0)
        full = 0;
      if (full)
        notches++;
    }
  }
  return notches;
}

/* The blue-noise predicate at a destination pixel (channel 0), read from the
 * generated header. A full-coverage core pixel is rejected iff this is 255. */
static int tc_tile255(int x, int y) {
  return g_gyrfalcon_blue_noise_32x32[
             (((unsigned)y & 31u) * 32u) + ((unsigned)x & 31u)] == 255u;
}

/* How many core pixels the tile itself rejects, and how many of those are
 * one-pixel notches. Keeps the old structural checks with teeth: a hole away
 * from a 255 threshold, or an unexpected notch, is still a failure. */
static int tc_ring_core_tile_holes(int cx, int cy, int r, int t) {
  int lo = r - t + 1, hi = r - 1, n = 0;
  for (int dy = -hi; dy <= hi; dy++) {
    for (int dx = -hi; dx <= hi; dx++) {
      int64_t d2 = (int64_t)dx * dx + (int64_t)dy * dy;
      if (d2 < (int64_t)lo * lo || d2 > (int64_t)hi * hi)
        continue;
      if (tc_tile255(cx + dx, cy + dy))
        n++;
    }
  }
  return n;
}

static int tc_ring_core_tile_notches(const lk_ccanvas *c, int cx, int cy,
                                     int r, int t) {
  int lo = r - t + 1, hi = r - 1, n = 0;
  for (int dy = -hi; dy <= hi; dy++) {
    for (int dx = -hi; dx <= hi; dx++) {
      int64_t d2 = (int64_t)dx * dx + (int64_t)dy * dy;
      int x, y, full = 1;
      if (d2 < (int64_t)lo * lo || d2 > (int64_t)hi * hi)
        continue;
      x = cx + dx;
      y = cy + dy;
      if (x < 1 || y < 1 || x >= LK_COLOR_W - 1 || y >= LK_COLOR_H - 1)
        continue;
      if (!tc_tile255(x, y))
        continue;
      if (tc_red(c, x - 1, y) == 0 || tc_red(c, x + 1, y) == 0 ||
          tc_red(c, x, y - 1) == 0 || tc_red(c, x, y + 1) == 0)
        full = 0;
      if (full)
        n++;
    }
  }
  return n;
}

/* Within the full-coverage band, an unpainted pixel must be a tile-255
 * position; anything else is a coverage or writer defect. */
static int tc_band_holes_off_tile(const lk_ccanvas *c, int cx, int cy,
                                  int r, int t) {
  int ri = r - t, bad = 0;
  for (int dy = -r; dy <= r; dy++) {
    for (int dx = -r; dx <= r; dx++) {
      int64_t d2 = (int64_t)dx * dx + (int64_t)dy * dy;
      int x = cx + dx, y = cy + dy;
      if (d2 < (int64_t)ri * ri || d2 > (int64_t)r * r)
        continue;
      if (!lk_color_visible(x, y))
        continue;
      if (tc_red(c, x, y) == 0 && !tc_tile255(x, y))
        bad++;
    }
  }
  return bad;
}

/* Distinct-pixel oracle for the degenerate zero-length arc: march the same
 * integer radii along the BAM16 ray, count each rounded pixel once, and apply
 * the canvas/aperture gates the single writer applies. The ray vector is
 * built from the committed table with convex Q8 weights, not from the ring
 * implementation's helper. */
static int tc_ray_expect(int cx, int cy, int r, int t, int ang) {
  int base = ang & ~0xFF;
  int w = ang & 0xFF;
  int32_t s0, c0, s1, c1;
  int32_t s, co;
  int64_t last_x = -1, last_y = -1;
  int n = 0;
  lk_bam_sincos(base, &s0, &c0);
  lk_bam_sincos(base + 0x100, &s1, &c1);
  s = (int32_t)(((long)(256 - w) * s0 + (long)w * s1) >> 8);
  co = (int32_t)(((long)(256 - w) * c0 + (long)w * c1) >> 8);
  for (int rr = r; rr > 0 && rr > r - t; rr--) {
    int64_t px = (int64_t)cx + (((int64_t)rr * co + 32768) >> 16);
    int64_t py = (int64_t)cy + (((int64_t)rr * s + 32768) >> 16);
    if (px == last_x && py == last_y)
      continue;
    last_x = px;
    last_y = py;
    if (px < 0 || py < 0 || px >= LK_COLOR_W || py >= LK_COLOR_H)
      continue;
    if (!lk_color_visible((int)px, (int)py))
      continue;
    n++;
  }
  return n;
}

/* Independent blue-noise round-up for a destination channel with `levels`
 * output levels, recoded from the contract (not shared with rgb222.c). */
static unsigned tc_qlevel(unsigned v, unsigned levels, unsigned threshold) {
  unsigned q = v * (levels - 1u);
  unsigned base = q / 255u;
  unsigned rem = q % 255u;
  if (rem == 0u)
    return base;
  return base + (rem + threshold >= 256u ? 1u : 0u);
}

int main(void) {
  /* 1. quant + aperture + composite unit pins (no scene needed). */
  CHECK(lk_color_quant_px(0, 0, 0, 0, 0, 0) == 0x00, "quant black exact");
  CHECK(lk_color_quant_px(85, 85, 85, 0, 0, 0) == 0x15, "quant grey exact");
  CHECK(lk_color_quant_px(255, 255, 255, 0, 0, 0) == 0x3F, "quant white exact");
  CHECK(lk_color_quant_px(170, 0, 85, 0, 0, 0) == 0x21, "quant mixed exact");
  {
    /* Exact levels never spread: every channel, every tile position and
     * phase boundary, both wire flag values. */
    static const int xs[] = {0, 7, 11, 19, 21, 31, 32, 33};
    static const int ys[] = {0, 7, 13, 19, 25, 31, 32, 33};
    int solid = 1;
    for (int d = 0; d < 2 && solid; d++) {
      for (size_t j = 0; j < sizeof(xs) / sizeof(xs[0]) && solid; j++) {
        for (size_t i = 0; i < sizeof(ys) / sizeof(ys[0]) && solid; i++) {
          int x = xs[j], y = ys[i];
          if (lk_color_quant_px(0, 0, 0, x, y, d) != 0x00u ||
              lk_color_quant_px(85, 85, 85, x, y, d) != 0x15u ||
              lk_color_quant_px(170, 170, 170, x, y, d) != 0x2Au ||
              lk_color_quant_px(255, 255, 255, x, y, d) != 0x3Fu ||
              lk_color_quant_px(85, 170, 255, x, y, d) != 0x1Bu)
            solid = 0;
        }
      }
    }
    CHECK(solid, "exact levels snap at every tile/phase boundary, both flags");
  }
  {
    /* The generated header is the ONLY tile: 32x32 = 1024 bytes, and the
     * phase constants put each channel at a deterministic tile index. The
     * wrap cases (11+21, 19+13, 7+25 == 32) are checked explicitly. */
    static const unsigned phase_x[3] = {0u, 11u, 21u};
    static const unsigned phase_y[3] = {0u, 13u, 25u};
    static const int xs[] = {0, 10, 11, 21, 31, 32, 45, 63};
    static const int ys[] = {0, 6, 7, 13, 25, 31, 32, 58};
    int bad = 0;
    CHECK(GYRFALCON_BLUE_NOISE_32X32_SIZE == 32 &&
              sizeof(g_gyrfalcon_blue_noise_32x32) == 1024u,
          "generated blue-noise tile is 32x32 = 1024 bytes");
    for (unsigned ch = 0; ch < 3u; ch++) {
      for (size_t j = 0; j < sizeof(xs) / sizeof(xs[0]); j++) {
        for (size_t i = 0; i < sizeof(ys) / sizeof(ys[0]); i++) {
          unsigned ix = ((unsigned)xs[j] + phase_x[ch]) & 31u;
          unsigned iy = ((unsigned)ys[i] + phase_y[ch]) & 31u;
          if (gfx_blue_noise_threshold(xs[j], ys[i], ch) !=
              g_gyrfalcon_blue_noise_32x32[iy * 32u + ix])
            bad++;
        }
      }
    }
    CHECK(bad == 0, "channel phases (0,0)/(11,13)/(21,25) index the tile");
    CHECK(gfx_blue_noise_threshold(21, 19, 1u) ==
              g_gyrfalcon_blue_noise_32x32[0] &&
              gfx_blue_noise_threshold(11, 7, 2u) ==
                  g_gyrfalcon_blue_noise_32x32[0],
          "green/blue phases wrap at the 32-pixel boundary");
    /* One in-between value with a known output from the header bytes: at
     * (2,0) channel 0 sees 0xff, so 126+255 >= 256 rounds 42 up to level 1;
     * at (0,0) it sees 0x00 and stays at level 0. Both flags agree. */
    CHECK(g_gyrfalcon_blue_noise_32x32[2u] == 0xFFu &&
              g_gyrfalcon_blue_noise_32x32[0] == 0x00u &&
              lk_color_quant_px(42, 0, 0, 2, 0, 0) == 0x10u &&
              lk_color_quant_px(42, 0, 0, 2, 0, 1) == 0x10u &&
              lk_color_quant_px(42, 0, 0, 0, 0, 0) == 0x00u,
          "v=42 moves with tile position, not with the frozen flag");
  }
  {
    /* v=42 sits at rem=126: it rounds up exactly where the tile's threshold
     * is >= 130. The count and the spread are taken from the header itself,
     * not from a small repeated matrix. */
    int ups = 0, expected = 0;
    for (int y = 0; y < 32; y++) {
      for (int x = 0; x < 32; x++) {
        uint8_t q = lk_color_quant_px(42, 0, 0, x, y, 1);
        unsigned t = g_gyrfalcon_blue_noise_32x32[(unsigned)y * 32u +
                                                  (unsigned)x];
        if ((q >> 4) == 1u)
          ups++;
        else
          CHECK((q >> 4) == 0u, "blue-noise spreads by one level only");
        if (126u + t >= 256u)
          expected++;
      }
    }
    CHECK(ups == expected && ups > 0 && ups < 1024,
          "blue-noise round-up density equals the tile's threshold count");
  }
  {
    /* 1b. One arithmetic policy for all 256 channel values x all 1024 tile
     * positions x both flags. There is no LUT and no flag fork: both flag
     * values must equal the documented base + round-up rule. */
    int bad = 0;
    for (int v = 0; v < 256; v++) {
      uint32_t q3 = (uint32_t)v * 3u;
      uint32_t base = q3 / 255u;
      uint32_t rem = q3 % 255u;
      for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
          unsigned t = g_gyrfalcon_blue_noise_32x32[(unsigned)y * 32u +
                                                    (unsigned)x];
          uint32_t want = rem == 0u ? base
                                    : base + (rem + t >= 256u ? 1u : 0u);
          uint32_t q0 = lk_color_quant_px((uint32_t)v, 0, 0, x, y, 0) >> 4;
          uint32_t q1 = lk_color_quant_px((uint32_t)v, 0, 0, x, y, 1) >> 4;
          if (q0 != want || q1 != want)
            bad++;
          if (rem == 0u && (q0 != base || q1 != base))
            bad++;
        }
      }
    }
    CHECK(bad == 0, "blue-noise quantiser == contract for all 256x1024x2");
    /* The public slow arithmetic above byte range is unchanged. */
    CHECK(lk_color_quant_px(1000, 0, 0, 0, 0, 0) ==
              (uint8_t)(((1000u * 3u + 127u) / 255u) << 4),
          "public channel values above 255 keep the old slow arithmetic");
  }
  {
    /* 1c. The aperture half-span table is floor(sqrt(R^2-d^2)) for every row
     * offset, and its two edges are exactly what lk_color_visible reports. */
    int bad = 0;
    for (int d = -LK_COLOR_R; d <= LK_COLOR_R; d++) {
      long rem = (long)LK_COLOR_R2 - (long)d * (long)d;
      int want = 0;
      int half;
      while ((long)(want + 1) * (want + 1) <= rem)
        want++;
      half = (int)gfx_aperture_halfspan[d + LK_COLOR_R];
      if (half != want)
        bad++;
      if (lk_color_visible(LK_COLOR_CX + half, LK_COLOR_CY + d) != 1 ||
          lk_color_visible(LK_COLOR_CX + half + 1, LK_COLOR_CY + d) != 0)
        bad++;
    }
    CHECK(bad == 0, "aperture half-span table == floor(sqrt(R^2-d^2))");
  }
  CHECK(lk_rgb222_pack(9, 9, 9) == 0x3F, "pack clamps to 0..3");
  {
    lk_rgba w = lk_rgba_from222(0x1B, 255);
    CHECK(w.r == 85 && w.g == 170 && w.b == 255 && w.a == 255,
          "from222 expands ch*85");
  }
  CHECK(lk_color_visible(120, 120) == 1, "aperture centre shows");
  CHECK(lk_color_visible(0, 0) == 0, "aperture corner hidden");
  CHECK(lk_color_visible(120, 0) == 1, "aperture top edge shows");
  CHECK(lk_color_visible(0, 120) == 1, "aperture left edge shows");
  CHECK(lk_color_visible(239, 239) == 0, "aperture far corner hidden");
  {
    /* Half-alpha white over black: (255*128 + 127)/255 = 128, and
     * (128*3 + 127)/255 = 2 per channel => 0x2A. */
    lk_ccanvas c;
    lk_rgba half = {255, 255, 255, 128};
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = 0;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0xAA;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    c_rect(&c, 120, 120, 1, 1, lk_cpaint_solid(half));
    CHECK(g_work[(120 * 240 + 120) * 3] == 128, "source-over blends half");
    c_quantize_frame(&c, 0);
    /* At (120,120) the channel thresholds are 150/73/198, so the 128s
     * quantise to (2,1,2) = 0x26: the tile, not the frozen flag, decides. */
    CHECK(g_fb[120 * 240 + 120] == 0x26, "blended pixel quantises by tile");
  }

  /* 2. every scene: print + generic invariant checks. */
  for (int i = 0; i < scene_color_total; i++) {
    gfx_stats s;
    scene_color_render(i, g_work, g_fb, &s);
    report(i, &s);
  }

  /* 3. scene-specific exact checks. */
  {
    gfx_stats s;
    scene_color_render(scene_color_index("chart64"), g_work, g_fb, &s);
    CHECK(g_fb[105 * 240 + 105] == 0x1B, "chart chip (3,3) is 0x1B");
    CHECK(g_fb[135 * 240 + 135] == 0x24, "chart chip (4,4) is 0x24");
    CHECK(g_fb[0 * 240 + 120] == 0x04, "chart top-edge chip is 0x04");
    CHECK(g_fb[0] == 0x00, "chart corner stays black (aperture)");
    CHECK(s.gfx_ops == 64, "chart is 64 rects");
    scene_color_render(scene_color_index("pal_blit"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 2, "pal_blit is two blits");
    CHECK(g_fb[76 * 240 + 76] == 0x3F, "pal_blit quadrant 3 is white");
    CHECK(g_fb[68 * 240 + 68] == 0x30, "pal_blit quadrant 0 is red");
    scene_color_render(scene_color_index("text_color"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 4, "text_color is four text draws");
    scene_color_render(scene_color_index("gradients"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 2, "gradients is two rects");
    scene_color_render(scene_color_index("home"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 6, "home is six draw calls");
    CHECK(g_fb[60 * 240 + 120] == 0x2A, "home disc face is 0x2A");
    CHECK(g_fb[124 * 240 + 120] == 0x00, "home hub is black");
    scene_color_render(scene_color_index("cd_disc"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 2, "cd_disc is a backdrop + one engine draw");
    CHECK(s.touched_pixels > 0, "cd_disc composites pixels");
    /* The added-verb scenes: draw-call counts are analytic, and the ring scene
     * must leave its exact centre alone (every ring there is r >= 46). */
    scene_color_render(scene_color_index("lines"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 13, "lines is a backdrop + 12 lines");
    scene_color_render(scene_color_index("outline"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 6, "outline is a backdrop + 5 outlines");
    scene_color_render(scene_color_index("rings"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 8, "rings is a backdrop + 4 rings + arc + disc + rim");
    CHECK(g_work[(120 * 240 + 120) * 3] == 4u,
          "rings scene leaves the centre at the backdrop colour");
    scene_color_render(scene_color_index("points"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 210, "points is a backdrop + 48 points + band + copy");
    scene_color_render(scene_color_index("pattern"), g_work, g_fb, &s);
    CHECK(s.gfx_ops == 6, "pattern is a backdrop + 4 boxes + outline + disc");
  }

  /* 3b. CD parity negative control: the perturbation hook exists so a broken
   * build cannot pass by accident. It must move the frame, and switching it
   * back off must restore the frame byte-for-byte (no residual state). */
  {
    gfx_stats s;
    uint64_t clean, perturbed;
    scene_color_render(scene_color_index("cd_disc"), g_work, g_fb, &s);
    clean = gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES);
    c_cd_perturb_set(1);
    scene_color_render(scene_color_index("cd_disc"), g_work, g_fb, &s);
    c_cd_perturb_set(0);
    perturbed = gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES);
    scene_color_render(scene_color_index("cd_disc"), g_work, g_fb, &s);
    CHECK(perturbed != clean, "cd perturb moves the frame (parity gate)");
    CHECK(gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES) == clean,
          "cd perturb hook off restores the frame exactly");
  }

  /* 3c. Clip stack: nested rects intersect, and balanced pushes past
   * LK_COLOR_CLIP_MAX must not corrupt the stack (audit §5.3: the 9th push
   * used to overwrite the innermost rect, so the depth could never be
   * restored). */
  {
    lk_ccanvas c;
    lk_rect outer = {100, 100, 60, 60};
    lk_rect inner = {130, 130, 60, 60}; /* intersects to 130,130,30,30 */
    lk_rect full = {0, 0, 240, 240};
    lk_rgba white = {255, 255, 255, 255};
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = 0;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    c_clip_push(&c, outer);
    c_clip_push(&c, inner);
    CHECK(c.clip_depth == 2, "nested clip depth 2");
    CHECK(c.clip[1].x == 130 && c.clip[1].y == 130 && c.clip[1].w == 30 &&
              c.clip[1].h == 30,
          "nested clips intersect");
    c_rect(&c, 0, 0, 240, 240, lk_cpaint_solid(white));
    CHECK(g_work[(129 * 240 + 129) * 3] == 0, "outside nested clip untouched");
    CHECK(g_work[(130 * 240 + 130) * 3] == 255, "inside nested clip painted");
    CHECK(g_work[(159 * 240 + 159) * 3] == 255, "last inside pixel painted");
    CHECK(g_work[(160 * 240 + 160) * 3] == 0, "first outside pixel untouched");
    c_clip_pop(&c);
    CHECK(c.clip_depth == 1, "one pop returns to depth 1");
    c_clear(&c, (lk_rgba){0, 0, 0, 255});
    c_clip_pop(&c);
    CHECK(c.clip_depth == 0, "balanced pops return to depth 0");

    /* capacity stress: eight pushes fit; the ninth is a named refusal and
     * never indexes beyond clip[LK_COLOR_CLIP_MAX - 1]. */
    for (int i = 0; i < 9; i++) {
      CHECK(c_clip_push(&c, full) == (i < LK_COLOR_CLIP_MAX ? 1 : 0),
            "a push at capacity is refused without moving the stack");
    }
    CHECK(c.clip_depth == LK_COLOR_CLIP_MAX,
          "depth never exceeds the stored array");
    c_rect(&c, 0, 0, 240, 240, lk_cpaint_solid(white)); /* no OOB read */
    CHECK(g_work[(120 * 240 + 120) * 3] == 255,
          "the innermost stored clip still admits the centre");
    for (int i = 0; i < LK_COLOR_CLIP_MAX; i++)
      c_clip_pop(&c);
    CHECK(c.clip_depth == 0, "eight pops restore depth 0");
    CHECK(c.clip[0].x == 0 && c.clip[0].y == 0 && c.clip[0].w == 240 &&
              c.clip[0].h == 240,
          "the surviving stored rect is intact");
  }

  /* 3d. c_init owns no pixels: it must never touch the caller's buffers. */
  {
    lk_ccanvas c;
    int work_intact = 1, fb_intact = 1;
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = 0xA5;
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0x5A;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++) {
      if (g_work[i] != 0xA5) {
        work_intact = 0;
        break;
      }
    }
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++) {
      if (g_fb[i] != 0x5A) {
        fb_intact = 0;
        break;
      }
    }
    CHECK(work_intact, "c_init leaves the caller's work buffer untouched");
    CHECK(fb_intact, "c_init leaves the caller's fb untouched");
    CHECK(c.work == g_work && c.fb == g_fb, "c_init points at the caller's buffers");
    CHECK(c.clip_depth == 0 && c.gfx_ops == 0 && c.touched_pixels == 0,
          "c_init zeroes the frame state");
  }

  /* 3e. The work buffer is never trusted (audit §5.2): draws only ever touch
   * the round aperture, so the frame writer must zero everything outside it
   * itself — 21.5% of `fb` used to be caller garbage unless the caller
   * pre-zeroed `work`. Fill `work` with a non-zero sentinel, draw nothing, and
   * quantise: no aperture-outside byte may survive. */
  {
    lk_ccanvas c;
    int outside_nonzero = 0;
    for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
      g_work[i] = 0xFF; /* maximum garbage in every channel */
    for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
      g_fb[i] = 0xAA;
    c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
    c_quantize_frame(&c, 1);
    for (int y = 0; y < LK_COLOR_H; y++) {
      for (int x = 0; x < LK_COLOR_W; x++) {
        if (!lk_color_visible(x, y) && g_fb[y * 240 + x] != 0u)
          outside_nonzero++;
      }
    }
    CHECK(outside_nonzero == 0, "quantise zeroes every aperture-outside pixel");
    CHECK(g_fb[120 * 240 + 120] == 0x3F,
          "aperture-inside pixels are still quantised from work");
  }

  /* 3e-bis. A canvas narrower than the aperture: the quantiser resolves one
   * aperture run per row, so that run must clamp to the real row width and
   * never write past `fb` (ASan sees this allocation on the stack). */
  {
    uint8_t w8[8 * 8 * 3];
    uint8_t f8[8 * 8];
    lk_ccanvas c;
    int any = 0;
    for (int i = 0; i < 8 * 8 * 3; i++)
      w8[i] = 0xFFu;
    for (int i = 0; i < 8 * 8; i++)
      f8[i] = 0xAAu;
    c_init(&c, w8, f8, 8, 8);
    c_clear(&c, (lk_rgba){255, 255, 255, 255});
    CHECK(c.touched_pixels == 0, "8x8 canvas sits outside the round aperture");
    c_quantize_frame(&c, 1);
    for (int i = 0; i < 8 * 8; i++)
      any |= f8[i];
    CHECK(any == 0, "narrow-canvas quantise zeroes fb and writes in bounds");
  }


  /* 3f. The added verbs: geometry, not just a hash. Every block below draws
   * on a zeroed canvas so "painted" and "untouched" are directly readable. */
  {
    lk_ccanvas c;
    lk_rgba white = {255, 255, 255, 255};
    lk_rgba red = {255, 0, 0, 255};

    /* ---- c_line: endpoints set, span contiguous, one pixel thick ---- */
    tc_reset(&c);
    c_line(&c, 40, 120, 200, 120, lk_cpaint_solid(white));
    CHECK(c.gfx_ops == 1, "line is one draw call");
    {
      int span = 0, holes = 0;
      for (int x = 40; x <= 200; x++) {
        if (tc_red(&c, x, 120) == 255)
          span++;
        else
          holes++;
      }
      CHECK(span == 161 && holes == 0,
            "line sets both endpoints and covers the span contiguously");
      CHECK(tc_red(&c, 39, 120) == 0 && tc_red(&c, 201, 120) == 0,
            "line stops at its endpoints");
      CHECK(tc_red(&c, 120, 119) == 0 && tc_red(&c, 120, 121) == 0,
            "a line is one pixel thick");
      CHECK(c.touched_pixels == 161, "an axis-aligned line touches its span only");
    }
    tc_reset(&c);
    c_line(&c, 100, 100, 110, 110, lk_cpaint_solid(white));
    {
      int diagonal = 1, off = 0;
      for (int k = 0; k <= 10; k++) {
        if (tc_red(&c, 100 + k, 100 + k) != 255)
          diagonal = 0;
        if (tc_red(&c, 101 + k, 100 + k) != 0)
          off++;
      }
      CHECK(diagonal, "45-degree line steps both axes (adopted tie-break)");
      CHECK(off == 0, "45-degree line is one pixel wide");
      CHECK(c.touched_pixels == 11, "45-degree line touches r+1 pixels");
    }
    tc_reset(&c);
    c_line(&c, 120, 120, 900, 120, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 239, 120) == 255,
          "an off-canvas endpoint still paints its visible run");
    CHECK(c.touched_pixels == 120, "only in-box line pixels are accepted");

    /* ---- c_rect_outline: four bars, interior untouched ---- */
    tc_reset(&c);
    c_rect_outline(&c, 50, 50, 40, 40, 4, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 70, 70) == 0, "outline leaves the interior pixel untouched");
    CHECK(tc_red(&c, 70, 51) == 255 && tc_red(&c, 70, 88) == 255 &&
              tc_red(&c, 51, 70) == 255 && tc_red(&c, 88, 70) == 255,
          "outline paints all four bars");
    CHECK(tc_red(&c, 49, 70) == 0 && tc_red(&c, 90, 70) == 0 &&
              tc_red(&c, 70, 49) == 0 && tc_red(&c, 70, 90) == 0,
          "outline stays inside the w x h box");
    CHECK(tc_painted(&c) == 576,
          "outline covers exactly four bars (2*40*4 + 2*32*4)");
    tc_reset(&c);
    c_rect_outline(&c, 50, 50, 40, 40, 4,
                   lk_cpaint_solid((lk_rgba){255, 255, 255, 128}));
    CHECK(tc_red(&c, 50, 50) == 128 && tc_red(&c, 53, 53) == 128,
          "outline bar pixels composite once (bars abut, never overlap)");
    tc_reset(&c);
    c_rect_outline(&c, 50, 50, 40, 40, 1, lk_cpaint_solid(white));
    {
      int thin = tc_painted(&c);
      int thin_inner = tc_red(&c, 51, 80); /* (51,80) is interior at t=1 */
      int thick;
      tc_reset(&c);
      c_rect_outline(&c, 50, 50, 40, 40, 3, lk_cpaint_solid(white));
      thick = tc_painted(&c);
      CHECK(thin_inner == 0, "a t=1 outline is one pixel deep");
      CHECK(tc_red(&c, 51, 80) == 255 && tc_red(&c, 53, 80) == 0,
            "a t=3 outline is three pixels deep");
      CHECK(thin == 156 && thick == 444 && thick > thin,
            "outline thickness grows the rim, in the expected direction");
    }
    tc_reset(&c);
    c_rect_outline(&c, 100, 100, 7, 40, 4, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 103, 120) == 255,
          "t*2 >= w folds to a fill (the interior is painted)");
    CHECK(tc_painted(&c) == 280, "the folded outline is exactly the box");
    /* The fold is not cosmetic: four overlapping bars would composite the
     * overlap twice (191) and visit 312 pixels; one fill gives 128 / 280. */
    tc_reset(&c);
    c_rect_outline(&c, 100, 100, 7, 40, 4,
                   lk_cpaint_solid((lk_rgba){255, 255, 255, 128}));
    CHECK(tc_red(&c, 103, 120) == 128,
          "the degenerate fold fills once — overlapping bars would double-composite");
    CHECK(c.touched_pixels == 280,
          "the fold visits each box pixel once (four bars would visit 312)");

    /* ---- c_ring: compass points, no centre, gap-free, inward thickness ---- */
    tc_reset(&c);
    c_ring(&c, 120, 120, 50, 1, lk_cpaint_solid(white));
    CHECK(c.gfx_ops == 1, "ring is one draw call");
    CHECK(tc_red(&c, 170, 120) == 255, "ring paints (cx + r, cy)");
    CHECK(tc_red(&c, 70, 120) == 255 && tc_red(&c, 120, 70) == 255 &&
              tc_red(&c, 120, 170) == 255,
          "ring closes on all four compass points");
    CHECK(tc_red(&c, 120, 120) == 0, "ring never paints the centre");
    {
      int gaps = 0;
      for (int a = 0; a < LK_TURN; a += 256) {
        int32_t s_q16, c_q16;
        int tx, ty, hit = 0;
        lk_bam_sincos(a, &s_q16, &c_q16);
        tx = 120 + (int)(((long)50 * (long)c_q16 + 32768L) >> 16);
        ty = 120 + (int)(((long)50 * (long)s_q16 + 32768L) >> 16);
        for (int dy = -1; dy <= 1; dy++) {
          for (int dx = -1; dx <= 1; dx++) {
            int xx = tx + dx, yy = ty + dy;
            if (xx < 0 || yy < 0 || xx >= LK_COLOR_W || yy >= LK_COLOR_H)
              continue;
            if (tc_red(&c, xx, yy) != 0)
              hit = 1;
          }
        }
        if (!hit)
          gaps++;
      }
      CHECK(gaps == 0,
            "ring samples stay on the radius: every 1/256 turn has ink within 1px");
      CHECK(tc_painted_connected(&c, 170, 120),
            "ring is gap-free: the whole circle is one 8-connected blob");
      CHECK(tc_painted(&c) > 200,
            "a radius-50 ring inks the whole circumference (not a star of dots)");
    }
    {
      int thin = tc_painted(&c);
      int thick;
      tc_reset(&c);
      c_ring(&c, 120, 120, 50, 3, lk_cpaint_solid(white));
      thick = tc_painted(&c);
      CHECK(tc_red(&c, 169, 120) == 255 && tc_red(&c, 166, 120) == 0,
            "ring thickness covers the whole inward band [r-t, r]");
      CHECK(tc_red(&c, 120, 120) == 0,
            "a thick ring still never paints the centre");
      CHECK(thick > thin && thick < 4 * thin,
            "thickness 3 inks more than thickness 1, in the expected direction");
    }
    /* The shipped defect was 32 one-pixel black notches in the solid core.
     * Coverage AA removed them; the blue-noise tile admits a pixel iff its
     * threshold is below coverage, so the only core holes left are exactly
     * the tile's 255 positions. Every other unpainted core pixel is a defect.
     * The core is [r-t+1, r-1], a full pixel clear of both edges. */
    tc_reset(&c);
    c_ring(&c, 120, 120, 116, 3, lk_cpaint_solid(white));
    {
      int core = 0;
      int holes = tc_ring_core_holes(&c, 120, 120, 116, 3, &core);
      int want = tc_ring_core_tile_holes(120, 120, 116, 3);
      int notches = tc_ring_core_notches(&c, 120, 120, 116, 3);
      printf("RINGCHECK r=116 t=3 core=%d holes=%d want=%d notches=%d\n",
             core, holes, want, notches);
      CHECK(core > 700, "the r=116 core gate actually covers the ring");
      CHECK(want > 0 && holes == want,
            "core holes are exactly the tile-255 positions (no others)");
      CHECK(notches == tc_ring_core_tile_notches(&c, 120, 120, 116, 3),
            "every black notch is attributable to a tile-255 position");
    }
    tc_reset(&c);
    c_ring(&c, 120, 120, 90, 5, lk_cpaint_solid(white));
    CHECK(tc_ring_core_holes(&c, 120, 120, 90, 5, 0) ==
              tc_ring_core_tile_holes(120, 120, 90, 5),
          "r=90,t=5 core holes are exactly the tile-255 positions");

    /* A full ring's coincident start/end spoke must composite ONCE: mono's
     * 1-bit path could not see it, but at alpha < 255 a re-emitted spoke would
     * leave a blemish at 3 o'clock (128 vs 192 over black). */
    /* r = 2 is the radius where the 0-degree sample has no near-duplicate
     * neighbour, so the double composite is the only thing that can show. */
    tc_reset(&c);
    c_ring(&c, 120, 120, 2, 1, lk_cpaint_solid((lk_rgba){255, 255, 255, 128}));
    CHECK(tc_red(&c, 122, 120) == 128,
          "a full ring's coincident endpoint composites once (no 3-o'clock blemish)");

    /* t > r is the only way rr can reach 0; the centre must survive it too. */
    tc_reset(&c);
    c_ring(&c, 120, 120, 5, 40, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 120, 120) == 0,
          "a ring thicker than its radius still never paints the centre");
    CHECK(tc_painted(&c) > 0, "a ring thicker than its radius still draws");

    /* Rim: a disc of radius r and a ring of radius r share an edge. */
    tc_reset(&c);
    c_disc(&c, 120, 120, 50, lk_cpaint_solid(red));
    c_ring(&c, 120, 120, 50, 1, lk_cpaint_solid(white));
    {
      lk_rgba rim = c_get(&c, 170, 120), inside = c_get(&c, 168, 120);
      CHECK(rim.r == 255 && rim.g == 255 && rim.b == 255,
            "the ring lands on the c_disc(r) rim pixel (no gap between them)");
      CHECK(inside.r == 255 && inside.g == 0,
            "the pixel a full pixel inside the band keeps the disc fill");
    }

    /* ---- c_arc: the sweep covers both endpoints and nothing outside ---- */
    tc_reset(&c);
    c_arc(&c, 120, 120, 40, 2, 0, LK_TURN / 4, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 160, 120) == 255 && tc_red(&c, 120, 160) == 255,
          "arc covers both endpoints of the sweep");
    CHECK(tc_red(&c, 80, 120) == 0 && tc_red(&c, 120, 80) == 0,
          "arc paints nothing outside the sweep");
    tc_reset(&c);
    c_arc(&c, 120, 120, 40, 1, 0, 0, lk_cpaint_solid(white));
    CHECK(c.touched_pixels == 1 && tc_red(&c, 160, 120) == 255,
          "a zero-length sweep emits exactly one spoke");

    /* The one-ray path still has layers: at 45 degrees, radii 40 and 39
     * round to the SAME pixel. A semi-transparent ray must plot that pixel
     * once (128), not twice (192). The t=1 gate above cannot see this. */
    tc_reset(&c);
    c_arc(&c, 120, 120, 40, 3, 8192, 8192,
          lk_cpaint_solid((lk_rgba){255, 255, 255, 128}));
    {
      int wrong = 0;
      int expect = tc_ray_expect(120, 120, 40, 3, 8192);
      CHECK(expect == 2, "radii 40 and 39 share one rounded pixel at 45 degrees");
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          int v = tc_red(&c, x, y);
          if (v != 0 && v != 128)
            wrong++;
        }
      }
      CHECK(wrong == 0 && c.touched_pixels == tc_painted(&c) &&
                c.touched_pixels == expect,
            "a zero-length multi-layer half-alpha ray never double-composites");
    }

    /* A sweep past half a turn is the union of the two endpoint half-planes:
     * the 0 -> 270 degree arc covers 0/90/180 and ends at 270, but nothing
     * in the excluded 270..360 wedge (probed at 315 degrees). */
    tc_reset(&c);
    c_arc(&c, 120, 120, 40, 1, 0, 3 * LK_TURN / 4, lk_cpaint_solid(white));
    CHECK(tc_red(&c, 160, 120) != 0 && tc_red(&c, 120, 160) != 0 &&
              tc_red(&c, 80, 120) != 0 && tc_red(&c, 120, 80) != 0 &&
              tc_red(&c, 148, 92) == 0,
          "a 270-degree arc covers the union sector, not the short wedge");

    /* Coverage AA visits each pixel once. The old radial-spoke path could
     * hit the same pixel twice and darken a semi-transparent stroke (128 ->
     * 192). On black, one accepted plot of alpha 128 is exactly 128, and
     * touched_pixels must equal the number of inked pixels. */
    {
      lk_cpaint half = lk_cpaint_solid((lk_rgba){255, 255, 255, 128});
      int wrong;
      tc_reset(&c);
      c_ring(&c, 120, 120, 50, 3, half);
      wrong = 0;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          int v = tc_red(&c, x, y);
          if (v != 0 && v != 128)
            wrong++;
        }
      }
      CHECK(wrong == 0 && c.touched_pixels == tc_painted(&c),
            "a semi-transparent ring never double-composites a pixel");

      tc_reset(&c);
      c_arc(&c, 120, 120, 40, 2, 0, LK_TURN / 4, half);
      wrong = 0;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          int v = tc_red(&c, x, y);
          if (v != 0 && v != 128)
            wrong++;
        }
      }
      CHECK(wrong == 0 && c.touched_pixels == tc_painted(&c),
            "a semi-transparent arc never double-composites a pixel");
    }

    /* ---- clip: a ring cannot paint outside its clip rect ---- */
    tc_reset(&c);
    {
      lk_rect clip = {100, 100, 40, 40};
      c_clip_push(&c, clip);
    }
    c_ring(&c, 120, 120, 40, 40, lk_cpaint_solid(white));
    c_clip_pop(&c);
    {
      int outside = 0, inside = 0;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          int in = x >= 100 && y >= 100 && x < 140 && y < 140;
          if (tc_red(&c, x, y) == 0)
            continue;
          if (in)
            inside++;
          else
            outside++;
        }
      }
      CHECK(outside == 0, "a clipped ring paints nothing outside the clip rect");
      CHECK(inside > 0, "a clipped ring still paints inside the clip rect");
      CHECK(tc_red(&c, 120, 120) == 0,
            "the clip does not let a full-thickness ring paint its centre");
    }

    /* ---- c_point / c_get: round trip, alpha, clip, aperture ---- */
    tc_reset(&c);
    c_point(&c, 200, 60, red);
    {
      lk_rgba got = c_get(&c, 200, 60);
      lk_rgba blank = c_get(&c, 201, 60);
      lk_rgba oob = c_get(&c, -1, 0);
      CHECK(got.r == 255 && got.g == 0 && got.b == 0 && got.a == 255,
            "c_point/c_get round-trip an opaque colour");
      CHECK(c.gfx_ops == 1 && c.touched_pixels == 1,
            "c_point is one draw call on one pixel");
      CHECK(blank.r == 0 && blank.g == 0 && blank.b == 0 && blank.a == 255,
            "c_get of an untouched in-box pixel is black with alpha 255");
      CHECK(oob.a == 0, "c_get of an out-of-box pixel is transparent black");
    }
    tc_reset(&c);
    c_rect(&c, 200, 60, 1, 1, lk_cpaint_solid(white));
    c_point(&c, 200, 60, (lk_rgba){0, 0, 0, 128});
    {
      /* (0*128 + 255*127 + 127)/255 = 127 in every channel. */
      lk_rgba got = c_get(&c, 200, 60);
      CHECK(got.r == 127 && got.g == 127 && got.b == 127,
            "c_point composites 50% over the working pixel, c_get reads it back");
    }
    tc_reset(&c);
    c_point(&c, 0, 0, white);
    CHECK(c.touched_pixels == 0, "c_point obeys the round aperture");
    c_point(&c, 120, 0, white);
    CHECK(c_get(&c, 120, 0).r == 255, "c_point paints the aperture edge");
    {
      lk_rect clip = {110, 110, 4, 4};
      c_clip_push(&c, clip);
    }
    c_point(&c, 200, 60, white);
    CHECK(c_get(&c, 200, 60).r == 0, "c_point obeys the clip stack");
    c_clip_pop(&c);
    c_point(&c, 200, 60, white);
    CHECK(c_get(&c, 200, 60).r == 255, "c_point paints once unclipped");

    /* ---- LK_CPATTERN: the residues are exact, the gaps are inert ---- */
    {
      lk_cpaint checker =
          lk_cpaint_pattern((lk_rgba){10, 200, 30, 255}, LK_CPAT_CHECKER);
      int on = 0, off = 0, wrong = 0;
      tc_reset(&c);
      c_rect(&c, 40, 40, 8, 8, checker);
      for (int y = 40; y < 48; y++) {
        for (int x = 40; x < 48; x++) {
          int ink = tc_red(&c, x, y);
          if (((x ^ y) & 1) != 0) {
            if (ink == 10)
              on++;
            else
              wrong++;
          } else {
            if (ink == 0)
              off++;
            else
              wrong++;
          }
        }
      }
      CHECK(on == 32 && off == 32 && wrong == 0,
            "checker pattern inks exactly the (x ^ y) & 1 residue");
      /* Gaps must not disturb what is already there. */
      tc_reset(&c);
      c_rect(&c, 40, 40, 8, 8, lk_cpaint_solid(white));
      c_rect(&c, 40, 40, 8, 8, checker);
      CHECK(tc_red(&c, 41, 40) == 10 && tc_red(&c, 40, 40) == 255,
            "pattern gaps leave the destination pixel untouched");
      /* The other three selectors, each on its own residue. */
      {
        struct {
          int sel;
          int xmask, ymask; /* expected residue: x&1 == xmask, y&1 == ymask */
        } cases[3];
        cases[0].sel = LK_CPAT_HSTRIPE;
        cases[0].xmask = -1;
        cases[0].ymask = 1;
        cases[1].sel = LK_CPAT_VSTRIPE;
        cases[1].xmask = 1;
        cases[1].ymask = -1;
        cases[2].sel = LK_CPAT_DOTS;
        cases[2].xmask = 0;
        cases[2].ymask = 0;
        for (int k = 0; k < 3; k++) {
          int bad = 0;
          tc_reset(&c);
          c_rect(&c, 60, 60, 8, 8,
                 lk_cpaint_pattern(white, cases[k].sel));
          for (int y = 60; y < 68; y++) {
            for (int x = 60; x < 68; x++) {
              int want = 1;
              if (cases[k].xmask >= 0 && (x & 1) != cases[k].xmask)
                want = 0;
              if (cases[k].ymask >= 0 && (y & 1) != cases[k].ymask)
                want = 0;
              if ((tc_red(&c, x, y) == 255) != want)
                bad++;
            }
          }
          CHECK(bad == 0, "pattern selector inks exactly its residue");
        }
      }
      /* Pattern is honoured by every paint-sampling verb, not just rects. */
      tc_reset(&c);
      c_line(&c, 100, 100, 100, 130, checker); /* x = 100 (even) */
      {
        int inked = 0, wrong = 0;
        for (int y = 100; y <= 130; y++) {
          int ink = tc_red(&c, 100, y) != 0;
          if (ink)
            inked++;
          if (ink != ((100 ^ y) & 1))
            wrong++;
        }
        /* x = 100 is even, so the checker inks the ODD rows (100 ^ y) & 1. */
        CHECK(inked == 15 && wrong == 0,
              "line honours a pattern paint (even x inks odd y)");
      }
      tc_reset(&c);
      c_disc(&c, 120, 120, 20, checker);
      {
        int bad = 0, inked = 0;
        for (int y = 100; y <= 140; y++) {
          for (int x = 100; x <= 140; x++) {
            int dx = x - 120, dy = y - 120;
            int ink = tc_red(&c, x, y) != 0;
            /* Only the disc body carries the pattern; outside it nothing may
             * be painted at all, matching residue or not. */
            if (dx * dx + dy * dy > 400) {
              if (ink)
                bad++;
              continue;
            }
            if (ink)
              inked++;
            if (ink != ((x ^ y) & 1))
              bad++;
          }
        }
        CHECK(bad == 0 && inked > 0,
              "disc honours a pattern paint on the same residue");
      }
      tc_reset(&c);
      c_rect_outline(&c, 60, 60, 40, 40, 2, checker);
      CHECK(tc_red(&c, 61, 60) != 0 || tc_red(&c, 60, 61) != 0,
            "rect outline honours a pattern paint");
      /* PATTERN is not TEXEL: the blit's private path still draws nil. */
      tc_reset(&c);
      {
        static const uint8_t bits[2] = {0xFFu, 0xFFu};
        c_blit(&c, 60, 60, 8, 2, bits, checker);
      }
      CHECK(c.touched_pixels == 0, "c_blit draws nil for a non-TEXEL paint");
    }
  }

  /* 3g. Op-count gates: the regression class a "fast path" introduces is a
   * silent under-draw, so every primitive family must accept the analytic
   * pixel count and count exactly one public call. These are host-independent
   * (no wall clock): the oracle is the aperture predicate and the documented
   * integer lattice, never the implementation being measured. */
  {
    lk_ccanvas c;
    lk_rgba white = {255, 255, 255, 255};
    lk_cpaint solid = lk_cpaint_solid(white);
    lk_cpaint alpha = lk_cpaint_solid((lk_rgba){255, 255, 255, 128});
    lk_cpaint gx = lk_cpaint_gradient((lk_rgba){0, 0, 0, 255},
                                      (lk_rgba){255, 255, 255, 255}, 0);
    lk_cpaint gy = lk_cpaint_gradient((lk_rgba){0, 0, 0, 255},
                                      (lk_rgba){255, 255, 255, 255}, 1);
    lk_cpaint pat = lk_cpaint_pattern(white, LK_CPAT_CHECKER);

    /* --- box fills --------------------------------------------------- */
    tc_reset(&c);
    c_rect(&c, 105, 105, 30, 30, solid);
    CHECK(c.touched_pixels == 900, "op gate: 30x30 solid rect accepts 900");
    CHECK(c.gfx_ops == 1, "op gate: c_rect is one public call");
    CHECK(c_dirty_lines(&c) == 30, "op gate: 30x30 rect dirties 30 lines");

    tc_reset(&c);
    c_rect(&c, 0, 0, 240, 240, solid);
    CHECK(c.touched_pixels == tc_box_count(0, 0, 240, 240),
          "op gate: full solid rect = aperture count");
    CHECK(c.touched_pixels == 45223, "op gate: aperture holds 45223 pixels");
    CHECK(c.gfx_ops == 1, "op gate: full rect is one call");

    tc_reset(&c);
    c_rect(&c, 20, 100, 40, 30, gx);
    CHECK(c.touched_pixels == tc_box_count(20, 100, 40, 30),
          "op gate: axis-0 gradient rect accepts its box");
    CHECK(c.gfx_ops == 1, "op gate: gradient rect is one call");
    tc_reset(&c);
    c_rect(&c, 20, 100, 40, 30, gy);
    CHECK(c.touched_pixels == tc_box_count(20, 100, 40, 30),
          "op gate: axis-1 gradient rect accepts its box");
    CHECK(c.gfx_ops == 1, "op gate: axis-1 rect is one call");

    tc_reset(&c);
    c_rect(&c, 60, 60, 10, 10, alpha);
    CHECK(c.touched_pixels == 100,
          "op gate: half-alpha rect accepts every gated pixel");
    CHECK(c.gfx_ops == 1, "op gate: alpha rect is one call");

    tc_reset(&c);
    {
      lk_rect clip = {110, 110, 20, 10};
      c_clip_push(&c, clip);
    }
    c_rect(&c, 0, 0, 240, 240, solid);
    c_clip_pop(&c);
    CHECK(c.touched_pixels == tc_box_count(110, 110, 20, 10),
          "op gate: clipped rect accepts exactly the clip box");
    CHECK(c.gfx_ops == 1, "op gate: clipped rect is one call");

    /* --- disc: the exact lattice count -------------------------------- */
    tc_reset(&c);
    c_disc(&c, 120, 120, 20, solid);
    CHECK(c.touched_pixels == tc_disc_count(20),
          "op gate: disc r=20 = measured lattice count");
    CHECK(c.gfx_ops == 1, "op gate: c_disc is one call");
    tc_reset(&c);
    c_disc(&c, 120, 120, 62, solid);
    CHECK(c.touched_pixels == tc_disc_count(62),
          "op gate: disc r=62 = measured lattice count");
    tc_reset(&c);
    c_disc(&c, 120, 120, 20, gy);
    CHECK(c.touched_pixels == tc_disc_count(20),
          "op gate: gradient disc visits the whole lattice");
    tc_reset(&c);
    c_disc(&c, 120, 120, 20, pat);
    CHECK(c.touched_pixels == tc_disc_count(20),
          "op gate: pattern disc visits the whole lattice");

    /* --- outline, line, point ----------------------------------------- */
    tc_reset(&c);
    c_rect_outline(&c, 50, 50, 40, 40, 4, solid);
    CHECK(c.touched_pixels == 576,
          "op gate: 40x40 t=4 outline = 2*40*4 + 2*32*4");
    CHECK(c.gfx_ops == 1, "op gate: c_rect_outline is one call");
    tc_reset(&c);
    c_line(&c, 40, 120, 200, 120, solid);
    CHECK(c.touched_pixels == 161, "op gate: axis line covers 161 pixels");
    CHECK(c.gfx_ops == 1, "op gate: c_line is one call");
    tc_reset(&c);
    c_point(&c, 120, 120, white);
    CHECK(c.touched_pixels == 1, "op gate: c_point accepts one pixel");
    CHECK(c.gfx_ops == 1, "op gate: c_point is one call");

    /* --- text: a 6x8 cell, opaque vs set bits -------------------------- */
    tc_reset(&c);
    c_text(&c, 100, 100, LK_FONT_6X8, "A", white, white, 1);
    CHECK(c.touched_pixels == 48, "op gate: opaque glyph fills its 6x8 cell");
    CHECK(c.gfx_ops == 1, "op gate: c_text is one call per call");
    {
      int bits = 0;
      const uint8_t *g = font_6x8['A' - 32];
      for (int col = 0; col < 6; col++) {
        for (int row = 0; row < 8; row++)
          bits += (int)((g[col] >> (unsigned)row) & 1u);
      }
      tc_reset(&c);
      c_text(&c, 100, 100, LK_FONT_6X8, "A", white, white, 0);
      CHECK(c.touched_pixels == bits,
            "op gate: transparent glyph accepts exactly its set bits");
    }

    /* --- blit and pattern --------------------------------------------- */
    tc_reset(&c);
    {
      static const uint8_t bits[4] = {0x1Bu, 0x1Bu, 0x1Bu, 0x1Bu};
      static const lk_rgba p4[4] = {
          {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
      c_blit(&c, 100, 100, 4, 4, bits, lk_cpaint_texel(p4, 2, 0, 0));
    }
    CHECK(c.touched_pixels == 16, "op gate: opaque 4x4 blit accepts 16");
    CHECK(c.gfx_ops == 1, "op gate: c_blit is one call");
    tc_reset(&c);
    c_rect(&c, 60, 60, 8, 8, pat);
    CHECK(c.touched_pixels == 64,
          "op gate: pattern visits every pixel, ink or gap");
    CHECK(c.gfx_ops == 1, "op gate: pattern rect is one call");

    /* --- ring and arc: spokes * thickness, from the documented step ---- */
    tc_reset(&c);
    c_ring(&c, 120, 120, 50, 1, solid);
    {
      /* 480 full/partial band pixels were accepted under the retired Bayer
       * matrix; the tile rejects three, so 477 are plotted, each by one
       * c_plot (touched == distinct ink). No full-band pixel is skipped
       * unless its tile threshold is 255. */
      CHECK(c.touched_pixels == 477 && c.touched_pixels == tc_painted(&c) &&
                tc_band_holes_off_tile(&c, 120, 120, 50, 1) == 0,
            "op gate: r=50 ring touches one pixel per accepted band pixel");
    }
    CHECK(c.gfx_ops == 1, "op gate: c_ring is one call");
    tc_reset(&c);
    c_arc(&c, 120, 120, 40, 2, 0, LK_TURN / 4, solid);
    {
      /* Quarter turn, t=2: 157 pixels accepted by the tile threshold (152
       * under the retired matrix), each plotted exactly once. */
      CHECK(c.touched_pixels == 157 && c.touched_pixels == tc_painted(&c),
            "op gate: quarter arc touches one pixel per accepted band pixel");
    }
    CHECK(c.gfx_ops == 1, "op gate: c_arc is one call");

    /* --- clear, quantise and the CD face ------------------------------ */
    tc_reset(&c);
    c_clear(&c, white);
    CHECK(c.touched_pixels == 45223, "op gate: clear accepts the aperture");
    CHECK(c.gfx_ops == 1, "op gate: c_clear is one call");
    c_quantize_frame(&c, 1);
    CHECK(c.gfx_ops == 1, "op gate: c_quantize_frame is not a draw call");
    tc_reset(&c);
    c_cd_disc(&c, 120, 120, 108, 20000, 9000, 160, 0x1F, 7);
    CHECK(c.touched_pixels == tc_disc_count(108),
          "op gate: CD face plots exactly the r=108 lattice");
    CHECK(c.gfx_ops == 1, "op gate: c_cd_disc is one call");

    /* --- a no-op call still counts exactly one public op -------------- */
    tc_reset(&c);
    c_rect(&c, 0, 0, 0, 0, solid);
    c_rect_outline(&c, 0, 0, 10, 10, 0, solid);
    c_disc(&c, 120, 120, -1, solid);
    c_ring(&c, 120, 120, 0, 1, solid);
    c_arc(&c, 120, 120, 1, 0, 0, 0, solid);
    c_text(&c, 0, 0, LK_FONT_6X8, "", white, white, 0);
    c_blit(&c, 0, 0, 0, 0, 0, solid);
    c_point(&c, 0, 0, white); /* aperture-rejected, still one op */
    c_cd_disc(&c, 120, 120, 2, 0, 0, 128, 0, 0);
    c_clear(&c, white);
    CHECK(c.gfx_ops == 10,
          "op gate: every public draw counts one op, even when it no-ops");
  }

  /* 3h. Dirty accessors (partial flush): the incremental count is the
   * printed cost, the bitmap is its authority, and the bbox is the union of
   * everything accepted. c_quantize_frame never filters on them — `fb` stays
   * a defined full frame. */
  {
    lk_ccanvas c;
    lk_rect r;
    lk_rgba white = {255, 255, 255, 255};
    tc_reset(&c);
    c_rect(&c, 100, 100, 30, 30, lk_cpaint_solid(white));
    CHECK(c_dirty_lines(&c) == 30, "dirty_lines counts the touched gate lines");
    c_dirty_rect(&c, &r);
    CHECK(r.x == 100 && r.y == 100 && r.w == 30 && r.h == 30,
          "dirty_rect is the accepted bbox");
    {
      gfx_stats s = c_stats_get(&c);
      CHECK(c_dirty_lines(&c) == s.dirty_lines,
            "c_dirty_lines agrees with the printed dirty_lines");
      CHECK(s.dirty_lines == tc_dirty_popcount(&c),
            "printed dirty_lines == dirty bitmap popcount");
      CHECK(s.panel_bytes == c_dirty_lines(&c) * LK_COLOR_STRIDE,
            "panel_bytes == dirty_lines * stride");
    }
    c_dirty_reset(&c);
    CHECK(c_dirty_lines(&c) == 0, "dirty reset clears the line count");
    c_dirty_rect(&c, &r);
    CHECK(r.w == 0 && r.h == 0, "dirty reset empties the bbox");
    CHECK(c_dirty_lines(0) == 0, "NULL canvas has no dirty lines");
    c_dirty_rect(0, &r);
    CHECK(r.w == 0 && r.h == 0, "NULL canvas dirty rect is empty");
    c_dirty_rect(&c, 0); /* NULL out is a no-op, not a crash */

    /* Every committed scene: the accessor agrees with the row the runner
     * prints, and that row agrees with a popcount of the bitmap. */
    for (int i = 0; i < scene_color_total; i++) {
      gfx_stats s;
      lk_ccanvas sc;
      scene_color_render_state(i, g_work, g_fb, &s, &sc);
      CHECK(c_dirty_lines(&sc) == s.dirty_lines,
            "scene c_dirty_lines == printed dirty_lines");
      CHECK(tc_dirty_popcount(&sc) == s.dirty_lines,
            "scene dirty bitmap popcount == printed dirty_lines");
      c_dirty_rect(&sc, &r);
      CHECK(r.w >= 0 && r.h >= 0 && r.w <= LK_COLOR_W && r.h <= LK_COLOR_H,
            "scene dirty bbox is inside the canvas");
    }
  }

  /* 4. committed golden hashes (raw RGB222 FNV-1a). The array is indexed by
   * scene index, so it must be extended with the registry (the names list and
   * this array are the same length — checked, not assumed). */
  {
    uint64_t golden[] = {
        GOLDEN_CHART64,   GOLDEN_PAL_BLIT, GOLDEN_TEXT_COLOR,
        GOLDEN_GRADIENTS, GOLDEN_HOME,     GOLDEN_CD_DISC,
        GOLDEN_LINES,     GOLDEN_OUTLINE,  GOLDEN_RINGS,
        GOLDEN_POINTS,    GOLDEN_PATTERN,
    };
    CHECK((int)(sizeof(golden) / sizeof(golden[0])) == scene_color_total,
          "one committed hash per registered scene");
    for (int i = 0; i < scene_color_total; i++) {
      gfx_stats s;
      scene_color_render(i, g_work, g_fb, &s);
      if (gfx_hash_frame(g_fb, LK_COLOR_FB_BYTES) != golden[i]) {
        printf("CHECK FAILED: golden %s\n", scene_color_names[i]);
        g_failures++;
      }
    }
  }

  /* 5. two-buffer determinism (D5): re-render each scene aside and
   * compare every fb byte. */
  for (int i = 0; i < scene_color_total; i++) {
    gfx_stats a, b;
    scene_color_render(i, g_work, g_fb, &a);
    scene_color_render(i, g_work2, g_fb2, &b);
    int same = 1;
    for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
      if (g_fb[k] != g_fb2[k]) {
        same = 0;
        break;
      }
    }
    if (!same) {
      printf("CHECK FAILED: redeterminism %s\n", scene_color_names[i]);
      g_failures++;
    }
    CHECK(a.dirty_lines == b.dirty_lines && a.gfx_ops == b.gfx_ops &&
              a.touched_pixels == b.touched_pixels,
          "redeterminism counters match");
  }

  /* 6. The packer seam: a packing is a packer, never an engine. The working
   * buffer is the only source of pixels, `fb` is one possible destination, and
   * c_quantize_to writes any packing into any caller buffer. */
  {
    static uint8_t dst222[LK_COLOR_W * LK_COLOR_H];
    static uint8_t dst565[LK_COLOR_W * LK_COLOR_H * 2];
    static uint8_t dst888[LK_COLOR_W * LK_COLOR_H * 4];
    const size_t n222 = (size_t)LK_COLOR_W * (size_t)LK_COLOR_H;
    const size_t n565 = n222 * 2u;
    const size_t n888 = n222 * 4u;

    /* 6a. Declared sizes and byte order. Sizes come from the packing, not from
     * a compiled-in frame constant; 240x240 is 57,600 / 115,200 / 230,400 B. */
    CHECK(lk_color_pack_bpp(LK_PACK_RGB222) == 1, "RGB222 is 1 byte/pixel");
    CHECK(lk_color_pack_bpp(LK_PACK_RGB565) == 2, "RGB565 is 2 bytes/pixel");
    CHECK(lk_color_pack_bpp(LK_PACK_RGBA8888) == 4, "RGBA8888 is 4 bytes/pixel");
    CHECK(lk_color_pack_bpp((lk_color_pack_t)7) == 0,
          "an unknown packing has 0 bytes/pixel");
    CHECK(lk_color_pack_bytes(LK_PACK_RGB222, LK_COLOR_W, LK_COLOR_H) ==
              (size_t)LK_COLOR_FB_BYTES,
          "computed RGB222 bytes == the deprecated LK_COLOR_FB_BYTES alias");
    CHECK(lk_color_pack_bytes(LK_PACK_RGB222, LK_COLOR_W, LK_COLOR_H) == 57600u,
          "one 240x240 RGB222 destination frame is 57,600 B");
    CHECK(lk_color_pack_bytes(LK_PACK_RGB565, LK_COLOR_W, LK_COLOR_H) ==
              115200u,
          "one 240x240 RGB565 destination frame is 115,200 B");
    CHECK(lk_color_pack_bytes(LK_PACK_RGBA8888, LK_COLOR_W, LK_COLOR_H) ==
              230400u,
          "one 240x240 RGBA8888 destination frame is 230,400 B");
    CHECK(lk_color_pack_bytes((lk_color_pack_t)7, LK_COLOR_W, LK_COLOR_H) == 0u,
          "an unknown packing has no destination size");
    CHECK(lk_color_pack_bytes(LK_PACK_RGBA8888, 0, LK_COLOR_H) == 0u &&
              lk_color_pack_bytes(LK_PACK_RGBA8888, LK_COLOR_W, -1) == 0u,
          "non-positive dimensions need no destination bytes");

    /* 6a-bis. The pure packer: declared byte order, and RGB222 is exactly the
     * canonical lk_color_quant_px arithmetic (no rounding drift). */
    {
      static const uint8_t white_px[3] = {255, 255, 255};
      static const uint8_t red_px[3] = {255, 0, 0};
      static const uint8_t blue_px[3] = {0, 0, 255};
      uint8_t d[4];
      int bad = 0;
      CHECK(lk_color_pack_px(LK_PACK_RGB222, d, white_px, 0, 0) == 1u &&
                d[0] == 0x3F,
            "RGB222 packer: white is 0x3F");
      CHECK(lk_color_pack_px(LK_PACK_RGB222, d, red_px, 0, 0) == 1u &&
                d[0] == 0x30,
            "RGB222 packer: red is 0x30");
      CHECK(lk_color_pack_px(LK_PACK_RGB222, d, blue_px, 0, 0) == 1u &&
                d[0] == 0x03,
            "RGB222 packer: blue is 0x03");
      for (int v = 0; v < 256; v++) {
        uint8_t px[3];
        px[0] = (uint8_t)v;
        px[1] = (uint8_t)(255 - v);
        px[2] = (uint8_t)((v * 7) & 0xFF);
        for (int y = 0; y < 4; y++) {
          for (int x = 0; x < 4; x++) {
            (void)lk_color_pack_px(LK_PACK_RGB222, d, px, (size_t)x,
                                   (size_t)y);
            if (d[0] != lk_color_quant_px(px[0], px[1], px[2], x, y, 0))
              bad++;
          }
        }
      }
      CHECK(bad == 0,
            "RGB222 packer == lk_color_quant_px(dither=0) for 256x16 inputs");
      /* RGB565: one little-endian word rrrrrggggggbbbbb (low byte first). */
      CHECK(lk_color_pack_px(LK_PACK_RGB565, d, white_px, 0, 0) == 2u &&
                d[0] == 0xFF && d[1] == 0xFF,
            "RGB565 packer: white is word 0xFFFF");
      CHECK(lk_color_pack_px(LK_PACK_RGB565, d, red_px, 0, 0) == 2u &&
                d[0] == 0x00 && d[1] == 0xF8,
            "RGB565 packer: red is word 0xF800, little-endian");
      CHECK(lk_color_pack_px(LK_PACK_RGB565, d, blue_px, 0, 0) == 2u &&
                d[0] == 0x1F && d[1] == 0x00,
            "RGB565 packer: blue is word 0x001F, little-endian");
      {
        static const uint8_t mid_px[3] = {170, 170, 255};
        /* At (0,0) the phases give thresholds 0x00/0x1c/0x91: red 170
         * rounds down to 20, green/blue are exact levels 42/31. */
        CHECK(lk_color_pack_px(LK_PACK_RGB565, d, mid_px, 0, 0) == 2u &&
                  d[0] == 0x5F && d[1] == 0xA5,
              "RGB565 packer: (170,170,255) is word 0xA55F");
      }
      /* RGBA8888: R, G, B, alpha 255 in memory order. */
      CHECK(lk_color_pack_px(LK_PACK_RGBA8888, d, red_px, 0, 0) == 4u &&
                d[0] == 255 && d[1] == 0 && d[2] == 0 && d[3] == 255,
            "RGBA8888 packer: R,G,B,255 in memory order");
      d[0] = d[1] = d[2] = d[3] = 0xA5;
      CHECK(lk_color_pack_px((lk_color_pack_t)7, d, white_px, 0, 0) == 0u &&
                d[0] == 0xA5 && d[3] == 0xA5,
            "an unknown packing writes no destination bytes");
    }

    /* 6b. RGB222 parity: for EVERY committed scene, packing the rendered work
     * buffer through c_quantize_to must be byte-identical to the frame
     * c_quantize_frame produced — the refactor is output-neutral, and a
     * canvas with no framebuffer renders and packs the same frame. */
    for (int i = 0; i < scene_color_total; i++) {
      gfx_stats s;
      lk_ccanvas c;
      int dith = scene_color_dither_at(i);
      int same = 1;
      scene_color_render(i, g_work, g_fb, &s);
      for (int k = 0; k < LK_COLOR_WORK_BYTES; k++)
        g_work2[k] = g_work[k];
      c_init(&c, g_work2, 0, LK_COLOR_W, LK_COLOR_H); /* no fb at all */
      CHECK(c.fb == 0, "a caller may init a canvas with no framebuffer");
      c_quantize_to(&c, LK_PACK_RGB222, dst222, LK_COLOR_STRIDE, dith);
      for (size_t k = 0; k < n222; k++) {
        if (dst222[k] != g_fb[k]) {
          same = 0;
          break;
        }
      }
      if (!same) {
        printf("CHECK FAILED: RGB222 parity %s\n", scene_color_names[i]);
        g_failures++;
      }
    }

    /* 6c. RGB565 golden (`chart64`) + a scene pixel round-trip. */
    {
      gfx_stats s;
      lk_ccanvas c;
      int idx = scene_color_index("chart64");
      uint64_t h;
      scene_color_render(idx, g_work, g_fb, &s);
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      c_quantize_to(&c, LK_PACK_RGB565, dst565, (size_t)LK_COLOR_STRIDE * 2u,
                    scene_color_dither_at(idx));
      h = gfx_hash_frame(dst565, n565);
      printf("PACK chart64 rgb565=0x%016llx\n", (unsigned long long)h);
      CHECK(h == GOLDEN_RGB565_CHART64, "committed RGB565 golden (chart64)");
      {
        /* chart chip (3,3) is RGB222 0x1B = (85, 170, 255) in work. At
         * (105,105) the tile gives channel thresholds 0x03/0x4e/0xa0; the
         * scaled quantiser snaps (10,42,31), so the word is 0x555F, low byte
         * first — the same word the old truncating packer produced here. */
        size_t off = ((size_t)105 * LK_COLOR_W + 105u) * 2u;
        unsigned word =
            (unsigned)dst565[off] | ((unsigned)dst565[off + 1] << 8);
        CHECK(word == 0x555Fu,
              "chart chip (3,3) round-trips to RGB565 word 0x555F");
      }
      /* The whole frame, not one pixel: an independent walk of the same
       * blue-noise policy scaled to 5/6/5 bits over the work buffer. */
      {
        static const unsigned px_ph[3] = {0u, 11u, 21u};
        static const unsigned py_ph[3] = {0u, 13u, 25u};
        int bad = 0;
        for (int y = 0; y < LK_COLOR_H; y++) {
          for (int x = 0; x < LK_COLOR_W; x++) {
            size_t p = (size_t)y * LK_COLOR_W + (size_t)x;
            unsigned want = 0u;
            if (lk_color_visible(x, y)) {
              const uint8_t *px = g_work + p * 3u;
              unsigned t[3];
              for (unsigned ch = 0; ch < 3u; ch++)
                t[ch] = g_gyrfalcon_blue_noise_32x32[
                    ((((unsigned)y + py_ph[ch]) & 31u) * 32u) +
                    (((unsigned)x + px_ph[ch]) & 31u)];
              want = (tc_qlevel(px[0], 32u, t[0]) << 11) |
                     (tc_qlevel(px[1], 64u, t[1]) << 5) |
                     tc_qlevel(px[2], 32u, t[2]);
            }
            if (((unsigned)dst565[p * 2u] |
                 ((unsigned)dst565[p * 2u + 1u] << 8)) != want)
              bad++;
          }
        }
        CHECK(bad == 0,
              "every RGB565 word follows the shared blue-noise policy (or 0)");
      }
    }

    /* 6d. RGBA8888 golden (`home`) + the alpha/RGB contract. */
    {
      gfx_stats s;
      lk_ccanvas c;
      int idx = scene_color_index("home");
      uint64_t h;
      int bad = 0;
      scene_color_render(idx, g_work, g_fb, &s);
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      c_quantize_to(&c, LK_PACK_RGBA8888, dst888, (size_t)LK_COLOR_STRIDE * 4u,
                    scene_color_dither_at(idx));
      h = gfx_hash_frame(dst888, n888);
      printf("PACK home rgba8888=0x%016llx\n", (unsigned long long)h);
      CHECK(h == GOLDEN_RGBA8888_HOME, "committed RGBA8888 golden (home)");
      /* Inside the aperture: alpha is always 255 and RGB is the working pixel
       * verbatim (the packing adds no quantisation). */
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *px;
          const uint8_t *q;
          if (!lk_color_visible(x, y))
            continue;
          px = g_work + ((size_t)y * LK_COLOR_W + (size_t)x) * 3u;
          q = dst888 + ((size_t)y * LK_COLOR_W + (size_t)x) * 4u;
          if (q[0] != px[0] || q[1] != px[1] || q[2] != px[2] || q[3] != 255u)
            bad++;
        }
      }
      CHECK(bad == 0,
            "RGBA8888 is work RGB verbatim with alpha 255 inside the aperture");
    }

    /* 6d-bis. The wire flag is frozen: it changes no packing at all. The
     * blue-noise policy still moves in-between values by position, proved in
     * section 1 with a known tile byte. */
    {
      lk_ccanvas c;
      int same565 = 1, same222 = 1;
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      c_quantize_to(&c, LK_PACK_RGB565, dst565, (size_t)LK_COLOR_STRIDE * 2u, 0);
      c_quantize_to(&c, LK_PACK_RGB565, dst888, (size_t)LK_COLOR_STRIDE * 2u, 1);
      for (size_t k = 0; k < n565; k++) {
        if (dst565[k] != dst888[k]) {
          same565 = 0;
          break;
        }
      }
      c_quantize_to(&c, LK_PACK_RGB222, dst222, LK_COLOR_STRIDE, 0);
      for (size_t k = 0; k < n222; k++)
        dst888[k] = dst222[k];
      c_quantize_to(&c, LK_PACK_RGB222, dst222, LK_COLOR_STRIDE, 1);
      for (size_t k = 0; k < n222; k++) {
        if (dst888[k] != dst222[k]) {
          same222 = 0;
          break;
        }
      }
      CHECK(same565, "dither=0 and dither=1 produce the same RGB565 frame");
      CHECK(same222, "dither=0 and dither=1 produce the same RGB222 frame");
    }

    /* 6e. Aperture-outside zeroing in every packing's own width. The work
     * buffer is maximum garbage and draws nothing, so only the writer can
     * define those bytes. */
    {
      lk_ccanvas c;
      int out222 = 0, out565 = 0, out888 = 0;
      for (int k = 0; k < LK_COLOR_WORK_BYTES; k++)
        g_work[k] = 0xFF;
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      for (size_t k = 0; k < n222; k++)
        dst222[k] = 0xAA;
      for (size_t k = 0; k < n565; k++)
        dst565[k] = 0xAA;
      for (size_t k = 0; k < n888; k++)
        dst888[k] = 0xAA;
      c_quantize_to(&c, LK_PACK_RGB222, dst222, LK_COLOR_STRIDE, 1);
      c_quantize_to(&c, LK_PACK_RGB565, dst565, (size_t)LK_COLOR_STRIDE * 2u, 1);
      c_quantize_to(&c, LK_PACK_RGBA8888, dst888, (size_t)LK_COLOR_STRIDE * 4u,
                    1);
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          size_t p;
          if (lk_color_visible(x, y))
            continue;
          p = (size_t)y * LK_COLOR_W + (size_t)x;
          if (dst222[p] != 0u)
            out222++;
          if (dst565[p * 2u] != 0u || dst565[p * 2u + 1u] != 0u)
            out565++;
          if (dst888[p * 4u] != 0u || dst888[p * 4u + 1u] != 0u ||
              dst888[p * 4u + 2u] != 0u || dst888[p * 4u + 3u] != 0u)
            out888++;
        }
      }
      CHECK(out222 == 0, "RGB222 zeroes every aperture-outside byte");
      CHECK(out565 == 0, "RGB565 zeroes both aperture-outside bytes per pixel");
      CHECK(out888 == 0, "RGBA8888 zeroes all four aperture-outside bytes");
      {
        size_t ctr = (size_t)120 * LK_COLOR_W + 120u;
        unsigned w565 = (unsigned)dst565[ctr * 2u] |
                        ((unsigned)dst565[ctr * 2u + 1u] << 8);
        CHECK(dst222[ctr] == 0x3F, "RGB222 centre still quantised from work");
        CHECK(w565 == 0xFFFFu, "RGB565 centre still packed from work");
        CHECK(dst888[ctr * 4u] == 255u && dst888[ctr * 4u + 3u] == 255u,
              "RGBA8888 centre still packed from work");
      }
    }

    /* 6f. The canonical de-welded path: draw with no framebuffer member,
     * pack into a caller buffer, and match the fb-carrying render byte for
     * byte — including the cost record, because work is the only pixel
     * source. c_quantize_frame on such a canvas is a no-op, not a crash. */
    {
      gfx_stats s;
      lk_ccanvas c;
      int idx = scene_color_index("home");
      int untouched = 1, same = 1;
      scene_color_render(idx, g_work, g_fb, &s); /* reference frame */
      scene_color_draw_nofb(idx, g_work2, &c);
      CHECK(c.fb == 0, "the fb-less canvas carries no framebuffer");
      for (size_t k = 0; k < n222; k++)
        dst222[k] = 0xCC;
      c_quantize_frame(&c, 1); /* must not touch dst222 or crash */
      for (size_t k = 0; k < n222; k++) {
        if (dst222[k] != 0xCC) {
          untouched = 0;
          break;
        }
      }
      CHECK(untouched, "c_quantize_frame with fb == NULL writes nothing");
      c_quantize_to(&c, LK_PACK_RGB222, dst222, LK_COLOR_STRIDE,
                    scene_color_dither_at(idx));
      for (size_t k = 0; k < n222; k++) {
        if (dst222[k] != g_fb[k]) {
          same = 0;
          break;
        }
      }
      CHECK(same, "fb-less render + c_quantize_to == the fb-carrying frame");
      CHECK(c.gfx_ops == s.gfx_ops && c.touched_pixels == s.touched_pixels &&
                c_dirty_lines(&c) == s.dirty_lines,
            "fb-less render reports the same gfx_ops/touched/dirty record");
    }

    /* 6f-bis. `dst_stride` is a row pitch, not an assumption: the padding of
     * a wider surface stays untouched and every pixel lands at
     * y*stride + x*bpp. */
    {
      enum { PAD = 8, PSTRIDE = LK_COLOR_W * 2 + PAD };
      static uint8_t padded[LK_COLOR_H * PSTRIDE];
      lk_ccanvas c;
      int ok = 1;
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      c_quantize_to(&c, LK_PACK_RGB565, dst565, (size_t)LK_COLOR_STRIDE * 2u, 1);
      for (size_t k = 0; k < sizeof(padded); k++)
        padded[k] = 0xEE;
      c_quantize_to(&c, LK_PACK_RGB565, padded, (size_t)PSTRIDE, 1);
      for (int y = 0; y < LK_COLOR_H; y++) {
        const uint8_t *prow = padded + (size_t)y * PSTRIDE;
        for (int x = 0; x < LK_COLOR_W; x++) {
          size_t q = ((size_t)y * LK_COLOR_W + (size_t)x) * 2u;
          if (prow[x * 2] != dst565[q] || prow[x * 2 + 1] != dst565[q + 1])
            ok = 0;
        }
        for (int k = LK_COLOR_W * 2; k < PSTRIDE; k++) {
          if (prow[k] != 0xEE)
            ok = 0;
        }
      }
      CHECK(ok,
            "dst_stride is honoured: pixels at y*stride, padding untouched");
    }

    /* 6g. Degenerate writer inputs: NULL canvas, NULL dst, unknown packing —
     * none of them may write or crash. */
    {
      lk_ccanvas c;
      int intact = 1;
      c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H);
      for (size_t k = 0; k < n565; k++)
        dst565[k] = 0xAA;
      c_quantize_to(0, LK_PACK_RGB565, dst565, (size_t)LK_COLOR_STRIDE * 2u, 1);
      c_quantize_to(&c, LK_PACK_RGB565, 0, (size_t)LK_COLOR_STRIDE * 2u, 1);
      c_quantize_to(&c, (lk_color_pack_t)7, dst565,
                    (size_t)LK_COLOR_STRIDE * 2u, 1);
      c_quantize_frame(0, 1);
      for (size_t k = 0; k < n565; k++) {
        if (dst565[k] != 0xAA) {
          intact = 0;
          break;
        }
      }
      CHECK(intact, "NULL canvas / NULL dst / unknown packing write nothing");
    }
  }

  /* 7. The output-side palette LUT (c_quantize_frame_lut), the CLUT stage.
   * It is a pure remap of the packed byte applied after the exact pack, so it
   * must be PROVABLY neutral: identity has to reproduce c_quantize_frame byte
   * for byte on every committed scene. The blocks are ordered by what they
   * protect — identity equivalence, exhaustive code coverage, the two masks, a
   * remap with teeth, then the NULL/degenerate contracts. */
  {
    static uint8_t ref[LK_COLOR_FB_BYTES];
    static uint8_t lut_id[64], lut_swap[64], lut_inv[64], lut_ff[64],
        lut_hi[64];
    int id_eq = 0, codes_seen = 0, remap_bites = 0, res_kept = 0;

    for (int k = 0; k < 64; k++) {
      int r = (k >> 4) & 3, g = (k >> 2) & 3, b = k & 3;
      lut_id[k] = (uint8_t)k;                        /* identity */
      lut_swap[k] = (uint8_t)((b << 4) | (g << 2) | r); /* R<->B swap */
      lut_inv[k] = (uint8_t)(0x3F ^ k);              /* per-channel invert */
      lut_ff[k] = 0xFFu;                             /* high bits set */
      lut_hi[k] = (uint8_t)(0xC0u | (unsigned)k);    /* 11 high bits set */
    }

    /* 7a. IDENTITY EQUIVALENCE (the load-bearing gate): for every committed
     * golden scene, an identity table must produce a frame byte-identical to
     * c_quantize_frame. Both sides run the SAME work buffer (the fb-less
     * render, copied), so a single control byte is visible. The destination is
     * zeroed first: with the reserved field (bits 7..6) at zero — which is what
     * every frame this engine writes carries — identity is the plain pack. The
     * exact-pack scene ties the result back to the committed hash itself. */
    for (int i = 0; i < scene_color_total; i++) {
      lk_ccanvas c;
      int same = 1;
      scene_color_draw_nofb(i, g_work, &c); /* draw only: fb == NULL */
      for (int k = 0; k < LK_COLOR_WORK_BYTES; k++)
        g_work2[k] = g_work[k];
      c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
      c_quantize_frame(&c, 0); /* reference: the plain writer */
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        ref[k] = g_fb[k];
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        g_fb2[k] = 0u; /* reserved bits 7..6 start at zero */
      c_init(&c, g_work2, g_fb2, LK_COLOR_W, LK_COLOR_H);
      c_quantize_frame_lut(&c, lut_id);
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
        if (ref[k] != g_fb2[k]) {
          same = 0;
          break;
        }
      }
      if (!same) {
        printf("CHECK FAILED: LUT identity %s\n", scene_color_names[i]);
        g_failures++;
      } else {
        id_eq++;
      }
      /* The dither-free golden (chart64) is the only scene whose committed
       * hash IS an exact pack, so identity must reproduce it verbatim. */
      if (scene_color_dither_at(i) == 0)
        CHECK(gfx_hash_frame(ref, LK_COLOR_FB_BYTES) == GOLDEN_CHART64,
              "identity LUT reproduces the exact-pack golden hash");
    }
    CHECK(id_eq == scene_color_total,
          "identity LUT == c_quantize_frame for every committed scene");

    /* 7b. EXHAUSTIVE CODE COVERAGE. Every visible pixel carries code
     * (x + y) & 63 at its exact RGB222 level, so one row walks all 64 codes
     * and the frame walks them repeatedly. The expected byte is computed here
     * from the CHANNELS (channel/85), never from the table under test. */
    {
      lk_ccanvas c;
      uint64_t seen = 0;
      int bad_exact = 0, bad_swap = 0, outside = 0;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          unsigned code = (unsigned)((x + y) & 63);
          p[0] = (uint8_t)(((code >> 4) & 3u) * 85u);
          p[1] = (uint8_t)(((code >> 2) & 3u) * 85u);
          p[2] = (uint8_t)((code & 3u) * 85u);
        }
      }
      c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
      c_quantize_frame(&c, 0); /* the exact pack, for the reachability check */
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        ref[k] = g_fb[k];
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        g_fb[k] = 0u; /* reserved bits 7..6 at zero: pure colour remap */
      c_quantize_frame_lut(&c, lut_swap);
      CHECK(c.gfx_ops == 0 && c.touched_pixels == 0,
            "the LUT stage is a writer, not a draw call");
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
          unsigned rq, gq, bq, code, want;
          if (!lk_color_visible(x, y)) {
            if (g_fb[q] != 0u || ref[q] != 0u)
              outside++;
            continue;
          }
          rq = p[0] / 85u;
          gq = p[1] / 85u;
          bq = p[2] / 85u;
          code = (rq << 4) | (gq << 2) | bq;
          seen |= (uint64_t)1u << code;
          if (ref[q] != (uint8_t)code)
            bad_exact++; /* exact levels must snap to their own code */
          want = (bq << 4) | (gq << 2) | rq; /* R<->B swap, from channels */
          if (g_fb[q] != (uint8_t)want)
            bad_swap++;
        }
      }
      for (int k = 0; k < 64; k++)
        codes_seen += (int)((seen >> (unsigned)k) & 1u);
      CHECK(codes_seen == 64, "all 64 RGB222 codes are reachable");
      CHECK(bad_exact == 0,
            "every visible pixel quantises to its exact 6-bit code");
      CHECK(bad_swap == 0,
            "each code maps to exactly its table entry (R<->B swap)");
      CHECK(outside == 0,
            "a table entry cannot touch an aperture-outside byte");

      /* 7c. THE TABLE IS COLOUR ONLY: an entry with bits 6..7 set can never
       * inject them into the 6-bit colour field (0xFF lands as 0x3F, 0xC0|i
       * lands as i). With the reserved field at zero — as it is in every frame
       * this engine writes — that leaves the whole byte at or below 0x3F. */
      c_quantize_frame_lut(&c, lut_ff);
      {
        int hi_bits = 0, not_full = 0, lit_outside = 0;
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
          if ((g_fb[k] & 0xC0u) != 0u)
            hi_bits++;
        }
        for (int y = 0; y < LK_COLOR_H; y++) {
          for (int x = 0; x < LK_COLOR_W; x++) {
            uint8_t b = g_fb[(size_t)y * LK_COLOR_STRIDE + (size_t)x];
            if (!lk_color_visible(x, y)) {
              if (b != 0u)
                lit_outside++;
            } else if (b != 0x3Fu) {
              not_full++;
            }
          }
        }
        CHECK(hi_bits == 0,
              "a 0xFF entry injects no bits above the 6-bit colour code");
        CHECK(not_full == 0, "an all-0xFF table maps every code to 0x3F");
        CHECK(lit_outside == 0,
              "code 0's entry cannot light the aperture border");
      }
      c_quantize_frame_lut(&c, lut_hi);
      {
        int diff = 0;
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
          if (g_fb[k] != ref[k])
            diff++;
        }
        CHECK(diff == 0,
              "an entry's bits 6..7 are masked off (0xC0|i == i)");
      }

      /* 7d. A REMAP THAT BITES, with no help from the table: the invert table
       * must turn every visible byte into its 6-bit complement and leave the
       * aperture-outside zeros alone. */
      c_quantize_frame_lut(&c, lut_inv);
      {
        int diff = 0, wrong = 0;
        for (int y = 0; y < LK_COLOR_H; y++) {
          for (int x = 0; x < LK_COLOR_W; x++) {
            size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
            uint8_t want = lk_color_visible(x, y)
                               ? (uint8_t)(0x3Fu ^ ref[q])
                               : 0u;
            if (g_fb[q] != want)
              wrong++;
            if (g_fb[q] != ref[q])
              diff++;
          }
        }
        remap_bites = diff;
        CHECK(wrong == 0, "the invert table complements exactly its pixels");
        CHECK(diff > 0, "a non-identity table changes the frame");
      }
      /* …and the stage is stateless: running it twice re-packs from `work`
       * rather than compounding the remap in place. */
      c_quantize_frame_lut(&c, lut_swap);
      c_quantize_frame_lut(&c, lut_swap);
      {
        int again = 0;
        for (int y = 0; y < LK_COLOR_H; y++) {
          for (int x = 0; x < LK_COLOR_W; x++) {
            const uint8_t *p =
                g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
            uint8_t want = 0u;
            if (lk_color_visible(x, y))
              want = (uint8_t)(((p[2] / 85u) << 4) |
                               (((p[1] / 85u) << 2)) | (p[0] / 85u));
            if (g_fb[(size_t)y * LK_COLOR_STRIDE + (size_t)x] != want)
              again++;
          }
        }
        CHECK(again == 0, "the table is not retained: a second call re-packs");
      }
    }

    /* 7e. THE RESERVED FIELD (bits 7..6). The packed byte is not fully spoken
     * for: bits 5..0 are the colour code and bits 7..6 are a reserved per-pixel
     * field (candidate: a temporal-dither phase) that this engine does not use
     * yet. Construct a destination that ALREADY carries the field, then prove
     * the stage remaps the low 6 bits through the table and hands 7..6 back
     * unchanged — and that an entry's own high bits stay masked, so the field
     * remains the caller's to define. */
    {
      lk_ccanvas c;
      int bad_id = 0, bad_swap = 0, bad_hi = 0, bad_one = 0, bad_out = 0;
      int checked = 0;
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          unsigned code = (unsigned)((x + y) & 63);
          p[0] = (uint8_t)(((code >> 4) & 3u) * 85u);
          p[1] = (uint8_t)(((code >> 2) & 3u) * 85u);
          p[2] = (uint8_t)((code & 3u) * 85u);
        }
      }
      c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
      /* Seed the field. Nothing in the engine writes these bits today, so the
       * test puts them there itself — exactly the caller this contract is for. */
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        g_fb[k] = 0xC0u;
      c_quantize_frame_lut(&c, lut_id); /* identity on the colour code */
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
          unsigned code;
          if (!lk_color_visible(x, y)) {
            if (g_fb[q] != 0u)
              bad_out++; /* no panel pixel, so no field to keep */
            continue;
          }
          code = ((p[0] / 85u) << 4) | ((p[1] / 85u) << 2) | (p[2] / 85u);
          checked++;
          if (g_fb[q] != (uint8_t)(0xC0u | code))
            bad_id++;
        }
      }
      CHECK(checked == 45223,
            "the reserved-field case covers the whole aperture");
      CHECK(bad_id == 0,
            "identity: (lut[v & 0x3f] & 0x3f) | (v & 0xc0) keeps bits 7..6");
      CHECK(bad_out == 0,
            "the reserved field is not invented outside the aperture");

      /* A non-identity table changes the low 6 bits and nothing else. */
      c_quantize_frame_lut(&c, lut_swap);
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
          unsigned rq, gq, bq;
          if (!lk_color_visible(x, y))
            continue;
          rq = p[0] / 85u;
          gq = p[1] / 85u;
          bq = p[2] / 85u;
          if (g_fb[q] != (uint8_t)(0xC0u | (bq << 4) | (gq << 2) | rq))
            bad_swap++;
        }
      }
      CHECK(bad_swap == 0,
            "a swap under a reserved field moves the low 6 bits only");

      /* An entry is colour only: 0xC0|i masks to i, and the caller's 0xC0
       * survives untouched by the table. */
      c_quantize_frame_lut(&c, lut_hi);
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
          unsigned code;
          if (!lk_color_visible(x, y))
            continue;
          code = ((p[0] / 85u) << 4) | ((p[1] / 85u) << 2) | (p[2] / 85u);
          if (g_fb[q] != (uint8_t)(0xC0u | code))
            bad_hi++;
        }
      }
      CHECK(bad_hi == 0,
            "an entry's high bits never land in the reserved field");

      /* One reserved bit at a time, so a half-preserved field cannot pass. */
      for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
        g_fb[k] = 0x40u;
      c_quantize_frame_lut(&c, lut_id);
      for (int y = 0; y < LK_COLOR_H; y++) {
        for (int x = 0; x < LK_COLOR_W; x++) {
          const uint8_t *p =
              g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
          size_t q = (size_t)y * LK_COLOR_STRIDE + (size_t)x;
          unsigned code;
          if (!lk_color_visible(x, y))
            continue;
          code = ((p[0] / 85u) << 4) | ((p[1] / 85u) << 2) | (p[2] / 85u);
          if (g_fb[q] != (uint8_t)(0x40u | code))
            bad_one++;
        }
      }
      CHECK(bad_one == 0, "bit 6 alone also survives the pack");
      res_kept = (bad_id == 0 && bad_swap == 0 && bad_hi == 0 &&
                  bad_one == 0 && bad_out == 0);
    }

    /* 7f. `lut == NULL` IS the plain writer: byte-identical to
     * c_quantize_frame for every committed scene, and the degenerate shapes
     * (NULL canvas, canvas with no fb) stay no-ops. */
    {
      int null_eq = 0, untouched = 1;
      for (int i = 0; i < scene_color_total; i++) {
        lk_ccanvas c;
        int same = 1;
        scene_color_draw_nofb(i, g_work, &c);
        for (int k = 0; k < LK_COLOR_WORK_BYTES; k++)
          g_work2[k] = g_work[k];
        c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
        c_quantize_frame(&c, 0);
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
          ref[k] = g_fb[k];
        c_init(&c, g_work2, g_fb2, LK_COLOR_W, LK_COLOR_H);
        c_quantize_frame_lut(&c, 0);
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
          if (ref[k] != g_fb2[k]) {
            same = 0;
            break;
          }
        }
        CHECK(same, "lut == NULL equals the no-LUT output");
        null_eq += same;
      }
      CHECK(null_eq == scene_color_total,
            "lut == NULL == c_quantize_frame for every scene");

      {
        lk_ccanvas c;
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++)
          g_fb[k] = 0xA5u;
        c_init(&c, g_work, 0, LK_COLOR_W, LK_COLOR_H); /* no fb at all */
        c_quantize_frame_lut(&c, lut_swap);
        for (int k = 0; k < LK_COLOR_FB_BYTES; k++) {
          if (g_fb[k] != 0xA5u)
            untouched = 0;
        }
        CHECK(untouched, "a canvas with fb == NULL remaps nothing");
        c_quantize_frame_lut(0, lut_swap); /* NULL canvas: no-op, no crash */
        c_quantize_frame_lut(&c, 0);       /* neither table nor fb */
      }
    }

    printf("CLUT scenes=%d identity-eq=%d codes=%d remap-bites=%d "
           "reserved-field=%s\n",
           scene_color_total, id_eq, codes_seen, remap_bites,
           res_kept ? "ok" : "FAILED");
  }

  if (g_failures != 0) {
    printf("FAILURES: %d\n", g_failures);
    return 1;
  }
  printf("OK %d cscenes\n", scene_color_total);
  return 0;
}
