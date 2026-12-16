/* bench.c — the non-gating hot-path benchmark (never registered with CTest).
 *
 * Prints the same table the refactor audit quotes, measured on the current
 * build: each row is best-of-N wall clock over the 240x240 panel, with a
 * geometric per-pixel denominator (the aperture pixel count for full-canvas
 * verbs, w*h for a rect, the disc bounding box, the glyph cell box for text).
 * It exists so a regression is visible in review; nothing here asserts, so a
 * slow or loaded host can never fail the gate. Build host-release for useful
 * numbers (the debug preset is ASan+UBSan and times the instrumentation).
 *
 * Integer-only arithmetic like the engine: ns/px is printed as a fixed-point
 * value, so this tool needs no float either. */
/* clock_gettime/CLOCK_MONOTONIC are POSIX, not C11: on Linux with -std=c11
 * -Werror the declaration is hidden behind _POSIX_C_SOURCE, so this bench
 * builds on macOS but fails on Linux/CI. The feature-test macro MUST precede
 * every libc header — including time.h — or the declaration is already gone.
 * Scoped to this non-gating tool; no other translation unit is affected. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <time.h>

#include "gyrfalcon_color.h"
#include "scenes_color.h"

#define BENCH_REPS 7

static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];
static lk_ccanvas g_c;

static long long now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000000000LL + (long long)ts.tv_nsec;
}

/* Print one row: `ns` for `px` pixels. Integer fixed point for the per-pixel
 * figure (no float anywhere in this tree). */
static void report(const char *name, long long ns, long long px) {
  long long usec10 = (ns + 50LL) / 100LL; /* 0.1 us units */
  long long nsx100 = px > 0 ? (ns * 100LL) / px : 0;
  printf("%-22s %6lld.%01lld us  %4lld.%02lld ns/px\n", name, usec10 / 10LL,
         usec10 % 10LL, nsx100 / 100LL, nsx100 % 100LL);
}

/* Best-of-N per-call time: `setup` runs before each timed sample (never
 * timed) and the body runs `iters` times inside it, because this host's
 * monotonic clock resolves to 1 us and one glyph call is far below that. */
static long long best_of(void (*setup)(void), void (*body)(void), int iters) {
  long long best = 0;
  for (int i = 0; i < BENCH_REPS; i++) {
    long long t0, t1;
    if (setup != 0)
      setup();
    t0 = now_ns();
    for (int k = 0; k < iters; k++)
      body();
    t1 = now_ns();
    if (i == 0 || t1 - t0 < best)
      best = t1 - t0;
  }
  return best / iters;
}

/* ---- bodies ---------------------------------------------------------- */

static lk_rgba g_solid;
static lk_cpaint g_grad;
static lk_cpaint g_solidp;

static void setup_canvas(void) {
  c_init(&g_c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

static void body_clear(void) { c_clear(&g_c, g_solid); }

static void body_rect_full(void) {
  c_rect(&g_c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_solidp);
}

static void body_rect_grad(void) {
  c_rect(&g_c, 0, 0, LK_COLOR_W, 70, g_grad);
}

static void body_disc(void) { c_disc(&g_c, 120, 120, 62, g_solidp); }

/* A full-frame opaque true-colour blit: the cover-art path. The source is one
 * 240x240 RGB222 buffer, circle-masked exactly as a producer bakes it, filled
 * once in main (never inside the timed body), and the canvas is re-initialised
 * by the shared setup so each rep starts from the same state. */
static uint8_t g_src[LK_COLOR_FB_BYTES];

static void fill_image_src(void) {
  for (int y = 0; y < LK_COLOR_H; y++) {
    for (int x = 0; x < LK_COLOR_W; x++) {
      uint8_t v = (uint8_t)((y * LK_COLOR_W + x) & 63);
      g_src[y * LK_COLOR_W + x] = lk_color_visible(x, y) ? v : 0u;
    }
  }
}

static void body_image_full(void) {
  c_image(&g_c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_src, LK_COLOR_W);
}

/* 8-bit coverage, the text/mask path: a full 240x240 mask of all-255 coverage
 * (the worst case — every pixel composites) and a 16x16 glyph-sized cell, both
 * in an opaque SOLID paint. Same shape as the c_image row so the two source
 * kinds are directly comparable, and a degenerate-free mask (the producer's
 * own buffer, filled once in main). */
static uint8_t g_cov[LK_COLOR_FB_BYTES];

static void fill_coverage(void) {
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    g_cov[i] = 255u;
}

static void body_a8_full(void) {
  c_blit_a8(&g_c, 0, 0, LK_COLOR_W, LK_COLOR_H, g_cov, LK_COLOR_W, g_solidp);
}

static void body_a8_glyph(void) {
  c_blit_a8(&g_c, 100, 100, 16, 16, g_cov, LK_COLOR_W, g_solidp);
}

/* The references the coverage rows are measured against: c_image (the other
 * source blit) and c_rect (the paint-fill writer) over the SAME areas. */
static void body_image_full_16(void) {
  c_image(&g_c, 100, 100, 16, 16, g_src, LK_COLOR_W);
}

static void body_rect_16(void) { c_rect(&g_c, 100, 100, 16, 16, g_solidp); }

static void body_text(void) {
  c_text(&g_c, 60, 60, LK_FONT_6X8, "LeafOS", g_solid, g_solid, 0);
}

/* Worst-case quantise input: every channel an in-between value so the dithered
 * path spreads and never snaps. `setup_quant` also resets the dirty record so
 * every rep measures the same work. */
static void setup_quant(void) {
  for (int y = 0; y < LK_COLOR_H; y++) {
    for (int x = 0; x < LK_COLOR_W; x++) {
      uint8_t *p = g_work + ((size_t)y * LK_COLOR_STRIDE + (size_t)x) * 3u;
      uint8_t v = (uint8_t)((x * 7 + y * 13) & 255);
      p[0] = v;
      p[1] = (uint8_t)((v + 37) & 255);
      p[2] = (uint8_t)((v + 101) & 255);
    }
  }
  c_init(&g_c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
}

static void body_quant0(void) { c_quantize_frame(&g_c, 0); }
static void body_quant1(void) { c_quantize_frame(&g_c, 1); }
/* The output-side palette LUT stage: the same exact pack plus one remap pass.
 * Measured with an identity table, i.e. the whole feature's cost (a non-identity
 * table costs the same — the table content never changes the work done). */
static uint8_t g_lut[64];

static void body_quant_lut(void) { c_quantize_frame_lut(&g_c, g_lut); }

static void body_home(void) {
  gfx_stats s;
  scene_color_render(scene_color_index("home"), g_work, g_fb, &s);
}

int main(void) {
  long long ns;
  gfx_stats stats;
  int home_idx = scene_color_index("home");

  g_solid.r = 51;
  g_solid.g = 102;
  g_solid.b = 153;
  g_solid.a = 255;
  g_solidp = lk_cpaint_solid(g_solid);
  g_grad = lk_cpaint_gradient((lk_rgba){0, 0, 0, 255},
                              (lk_rgba){255, 0, 0, 255}, 1);

  c_init(&g_c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
  fill_image_src();
  fill_coverage();

  scene_color_render(home_idx, g_work, g_fb, &stats);
  printf("gyrfalcon bench — %dx%d, 240x240 aperture, best of %d\n",
         LK_COLOR_W, LK_COLOR_H, BENCH_REPS);
  printf("home: dirty_lines=%d gfx_ops=%d touched_pixels=%d\n",
         stats.dirty_lines, stats.gfx_ops, stats.touched_pixels);
  printf("\n");

  ns = best_of(setup_canvas, body_clear, 20);
  report("clear", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(setup_canvas, body_rect_full, 20);
  report("c_rect solid 240x240", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(setup_canvas, body_rect_grad, 50);
  report("c_rect grad 240x70", ns, (long long)LK_COLOR_W * 70);
  ns = best_of(setup_canvas, body_disc, 50);
  report("c_disc r=62", ns, 125LL * 125LL);
  ns = best_of(setup_canvas, body_image_full, 20);
  report("c_image 240x240", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(setup_canvas, body_a8_full, 20);
  report("c_blit_a8 240x240", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(setup_canvas, body_a8_glyph, 2000);
  report("c_blit_a8 16x16", ns, 16LL * 16LL);
  ns = best_of(setup_canvas, body_image_full_16, 2000);
  report("c_image 16x16", ns, 16LL * 16LL);
  ns = best_of(setup_canvas, body_rect_16, 2000);
  report("c_rect solid 16x16", ns, 16LL * 16LL);
  ns = best_of(setup_canvas, body_text, 2000);
  report("c_text \"LeafOS\"", ns, 6LL * 6LL * 8LL);
  ns = best_of(setup_quant, body_quant0, 20);
  report("c_quantize_frame d=0", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(setup_quant, body_quant1, 20);
  report("c_quantize_frame d=1", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  for (int i = 0; i < 64; i++)
    g_lut[i] = (uint8_t)i;
  ns = best_of(setup_quant, body_quant_lut, 20);
  report("c_quantize_frame_lut", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  ns = best_of(0, body_home, 20);
  report("full \"home\" frame", ns, (long long)LK_COLOR_W * LK_COLOR_H);
  return 0;
}
