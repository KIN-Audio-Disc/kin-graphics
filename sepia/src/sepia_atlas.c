/* sepia_atlas.c — glyph lookup and atlas extent validation.
 *
 * Both are pure functions over caller-owned data. A refusal binds nothing:
 * the consumer decides what to do with its previous binding. A cell is named
 * by (atlas_x, atlas_y, w_px, h_px) in the face; an extent that cannot address
 * every named cell is the WRONG ATLAS, not a clip.
 */
#include "sepia/sepia.h"

const sepia_glyph_t *sepia_glyph_by_slot(const sepia_font_t *face,
                                          uint16_t atlas_index) {
  uint32_t i;
  if (face == 0 || face->glyphs == 0)
    return 0;
  for (i = 0; i < face->glyph_count; i++) {
    if (face->glyphs[i].atlas_index == atlas_index)
      return &face->glyphs[i];
  }
  return 0;
}

const sepia_glyph_t *sepia_glyph_by_codepoint(const sepia_font_t *face,
                                               uint32_t codepoint) {
  uint32_t i;
  if (face == 0 || face->glyphs == 0) {
    return 0;
  }
  for (i = 0; i < face->glyph_count; i++) {
    if ((uint32_t)face->glyphs[i].codepoint == codepoint) {
      return &face->glyphs[i];
    }
  }
  return 0; /* unmapped: the native path DROPS the scalar */
}

int sepia_atlas_validate(const sepia_font_t *face, const uint8_t *rgb, int w,
                         int h) {
  if (rgb == 0)
    return 1; /* NULL is the unbind verb, not a refusal */
  if (w <= 0 || h <= 0)
    return 0;
  if (face != 0) {
    int64_t need_x = 0;
    int64_t need_y = 0;
    uint32_t i;
    if (face->bake_px == 0)
      return 0;
    if (w < (int)face->bake_px || h < (int)face->bake_px)
      return 0; /* smaller than one baked em is not this font's atlas */
    if (face->glyphs != 0) {
      for (i = 0; i < face->glyph_count; i++) {
        int64_t ex = (int64_t)face->glyphs[i].atlas_x + face->glyphs[i].w_px;
        int64_t ey = (int64_t)face->glyphs[i].atlas_y + face->glyphs[i].h_px;
        if (ex > need_x)
          need_x = ex;
        if (ey > need_y)
          need_y = ey;
      }
    }
    if (need_x > (int64_t)w || need_y > (int64_t)h)
      return 0;
  }
  return 1;
}
