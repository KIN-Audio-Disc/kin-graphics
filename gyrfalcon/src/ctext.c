/* ctext.c — recoloured 6x8 text. Glyph layout (column-major, bit
 * (byte >> row) & 1, row 0 = top) and the font table are in the internal
 * header; non-ASCII bytes render as '?'. */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

void c_text(lk_ccanvas *c, int x, int y, lk_font_id f, const char *s,
            lk_rgba fg, lk_rgba bg, int opaque) {
  int64_t cx;
  if (c == 0)
    return;
  c_op_begin(c);
  if (s == 0)
    return;
  if (f != LK_FONT_6X8)
    return;
  cx = (int64_t)x;
  for (; *s != '\0'; s++) {
    unsigned int ch = (unsigned char)*s;
    const uint8_t *g;
    if (ch < 32u || ch > 127u)
      ch = 63u; /* '?' */
    g = font_6x8[ch - 32u];
    /* A glyph whose 6x8 footprint misses the canvas box plots nothing: every
     * one of its pixels fails c_plot's box gate before `work` is touched, so
     * skipping the cell moves no pixel, dirty bit or count. The advance is
     * 64-bit so a string walking off INT_MAX cannot overflow (the ILP32
     * target has no wider `long` to fall back on). */
    if (cx + 6 > 0 && cx < (int64_t)c->w && (int64_t)y + 8 > 0 &&
        y < c->h) {
      int ox = (int)cx; /* in (-6, w) here, so the cast is exact */
      for (int col = 0; col < 6; col++) {
        uint8_t bits = g[col];
        for (int row = 0; row < 8; row++) {
          int px = ox + col, py = y + row;
          if (((bits >> (unsigned)row) & 1u) != 0u)
            c_plot(c, px, py, fg);
          else if (opaque != 0)
            c_plot(c, px, py, bg);
        }
      }
    }
    cx += 6;
  }
}
