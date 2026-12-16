/* gate.h — the shared CHECK harness for gyrfalcon's per-property gates.
 *
 * `colour-goldens` (tests/test_color.c) is one ctest entry that renders every
 * scene and pins eleven hashes; a failure there says "something moved", not
 * which documented property broke. Each file in this directory is a separate
 * ctest entry for exactly that reason: its name is the claim it proves, and
 * its CHECK messages quote the claim (doc section, not line number, so the
 * message survives a doc edit).
 *
 * Hosted test code: stdio is allowed here and nowhere in src/. No gate uses
 * float, heap, RNG or clock — every assertion below is deterministic integer
 * arithmetic over the public API, so a failure is a property failure and never
 * a timing or ordering artefact.
 */
#ifndef GYRFALCON_TESTS_GATE_H
#define GYRFALCON_TESTS_GATE_H

#include <stdio.h>

#include "gyrfalcon_ops.h"
#include "ops_emit.h"

/* ── v6 test compatibility emitters ────────────────────────────────────────
 *
 * Wire v6 has ONE ink authority (style 0x0C) and fresh geometry-only draw
 * opcodes. The older property gates below were written against v5 emitters
 * that carried ink inline. These helpers translate those CALLS into v6 frames
 * (style + geometry) so the gates keep asserting pixels and refusals rather
 * than byte layouts that no longer exist. They are test code only: the engine
 * has no compatibility opcodes and the wire has no v5 emitters. New v6-only
 * tests call the generated emitters directly.
 */
typedef struct {
  uint8_t mask, fr, fg, fb, fa, sr, sg, sb, sa, tr, tg, tb, ta;
  uint8_t stroke_weight, text_stroke_weight, cap, join, blend;
  uint8_t pal0[3], pal1[3], pal2[3];
} v6_test_style;

static v6_test_style g_v6_style = {
    0x01U, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 0, 1,
    {0, 0, 0}, {0, 0, 0}, {0, 0, 0}};

/* Test-only reset: each property gate starts from the documented defaults,
 * so a style emitted by an earlier gate cannot tint a later frame. */
__attribute__((unused)) static void v6_test_style_reset(void) {
  g_v6_style.mask = 0x01U;
  g_v6_style.fr = 0U; g_v6_style.fg = 0U; g_v6_style.fb = 0U; g_v6_style.fa = 255U;
  g_v6_style.sr = 0U; g_v6_style.sg = 0U; g_v6_style.sb = 0U; g_v6_style.sa = 255U;
  g_v6_style.tr = 0U; g_v6_style.tg = 0U; g_v6_style.tb = 0U; g_v6_style.ta = 255U;
  g_v6_style.stroke_weight = 0U; g_v6_style.text_stroke_weight = 0U;
  g_v6_style.cap = 0U; g_v6_style.join = 0U; g_v6_style.blend = 1U;
}

__attribute__((unused)) static int v6_style_flush(gfx_op_writer *w) {
  return gfx_emit_style(w, g_v6_style.mask, g_v6_style.fr, g_v6_style.fg,
                        g_v6_style.fb, g_v6_style.fa, g_v6_style.sr,
                        g_v6_style.sg, g_v6_style.sb, g_v6_style.sa,
                        g_v6_style.tr, g_v6_style.tg, g_v6_style.tb,
                        g_v6_style.ta, g_v6_style.stroke_weight,
                        g_v6_style.text_stroke_weight, g_v6_style.cap,
                        g_v6_style.join, g_v6_style.blend);
}

__attribute__((unused)) static void v6_rgba(lk_rgba ink, uint8_t *r, uint8_t *g, uint8_t *b,
                    uint8_t *a) {
  *r = ink.r; *g = ink.g; *b = ink.b; *a = ink.a;
}

__attribute__((unused)) static int v6_fill565(gfx_op_writer *w, uint16_t colour) {
  v6_rgba(gfx_rgb565_to_rgba(colour), &g_v6_style.fr, &g_v6_style.fg,
          &g_v6_style.fb, &g_v6_style.fa);
  g_v6_style.mask = (uint8_t)(g_v6_style.mask | 0x01U);
  return v6_style_flush(w);
}

__attribute__((unused)) static int v6_stroke565(gfx_op_writer *w, uint16_t colour, int weight) {
  v6_rgba(gfx_rgb565_to_rgba(colour), &g_v6_style.sr, &g_v6_style.sg,
          &g_v6_style.sb, &g_v6_style.sa);
  g_v6_style.stroke_weight = (uint8_t)(weight < 0 ? 0 : weight > 255 ? 255 : weight);
  g_v6_style.mask = (uint8_t)(g_v6_style.mask | 0x02U);
  return v6_style_flush(w);
}

__attribute__((unused)) static int v6_emit_fill(gfx_op_writer *w, uint16_t colour) {
  return v6_fill565(w, colour);
}
__attribute__((unused)) static int v6_emit_no_fill(gfx_op_writer *w) {
  (void)w; g_v6_style.mask = (uint8_t)(g_v6_style.mask & ~0x01U);
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_stroke(gfx_op_writer *w, uint16_t colour, int weight) {
  return v6_stroke565(w, colour, weight);
}
__attribute__((unused)) static int v6_emit_no_stroke(gfx_op_writer *w) {
  (void)w; g_v6_style.mask = (uint8_t)(g_v6_style.mask & ~0x02U);
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_blend_mode(gfx_op_writer *w, uint8_t mode) {
  g_v6_style.blend = mode;
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_pen_alpha(gfx_op_writer *w, uint8_t alpha) {
  g_v6_style.fa = alpha; g_v6_style.sa = alpha;
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_pen_rgb888(gfx_op_writer *w, uint8_t which, uint8_t r,
                              uint8_t g, uint8_t b) {
  if (which == 0U) { g_v6_style.fr = r; g_v6_style.fg = g; g_v6_style.fb = b; }
  else if (which == 1U) { g_v6_style.sr = r; g_v6_style.sg = g; g_v6_style.sb = b; }
  else { return GFX_OP_BAD_ARG; }
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_stroke_style(gfx_op_writer *w, uint8_t cap, uint8_t join,
                                uint8_t blend) {
  g_v6_style.cap = cap; g_v6_style.join = join; g_v6_style.blend = blend;
  return v6_style_flush(w);
}
__attribute__((unused)) static int v6_emit_palette_set(gfx_op_writer *w, uint8_t r0, uint8_t g0,
                               uint8_t b0, uint8_t r1, uint8_t g1,
                               uint8_t b1, uint8_t r2, uint8_t g2,
                               uint8_t b2) {
  (void)w;
  g_v6_style.pal0[0] = r0; g_v6_style.pal0[1] = g0; g_v6_style.pal0[2] = b0;
  g_v6_style.pal1[0] = r1; g_v6_style.pal1[1] = g1; g_v6_style.pal1[2] = b1;
  g_v6_style.pal2[0] = r2; g_v6_style.pal2[1] = g2; g_v6_style.pal2[2] = b2;
  return GFX_OP_OK;
}
__attribute__((unused)) static int v6_emit_fill_rect(gfx_op_writer *w, int16_t x, int16_t y,
                             uint16_t width, uint16_t height, uint16_t colour) {
  int ok = v6_fill565(w, colour);
  return ok == GFX_OP_OK
             ? gfx_emit_rect(w, x, y, width, height, 0U) : ok;
}
__attribute__((unused)) static int v6_emit_round_rect(gfx_op_writer *w, int16_t x, int16_t y,
                              uint16_t width, uint16_t height, uint16_t colour,
                              int radius) {
  int ok = v6_fill565(w, colour);
  return ok == GFX_OP_OK
             ? gfx_emit_rect(w, x, y, width, height, (uint8_t)radius) : ok;
}
__attribute__((unused)) static int v6_emit_circle(gfx_op_writer *w, int16_t cx, int16_t cy,
                          uint16_t r, uint16_t colour) {
  int ok = v6_fill565(w, colour);
  return ok == GFX_OP_OK
             ? gfx_emit_ellipse(w, cx, cy, (uint16_t)r, (uint16_t)r) : ok;
}
__attribute__((unused)) static int v6_emit_triangle(gfx_op_writer *w, int16_t x0, int16_t y0,
                            int16_t x1, int16_t y1, int16_t x2, int16_t y2,
                            uint16_t colour) {
  int ok = v6_fill565(w, colour);
  return ok == GFX_OP_OK ? gfx_emit_triangle(w, x0, y0, x1, y1, x2, y2) : ok;
}
__attribute__((unused)) static int v6_emit_cd_disc(gfx_op_writer *w, int16_t cx, int16_t cy,
                           uint16_t radius, uint16_t phase, uint16_t light,
                           uint8_t gain, uint8_t flags, uint8_t seed) {
  (void)w;
  return gfx_emit_cd_disc(w, cx, cy, radius, phase, light, gain, flags, seed);
}
__attribute__((unused)) static int v6_emit_line(gfx_op_writer *w, int16_t x0, int16_t y0, int16_t x1,
                        int16_t y1, int width, uint16_t colour) {
  int ok = v6_stroke565(w, colour, width);
  return ok == GFX_OP_OK ? gfx_emit_line(w, x0, y0, x1, y1) : ok;
}
__attribute__((unused)) static int v6_emit_line_rgba(gfx_op_writer *w, int16_t x0, int16_t y0,
                             int16_t x1, int16_t y1, uint8_t r, uint8_t g,
                             uint8_t b, uint8_t a) {
  g_v6_style.sr = r; g_v6_style.sg = g; g_v6_style.sb = b; g_v6_style.sa = a;
  g_v6_style.stroke_weight = 1U;
  g_v6_style.mask = (uint8_t)(g_v6_style.mask | 0x02U);
  {
    int ok = v6_style_flush(w);
    return ok == GFX_OP_OK ? gfx_emit_line(w, x0, y0, x1, y1) : ok;
  }
}
__attribute__((unused)) static int v6_emit_rect_outline_rgba(gfx_op_writer *w, int16_t x, int16_t y,
                                     uint16_t width, uint16_t height, int t,
                                     uint8_t r, uint8_t g, uint8_t b,
                                     uint8_t a) {
  g_v6_style.sr = r; g_v6_style.sg = g; g_v6_style.sb = b; g_v6_style.sa = a;
  g_v6_style.stroke_weight = (uint8_t)(t < 0 ? 0 : t > 255 ? 255 : t);
  g_v6_style.mask = (uint8_t)((g_v6_style.mask & ~0x01U) | 0x02U);
  {
    int ok = v6_style_flush(w);
    return ok == GFX_OP_OK
               ? gfx_emit_rect(w, x, y, width, height, 0U) : ok;
  }
}
__attribute__((unused)) static int v6_emit_point_rgba(gfx_op_writer *w, int16_t x, int16_t y,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  /* p5 point ink is STROKE ink; fill-only is deliberately not a substitute. */
  g_v6_style.sr = r; g_v6_style.sg = g; g_v6_style.sb = b; g_v6_style.sa = a;
  g_v6_style.stroke_weight = 1U;
  g_v6_style.mask = (uint8_t)((g_v6_style.mask & ~0x01U) | 0x02U);
  {
    int ok = v6_style_flush(w);
    return ok == GFX_OP_OK ? gfx_emit_point(w, x, y) : ok;
  }
}
__attribute__((unused)) static int v6_emit_coverage_blit(gfx_op_writer *w, int16_t x, int16_t y,
                                 uint16_t width, uint16_t height,
                                 uint16_t stride, uint16_t n, uint8_t r,
                                 uint8_t g, uint8_t b, uint8_t a,
                                 const uint8_t *cov) {
  g_v6_style.fr = r; g_v6_style.fg = g; g_v6_style.fb = b; g_v6_style.fa = a;
  g_v6_style.mask = (uint8_t)(g_v6_style.mask | 0x01U);
  {
    int ok = v6_style_flush(w);
    return ok == GFX_OP_OK
               ? gfx_emit_coverage_blit(w, x, y, width, height, stride, n,
                                        0U, cov) : ok;
  }
}
__attribute__((unused)) static int v6_emit_text_run(gfx_op_writer *w, int16_t x, int16_t y,
                            uint8_t font, uint8_t size, uint16_t colour,
                            int angle, uint8_t align, uint8_t slot, uint8_t n,
                            const uint8_t *utf8) {
  (void)size; /* wire v7 introduced, v8 carries, em_q8, not a fixed bitmap size */
  if (angle != 0) {
    return GFX_OP_OK; /* v6 has no angle field: nothing is emitted */
  }
  if (slot < 3U) {
    const uint8_t *slot_rgb = (slot == 0U) ? g_v6_style.pal0
                              : (slot == 1U) ? g_v6_style.pal1
                                             : g_v6_style.pal2;
    g_v6_style.fr = slot_rgb[0];
    g_v6_style.fg = slot_rgb[1];
    g_v6_style.fb = slot_rgb[2];
    g_v6_style.fa = 255U;
    g_v6_style.mask = (uint8_t)(g_v6_style.mask | 0x01U);
    {
      int ok = v6_style_flush(w);
      return ok == GFX_OP_OK
                 ? gfx_emit_text(w, x, y, 0U, (uint16_t)(8U << 8), font, align, n, 0U, 0U, 0U, utf8) : ok;
    }
  }
  {
    int ok = v6_fill565(w, colour);
    return ok == GFX_OP_OK
               ? gfx_emit_text(w, x, y, 0U, (uint16_t)(8U << 8), font, align, n, 0U, 0U, 0U, utf8) : ok;
  }
}

#define gfx_emit_fill v6_emit_fill
#define gfx_emit_no_fill v6_emit_no_fill
#define gfx_emit_stroke v6_emit_stroke
#define gfx_emit_no_stroke v6_emit_no_stroke
#define gfx_emit_blend_mode v6_emit_blend_mode
#define gfx_emit_pen_alpha v6_emit_pen_alpha
#define gfx_emit_pen_rgb888 v6_emit_pen_rgb888
#define gfx_emit_stroke_style v6_emit_stroke_style
#define gfx_emit_palette_set v6_emit_palette_set
#define gfx_emit_fill_rect v6_emit_fill_rect
#define gfx_emit_round_rect v6_emit_round_rect
#define gfx_emit_circle v6_emit_circle
#define gfx_emit_triangle v6_emit_triangle
#define gfx_emit_cd_disc v6_emit_cd_disc
#define gfx_emit_line v6_emit_line
#define gfx_emit_line_rgba v6_emit_line_rgba
#define gfx_emit_rect_outline_rgba v6_emit_rect_outline_rgba
#define gfx_emit_point_rgba v6_emit_point_rgba
#define gfx_emit_coverage_blit v6_emit_coverage_blit
#define gfx_emit_text_run v6_emit_text_run

/* The retired opcodes are gone; these aliases keep old property assertions
 * compiling until they are rewritten against the v6 op they now describe. */
#define GFX_OP_FILL GFX_OP_STYLE
#define GFX_OP_NO_FILL GFX_OP_STYLE
#define GFX_OP_STROKE GFX_OP_STYLE
#define GFX_OP_NO_STROKE GFX_OP_STYLE
#define GFX_OP_BLEND_MODE GFX_OP_STYLE
#define GFX_OP_PEN_ALPHA GFX_OP_STYLE
#define GFX_OP_PEN_RGB888 GFX_OP_STYLE
#define GFX_OP_PALETTE_SET GFX_OP_STYLE
#define GFX_OP_STROKE_STYLE GFX_OP_STYLE
#define GFX_OP_TEXT_RUN GFX_OP_TEXT
#define GFX_OP_LINE_RGBA GFX_OP_LINE
/* Consolidated v6 shape rows: the old names describe the same geometry op. */
#define GFX_OP_FILL_RECT GFX_OP_RECT
#define GFX_OP_ROUND_RECT GFX_OP_RECT
#define GFX_OP_CIRCLE GFX_OP_ELLIPSE
#define GFX_OP_RECT_OUTLINE GFX_OP_RECT
#define GFX_OP_RECT_OUTLINE_RGBA GFX_OP_RECT
#define GFX_OP_POINT_RGBA GFX_OP_POINT

static int g_gate_failures = 0;

/* Evaluate `cond`; on failure print the claim and the source location so a
 * red gate points at the property, not at a hash. */
#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("CHECK FAILED: %s [%s:%d]\n", (msg), __FILE__, __LINE__);         \
      g_gate_failures++;                                                       \
    }                                                                          \
  } while (0)

/* Print the verdict and return the process exit code (0 = gate green). */
static int gate_finish(const char *gate_name) {
  if (g_gate_failures != 0) {
    printf("FAILURES: %d (gate %s)\n", g_gate_failures, gate_name);
    return 1;
  }
  printf("OK %s\n", gate_name);
  return 0;
}

#endif /* GYRFALCON_TESTS_GATE_H */
