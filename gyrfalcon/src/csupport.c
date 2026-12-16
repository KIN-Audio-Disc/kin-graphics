/* csupport.c — the fabric every colour pixel writer shares: the clip test and
 * the frame cost record. Declared in gyrfalcon.h, defined once here.
 *
 * Both bodies were carried by the retired 1-bit canvas and only *called* by
 * the colour path; the callers passed their own fields, so the layouts never
 * had to match. The 1-bit canvas is gone: this file is the one home, and it
 * now owns the only definition so no mono/colour twin can drift.
 */
#include "gyrfalcon.h"

#include "gyrfalcon_internal.h"

/* The exported seam, kept for link-compatible callers. The engine itself uses
 * gfxi_clip_test_inline (gyrfalcon_internal.h) from the per-pixel writer, so
 * this wrapper is not on the hot path but the body cannot drift from it. */
int gfxi_clip_test(int x, int y, int w, int h, const lk_rect *clip,
                   int clip_depth) {
  return gfxi_clip_test_inline(x, y, w, h, clip, clip_depth);
}

gfx_stats gfxi_dirty_stats(const uint32_t *dirty, int words, int stride,
                           int gfx_ops, int touched_pixels) {
  gfx_stats s;
  int lines = 0;
  for (int i = 0; i < words; i++) {
    uint32_t v = dirty[i];
    while (v != 0u) {
      lines += (int)(v & 1u);
      v >>= 1;
    }
  }
  s.dirty_lines = lines;
  s.panel_bytes = lines * stride;
  s.gfx_ops = gfx_ops;
  s.touched_pixels = touched_pixels;
  return s;
}
