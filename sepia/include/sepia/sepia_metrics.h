/* sepia_metrics.h — the ONE canonical metrics ABI for the font engine.
 *
 * This is the layout a fontbake-generated `sepia_metrics.h` emits and the
 * layout every runtime consumer reads. Records are all-integer, 2-byte
 * aligned, with no padding and no pointer: a generated table dropped into a
 * consumer either compiles against THESE types or fails to compile.
 *
 * Field layout (docs/FONT_ARTEFACT.md §2.1):
 *
 *   16 B sepia_glyph_t: codepoint u16, adv_fu i16, bear_x_fu i16,
 *     bear_y_fu i16, atlas_x u8, atlas_y u8, w_px u8, h_px u8,
 *     atlas_index u16, flags u8, reserved u8.
 *   6 B sepia_kern_t: left_cp u16, right_cp u16, kern_fu i16, sorted by
 *     (left_cp << 16 | right_cp); a miss kerns by zero.
 *   sepia_font_t: two borrowed pointers, four u32 counts/metrics then
 *     upm/ascender/descender/linegap/pxrange i32, bake_px u8, reserved[3].
 *     Its sizeof differs between ILP32 and LP64, so only OFFSETS are pinned.
 *
 * `SEPIA_METRICS_NO_TYPES` is a COMPATIBILITY opt-out for old generated
 * headers: they emit their own typedefs unless it is defined. This header
 * always declares the types; its guard `SEPIA_METRICS_ABI_H` also tells a
 * newer generated header that the declarations already exist, so including
 * the two in either order cannot duplicate a typedef. A leafOS forwarding
 * header includes this file and defines SEPIA_METRICS_NO_TYPES afterwards.
 */
#ifndef SEPIA_METRICS_ABI_H
#define SEPIA_METRICS_ABI_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint16_t codepoint;   /* Unicode scalar                               */
  int16_t  adv_fu;      /* advance width, font units                    */
  int16_t  bear_x_fu;   /* ink left edge from the pen, y-down X         */
  int16_t  bear_y_fu;   /* ink TOP edge, font units DOWN from baseline  */
  uint8_t  atlas_x;     /* MSDF cell top-left column, baked px          */
  uint8_t  atlas_y;     /* MSDF cell top-left row, baked px             */
  uint8_t  w_px;        /* cell width, baked px                         */
  uint8_t  h_px;        /* cell height, baked px                        */
  uint16_t atlas_index; /* slot in the atlas descriptor's glyph array   */
  uint8_t  flags;       /* bit0 = has ink; clear means no coverage      */
  uint8_t  reserved;    /* must be 0                                    */
} sepia_glyph_t;

typedef struct {
  uint16_t left_cp, right_cp; /* sorted by (left_cp, right_cp) */
  int16_t  kern_fu;           /* SIGNED advance adjustment     */
} sepia_kern_t;

typedef struct {
  const sepia_glyph_t *glyphs;
  const sepia_kern_t  *kerns;
  uint32_t glyph_count;
  uint32_t kern_count;
  int32_t  upm;
  int32_t  ascender_fu;
  int32_t  descender_fu;
  int32_t  linegap_fu;
  int32_t  pxrange_q8;  /* MSDF distance range, pixels x 256 */
  uint8_t  bake_px;     /* MSDF em size in the atlas, pixels */
  uint8_t  reserved[3]; /* must be 0                         */
} sepia_font_t;

_Static_assert(sizeof(sepia_glyph_t) == 16, "glyph record is 16 bytes");
_Static_assert(offsetof(sepia_glyph_t, codepoint) == 0, "glyph: codepoint");
_Static_assert(offsetof(sepia_glyph_t, adv_fu) == 2, "glyph: adv_fu");
_Static_assert(offsetof(sepia_glyph_t, bear_x_fu) == 4, "glyph: bear_x_fu");
_Static_assert(offsetof(sepia_glyph_t, bear_y_fu) == 6, "glyph: bear_y_fu");
_Static_assert(offsetof(sepia_glyph_t, atlas_x) == 8, "glyph: atlas_x");
_Static_assert(offsetof(sepia_glyph_t, atlas_y) == 9, "glyph: atlas_y");
_Static_assert(offsetof(sepia_glyph_t, w_px) == 10, "glyph: w_px");
_Static_assert(offsetof(sepia_glyph_t, h_px) == 11, "glyph: h_px");
_Static_assert(offsetof(sepia_glyph_t, atlas_index) == 12, "glyph: atlas_index");
_Static_assert(offsetof(sepia_glyph_t, flags) == 14, "glyph: flags");
_Static_assert(offsetof(sepia_glyph_t, reserved) == 15, "glyph: reserved");
_Static_assert(sizeof(sepia_kern_t) == 6, "kern record is 6 bytes");
_Static_assert(offsetof(sepia_kern_t, left_cp) == 0, "kern: left_cp");
_Static_assert(offsetof(sepia_kern_t, right_cp) == 2, "kern: right_cp");
_Static_assert(offsetof(sepia_kern_t, kern_fu) == 4, "kern: kern_fu");
_Static_assert(offsetof(sepia_font_t, glyphs) == 0, "face: glyphs");
_Static_assert(offsetof(sepia_font_t, kerns) == sizeof(void *), "face: kerns");
_Static_assert(offsetof(sepia_font_t, glyph_count) == 2 * sizeof(void *),
               "face: glyph_count");
_Static_assert(offsetof(sepia_font_t, kern_count) == 2 * sizeof(void *) + 4,
               "face: kern_count");
_Static_assert(offsetof(sepia_font_t, upm) == 2 * sizeof(void *) + 8,
               "face: upm");
_Static_assert(offsetof(sepia_font_t, ascender_fu) == 2 * sizeof(void *) + 12,
               "face: ascender_fu");
_Static_assert(offsetof(sepia_font_t, descender_fu) == 2 * sizeof(void *) + 16,
               "face: descender_fu");
_Static_assert(offsetof(sepia_font_t, linegap_fu) == 2 * sizeof(void *) + 20,
               "face: linegap_fu");
_Static_assert(offsetof(sepia_font_t, pxrange_q8) == 2 * sizeof(void *) + 24,
               "face: pxrange_q8");
_Static_assert(offsetof(sepia_font_t, bake_px) == 2 * sizeof(void *) + 28,
               "face: bake_px");
_Static_assert(offsetof(sepia_font_t, reserved) == 2 * sizeof(void *) + 29,
               "face: reserved");

#endif /* SEPIA_METRICS_ABI_H */
