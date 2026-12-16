/* scenes_color.c — the V1 colour golden scenes (KIN_SPEC O14).
 *
 * No RNG, no clock: a scene is a pure function of the panel geometry, so its
 * RGB222 hash is stable across runs and hosts. The scenes cover the surface:
 * the 64-chip chart, a paletted blit, recoloured text, ordered-dither
 * gradients, a composite home frame, the engine's CD face — and one scene per
 * drawing verb the colour path used to lack: lines, a rect outline, rings and
 * arcs, raw points (including a c_get round-trip), and pattern fills.
 *
 * The six original scenes come FIRST and their committed hashes are the ones
 * that were always there: the new verbs are additions, so an existing golden
 * moving means an existing verb changed behaviour.
 *
 * Each scene zeroes `work` (black) and `fb`, draws into the working buffer,
 * then runs the single frame writer `c_quantize_frame` (the chart uses exact
 * levels so every chip stays flat; the rest use the same blue-noise policy).
 * Corner pixels stay black: they sit outside the round aperture, and
 * c_quantize_frame writes 0 there unconditionally. */
#include "scenes_color.h"

/* ---- shared assets ---- */

static lk_rgba c_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  lk_rgba o;
  o.r = r;
  o.g = g;
  o.b = b;
  o.a = a;
  return o;
}

/* 2-bpp 32x32 source: index = (x/16) + 2*(y/16) (four quadrants 0..3). */
static uint8_t pal_src_2bpp(int x, int y) {
  return (uint8_t)(((x >> 4) & 1) | (((y >> 4) & 1) << 1));
}

static void build_pal_src(uint8_t *bits, int w, int h, int bpp) {
  int stride = (w * bpp + 7) / 8;
  for (int i = 0; i < stride * h; i++)
    bits[i] = 0;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      int idx = (bpp == 2) ? pal_src_2bpp(x, y) : ((x + y) & 1);
      int bitpos = x * bpp;
      int shift = 8 - (bitpos & 7) - bpp;
      bits[y * stride + (bitpos >> 3)] =
          (uint8_t)(bits[y * stride + (bitpos >> 3)] |
                    (uint8_t)((idx << shift) & 0xFF));
    }
  }
}

/* 16x16 play-triangle stencil, 1-bpp MSB-first, for the home icon. */
static void build_play_bits(uint8_t *bits) {
  for (int i = 0; i < 32; i++)
    bits[i] = 0;
  for (int y = 0; y < 16; y++) {
    int w = 2 + (y * 10) / 15; /* 2..12 px wide */
    for (int x = 2; x < 2 + w; x++)
      bits[y * 2 + (x >> 3)] |= (uint8_t)(0x80u >> (x & 7));
  }
}

/* ---- scenes ---- */

static void scene_chart64(lk_ccanvas *c) {
  /* 8x8 chips of 30x30 (8*30 = 240): index -> (r, g, b) counts blue
   * fastest, so adjacent chips step one blue level. */
  for (int idx = 0; idx < 64; idx++) {
    uint8_t r = (uint8_t)((idx >> 4) & 3);
    uint8_t g = (uint8_t)((idx >> 2) & 3);
    uint8_t b = (uint8_t)(idx & 3);
    int col = idx & 7, row = (idx >> 3) & 7;
    lk_rgba fg = lk_rgba_from222(lk_rgb222_pack(r, g, b), 255);
    c_rect(c, col * 30, row * 30, 30, 30, lk_cpaint_solid(fg));
  }
}

static const lk_rgba pal4[4] = {
    {255, 0, 0, 255},
    {0, 255, 0, 255},
    {0, 0, 255, 255},
    {255, 255, 255, 255},
};

static const lk_rgba pal2[2] = {
    {255, 255, 0, 255},
    {0, 0, 0, 0},
};

static void scene_pal_blit(lk_ccanvas *c) {
  static uint8_t src2[256]; /* 32x32 2-bpp: stride 8, 256 bytes */
  static uint8_t src1[32];  /* 16x16 1-bpp: stride 2, 32 bytes */
  lk_cpaint p4, p1;
  build_pal_src(src2, 32, 32, 2);
  build_pal_src(src1, 16, 16, 1);
  p4 = lk_cpaint_texel(pal4, 2, 0, 0);
  c_blit(c, 60, 60, 32, 32, src2, p4);
  /* 1-bpp checker through a transparent-black palette entry: only the
   * yellow cells composite (alpha 255), the rest skip the pixel. */
  p1 = lk_cpaint_texel(pal2, 1, 1, 1);
  c_blit(c, 140, 140, 16, 16, src1, p1);
}

static void scene_text_color(lk_ccanvas *c) {
  lk_rgba bg = c_rgba(16, 16, 32, 255);
  c_text(c, 60, 60, LK_FONT_6X8, "LeafOS", c_rgba(255, 64, 64, 255), bg, 0);
  c_text(c, 60, 80, LK_FONT_6X8, "Gyrfalcon", c_rgba(64, 255, 64, 255), bg, 0);
  c_text(c, 48, 110, LK_FONT_6X8, "240x240 RGB222", c_rgba(64, 64, 255, 255),
         c_rgba(255, 255, 0, 255), 1);
  /* Half-alpha overlay line: exercises source-over onto work. */
  c_text(c, 60, 140, LK_FONT_6X8, "overlay", c_rgba(255, 255, 255, 128), bg, 0);
}

static void scene_gradients(lk_ccanvas *c) {
  lk_rgba black = c_rgba(0, 0, 0, 255);
  c_rect(c, 0, 40, 240, 70,
         lk_cpaint_gradient(black, c_rgba(255, 0, 0, 255), 0));
  c_rect(c, 0, 130, 240, 70,
         lk_cpaint_gradient(black, c_rgba(0, 64, 255, 255), 1));
}

static void scene_home(lk_ccanvas *c) {
  static uint8_t play[32];
  lk_cpaint icon;
  /* Backdrop: dark slate -> deep blue vertical wash. */
  c_rect(
      c, 0, 0, 240, 240,
      lk_cpaint_gradient(c_rgba(10, 12, 24, 255), c_rgba(24, 32, 72, 255), 1));
  /* Album disc + hub ring. */
  c_disc(c, 120, 112, 62, lk_cpaint_solid(c_rgba(202, 196, 184, 255)));
  c_disc(c, 120, 112, 14, lk_cpaint_solid(c_rgba(20, 20, 28, 255)));
  /* Play icon, transparent background. */
  build_play_bits(play);
  {
    static const lk_rgba ipal[2] = {
        {32, 32, 40, 255},
        {255, 255, 255, 255},
    };
    icon = lk_cpaint_texel(ipal, 1, 1, 0);
    c_blit(c, 112, 104, 16, 16, play, icon);
  }
  c_text(c, 78, 190, LK_FONT_6X8, "LeafOS", c_rgba(255, 255, 255, 255),
         c_rgba(0, 0, 0, 255), 0);
  c_text(c, 84, 202, LK_FONT_6X8, "48kHz", c_rgba(150, 180, 255, 255),
         c_rgba(0, 0, 0, 255), 0);
}

static void scene_cd_disc(lk_ccanvas *c) {
  /* Dark slate wash, then the CD data-side face: three grating orders
   * (flags maxOrder = 3), groove shimmer on, wear 3, LOD FULL. Phase and
   * light are BAM16; gain 160 is ~1.25x. Pins the whole fixed-point path:
   * reciprocal LUT, Stam projection, Bruton bands, Fresnel coat. */
  c_rect(
      c, 0, 0, 240, 240,
      lk_cpaint_gradient(c_rgba(6, 8, 16, 255), c_rgba(18, 24, 44, 255), 1));
  c_cd_disc(c, 120, 120, 108, 20000, 9000, 160, 0x1F, 7);
}


/* ---- the added verbs: one scene each, appended after the six originals ---- */

static void scene_lines(lk_ccanvas *c) {
  /* Eight rays on a radius-112 octagon: the endpoints are exact so the
   * Bresenham tie-break shows up as a symmetric star. */
  static const int spokes[8][2] = {
      {120, 8},   {199, 41},  {232, 120}, {199, 199},
      {120, 232}, {41, 199},  {8, 120},   {41, 41},
  };
  c_rect(c, 0, 0, 240, 240, lk_cpaint_solid(c_rgba(8, 10, 20, 255)));
  for (int i = 0; i < 8; i++)
    c_line(c, 120, 120, spokes[i][0], spokes[i][1],
           lk_cpaint_solid(c_rgba(255, 216, 96, 255)));
  /* Both exact diagonals pin the tie-break (equal steps, both axes move). */
  c_line(c, 20, 20, 219, 219, lk_cpaint_solid(c_rgba(0, 200, 255, 255)));
  c_line(c, 20, 219, 219, 20, lk_cpaint_solid(c_rgba(255, 0, 200, 255)));
  /* A half-alpha horizontal: source-over on the line path. */
  c_line(c, 16, 120, 223, 120, lk_cpaint_solid(c_rgba(255, 255, 255, 128)));
  /* A pattern hatch: LK_CPATTERN through a verb that is not a box. */
  c_line(c, 12, 64, 227, 176,
         lk_cpaint_pattern(c_rgba(120, 255, 120, 255), LK_CPAT_CHECKER));
}

static void scene_outline(lk_ccanvas *c) {
  c_rect(c, 0, 0, 240, 240, lk_cpaint_solid(c_rgba(10, 10, 22, 255)));
  /* Three nested outlines walking the thickness ladder 1 -> 3 -> 5. */
  c_rect_outline(c, 24, 24, 192, 192, 1,
                 lk_cpaint_solid(c_rgba(255, 255, 255, 255)));
  c_rect_outline(c, 40, 40, 160, 160, 3,
                 lk_cpaint_gradient(c_rgba(255, 96, 0, 255),
                                    c_rgba(255, 224, 64, 255), 0));
  c_rect_outline(c, 62, 62, 116, 116, 5,
                 lk_cpaint_pattern(c_rgba(0, 220, 200, 255), LK_CPAT_HSTRIPE));
  /* Degenerate fold: t*2 >= w (or h) is a plain fill, not four bars. */
  c_rect_outline(c, 104, 104, 7, 32, 4,
                 lk_cpaint_solid(c_rgba(255, 64, 128, 255)));
  c_rect_outline(c, 116, 104, 32, 7, 4,
                 lk_cpaint_solid(c_rgba(128, 200, 255, 255)));
}

static void scene_rings(lk_ccanvas *c) {
  c_rect(c, 0, 0, 240, 240, lk_cpaint_solid(c_rgba(4, 6, 12, 255)));
  /* Radius ladder, thickness ladder: hairline, thin, medium, thick. */
  c_ring(c, 120, 120, 110, 1, lk_cpaint_solid(c_rgba(255, 255, 255, 255)));
  c_ring(c, 120, 120, 96, 2,
         lk_cpaint_gradient(c_rgba(0, 160, 255, 255), c_rgba(0, 255, 160, 255),
                            0));
  c_ring(c, 120, 120, 74, 6,
         lk_cpaint_solid(c_rgba(255, 176, 64, 255)));
  c_ring(c, 120, 120, 46, 3, lk_cpaint_pattern(c_rgba(200, 120, 255, 255),
                                               LK_CPAT_DOTS));
  /* A quarter arc (0 -> 90 BAM16 degrees) and the disc+ring rim pair: the
   * ring of radius r sits on the disc of radius r, no gap. */
  c_arc(c, 120, 120, 28, 3, 0, LK_TURN / 4,
        lk_cpaint_solid(c_rgba(0, 255, 255, 255)));
  c_disc(c, 74, 176, 16, lk_cpaint_solid(c_rgba(202, 196, 184, 255)));
  c_ring(c, 74, 176, 16, 2, lk_cpaint_solid(c_rgba(255, 0, 64, 255)));
}

static void scene_points(lk_ccanvas *c) {
  c_rect(c, 0, 0, 240, 240,
         lk_cpaint_gradient(c_rgba(6, 6, 14, 255), c_rgba(36, 44, 88, 255), 1));
  /* 48 deterministic points (two integer walks, no RNG), alpha 64..255, so a
   * point is a source-over sample and not a copy. */
  for (int i = 0; i < 48; i++) {
    int x = 40 + ((i * 37) % 160);
    int y = 40 + ((i * 59) % 160);
    uint8_t a = (uint8_t)(64 + (i & 3) * 64);
    c_point(c, x, y,
            c_rgba((uint8_t)(32 + (i * 41) % 224),
                   (uint8_t)(64 + (i * 23) % 192), 255, a));
  }
  /* The read side of the pixel pair: mirror a bright row 24 px down one
   * c_get -> c_point round trip at a time. */
  c_rect(c, 40, 96, 160, 1, lk_cpaint_solid(c_rgba(255, 255, 255, 255)));
  for (int x = 40; x < 200; x++)
    c_point(c, x, 120, c_get(c, x, 96));
}

static void scene_pattern(lk_ccanvas *c) {
  /* The 25% dot lattice as a backdrop, then every selector as a box fill and
   * a pattern outline, so all four residues are in the committed hash. */
  c_rect(c, 0, 0, 240, 240,
         lk_cpaint_pattern(c_rgba(22, 22, 34, 255), LK_CPAT_DOTS));
  c_rect(c, 30, 30, 80, 80,
         lk_cpaint_pattern(c_rgba(255, 120, 0, 255), LK_CPAT_CHECKER));
  c_rect(c, 130, 30, 80, 80,
         lk_cpaint_pattern(c_rgba(0, 200, 255, 255), LK_CPAT_HSTRIPE));
  c_rect(c, 30, 130, 80, 80,
         lk_cpaint_pattern(c_rgba(80, 255, 120, 255), LK_CPAT_VSTRIPE));
  c_rect_outline(c, 124, 124, 92, 92, 6,
                 lk_cpaint_pattern(c_rgba(255, 0, 128, 255), LK_CPAT_CHECKER));
  c_disc(c, 70, 170, 34,
         lk_cpaint_pattern(c_rgba(200, 200, 255, 160), LK_CPAT_CHECKER));
}

/* ---- registry ---- */

/* ORDER IS THE CONTRACT: the first six are the original committed goldens;
 * the added verbs append after them. The registry and the golden array in
 * tests/test_color.c are index-aligned and must grow together. */
const char *const scene_color_names[] = {
    "chart64",  "pal_blit", "text_color", "gradients",
    "home",     "cd_disc",  "lines",      "outline",
    "rings",    "points",   "pattern",
};

const int scene_color_total =
    (int)(sizeof(scene_color_names) / sizeof(scene_color_names[0]));

static void (*const scene_color_fns[])(lk_ccanvas *) = {
    scene_chart64,  scene_pal_blit, scene_text_color, scene_gradients,
    scene_home,     scene_cd_disc,  scene_lines,      scene_outline,
    scene_rings,    scene_points,   scene_pattern,
};

/* Compile-time registry coherence: names, draw fns and dither flags must be
 * one length. The golden array in tests/test_color.c is indexed by
 * scene_color_total, so growing one side only is exactly how an out-of-bounds
 * read gets in — these two assertions make that a build failure instead. */
_Static_assert(sizeof(scene_color_fns) / sizeof(scene_color_fns[0]) ==
                   sizeof(scene_color_names) / sizeof(scene_color_names[0]),
               "one draw fn per registered scene");

/* Per-scene frozen wire flag: the chart passes 0, the rest pass 1. It is
 * inert — every scene packs through the same blue-noise policy, and exact
 * levels still snap — see rgb222.c. */
static const int scene_color_dither[] = {0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

_Static_assert(sizeof(scene_color_dither) / sizeof(scene_color_dither[0]) ==
                   sizeof(scene_color_names) / sizeof(scene_color_names[0]),
               "one dither flag per registered scene");

void scene_color_render(int idx, uint8_t *work, uint8_t *fb,
                        gfx_stats *stats) {
  scene_color_render_state(idx, work, fb, stats, 0);
}

void scene_color_render_state(int idx, uint8_t *work, uint8_t *fb,
                              gfx_stats *stats, lk_ccanvas *out) {
  lk_ccanvas c;
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    fb[i] = 0;
  c_init(&c, work, fb, LK_COLOR_W, LK_COLOR_H);
  if (idx >= 0 && idx < scene_color_total)
    scene_color_fns[idx](&c);
  c_quantize_frame(&c, scene_color_dither[idx]);
  if (stats != 0)
    *stats = c_stats_get(&c);
  if (out != 0)
    *out = c;
}

int scene_color_dither_at(int idx) {
  if (idx < 0 || idx >= scene_color_total)
    return 0;
  return scene_color_dither[idx];
}

void scene_color_draw_nofb(int idx, uint8_t *work, lk_ccanvas *out) {
  lk_ccanvas c;
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    work[i] = 0;
  c_init(&c, work, 0, LK_COLOR_W, LK_COLOR_H);
  if (idx >= 0 && idx < scene_color_total)
    scene_color_fns[idx](&c);
  if (out != 0)
    *out = c;
}

int scene_color_index(const char *name) {
  for (int i = 0; i < scene_color_total; i++) {
    const char *a = scene_color_names[i], *b = name;
    while (*a != '\0' && *a == *b) {
      a++;
      b++;
    }
    if (*a == *b)
      return i;
  }
  return -1;
}
