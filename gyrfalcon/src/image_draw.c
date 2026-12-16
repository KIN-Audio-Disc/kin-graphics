/* image_draw.c — the ONE integer, source-size-aware image loop (ops.json
 * `image`, 0xCA).
 *
 * `blit` draws a committed LOD 1:1, and `sprite` draws it inside the LOD's own
 * box. Neither can express what leafOS's image.c does when it scales a source
 * tile into a destination box: lk_image_draw walks every destination pixel and
 * maps it edge-to-edge into the source with integer division, and
 * lk_image_draw_reflect does the same with reversed rows and a per-row fade.
 * This file is that mapping, ONCE, over a committed RGB444 LOD. The source
 * width/height are the ones the committed view carries — there is no second
 * hand-mirrored table of art sizes to drift out of sync with the stream.
 *
 * The map is copied, not re-derived:
 *
 *   sx = w == 1 ? 0 : i*(sw-1)/(w-1)
 *   sy = h == 1 ? 0 : j*(sh-1)/(h-1)
 *   reversed sy = h == 1 ? sh-1 : (sh-1) - j*(sh-1)/(h-1)
 *   faded alpha = h == 1 ? base : base*(h-1-j)/(h-1)
 *
 * A row that fades to zero is skipped whole (leafOS returns before its inner
 * walk). All products are 64-bit integers; there is no float and no rounding
 * beyond the truncating division leafOS uses.
 *
 * The two FOOTPRINTS are explicit producer selectors, not geometry inferred
 * from a box position: CLIP-MEDALLION is the product's circle about the panel
 * centre with r = 88 (leafos include/leafos/leafos_styles.h's
 * LEAFOS_STYLE_MEDALLION_R, reached through lk_medallion_inside at
 * image.c:338-340), and CLIP-REFLECT is the reflected foot's disc with
 * R = w/2 and rel = dx - CX (image.c:425-432). Both are evaluated BEFORE the
 * source texel is addressed or lk_color_quant_px runs, so a clipped-away
 * pixel is neither sampled nor quantised.
 *
 * One nested loop, one RGB444 nibble expansion, one destination blue-noise
 * quantisation and one c_plot per painted pixel — the engine's single work
 * writer — so clip, round aperture, dirty mask, bbox and touched_pixels are
 * exactly what a c_rect or a sprite pays. No allocation, no second rasteriser
 * and no transform path: the executor refuses this op under a non-identity
 * matrix exactly as it refuses `blit` and `sprite`.
 */
#include "gyrfalcon_res.h"

#include "gyrfalcon_internal.h" /* c_op_begin, c_plot: the one work writer */

/* The medallion's radius is a leafOS STYLE constant, not a property of the
 * art being drawn: LEAFOS_STYLE_MEDALLION_R (88), the same number the radial
 * hub, the ring's inner edge and lk_medallion_inside use. Keeping it here as
 * one integer literal is what lets an explicit wire bit select that footprint
 * without asking the producer to mirror a second geometry table. */
#define GFX_IMAGE_MEDALLION_R 88

/* One RGB444 texel, expanded by nibble * 17 exactly as leafOS's lk_image_at
 * expands the pica wire art. Byte 0's high nibble is green, its low nibble is
 * blue; byte 1's low nibble is red. The full 0..255 levels are load-bearing
 * because the low bits decide a blue-noise threshold. */
static lk_rgba image_rgb444(const uint8_t *px, int alpha) {
  lk_rgba colour;
  colour.r = (uint8_t)((uint32_t)(px[1] & 0x0FU) * 17U);
  colour.g = (uint8_t)((uint32_t)(px[0] >> 4) * 17U);
  colour.b = (uint8_t)((uint32_t)(px[0] & 0x0FU) * 17U);
  colour.a = (uint8_t)alpha;
  return colour;
}

int gfx_res_draw_image_scaled(lk_ccanvas *c, int x, int y, int w, int h,
                              const gfx_res_view *image, uint8_t flags,
                              uint8_t dither, uint8_t alpha) {
  int sw, sh;
  int reverse;
  int fade;
  int clip_medallion;
  int clip_reflect;
  int64_t medallion_rr;
  int64_t reflect_r;
  int64_t reflect_rr;
  int i, j;

  if (c == 0 || image == 0 || image->data == 0 || c->work == 0) {
    return 0;
  }
  if (w <= 0 || h <= 0) {
    return 0; /* an extent with no pixels has nothing to map */
  }
  /* The executor owns these bounded enums; repeating the checks here means a
   * direct caller cannot reach a silent approximation by skipping it. */
  if ((flags & ~(uint8_t)GFX_IMAGE_FLAG_KNOWN) != 0U ||
      dither > (uint8_t)GFX_IMAGE_DITHER_ORDERED) {
    return 0;
  }
  if (image->fmt != GFX_RES_FMT_RGB444) {
    return 0; /* no 565 or jpeg/png expansion in this loop */
  }
  sw = (int)image->w;
  sh = (int)image->h;
  if (sw <= 0 || sh <= 0 ||
      (uint64_t)sw * (uint64_t)sh * 2U > (uint64_t)image->bytes) {
    return 0; /* the payload cannot address the box the LOD declares */
  }
  reverse = (flags & (uint8_t)GFX_IMAGE_FLAG_REVERSE_Y) != 0U;
  fade = (flags & (uint8_t)GFX_IMAGE_FLAG_ROW_FADE) != 0U;
  clip_medallion = (flags & (uint8_t)GFX_IMAGE_FLAG_CLIP_MEDALLION) != 0U;
  clip_reflect = (flags & (uint8_t)GFX_IMAGE_FLAG_CLIP_REFLECT) != 0U;
  if (fade && alpha == 0U) {
    return 0; /* lk_image_draw_reflect exits before its walk at base 0 */
  }
  medallion_rr = (int64_t)GFX_IMAGE_MEDALLION_R * (int64_t)GFX_IMAGE_MEDALLION_R;
  reflect_r = (int64_t)(w / 2);
  reflect_rr = reflect_r * reflect_r;

  c_op_begin(c);
  for (j = 0; j < h; ++j) {
    const int64_t base_sy =
        (h == 1) ? 0 : (int64_t)j * (int64_t)(sh - 1) / (int64_t)(h - 1);
    const int64_t sy =
        reverse
            ? ((h == 1)
                   ? (int64_t)(sh - 1)
                   : (int64_t)(sh - 1) - (int64_t)j * (int64_t)(sh - 1) /
                                             (int64_t)(h - 1))
            : base_sy;
    int py = y + j;
    int a = (int)alpha;

    if (fade) {
      a = (h == 1) ? (int)alpha
                   : ((int)alpha * (h - 1 - j)) / (h - 1);
      if (a <= 0) {
        continue; /* the whole row rounds to zero */
      }
    }
    for (i = 0; i < w; ++i) {
      const int px = x + i;
      int64_t sx;
      const uint8_t *texel;
      lk_rgba colour;
      uint8_t q;

      /* FOOTPRINTS FIRST. Both predicates are on the destination, before a
       * source byte or a blue-noise threshold is read. They are selected by
       * the producer, so a tile away from the medallion keeps its square
       * corners
       * unless the producer explicitly asks for the disc. */
      if (clip_medallion) {
        int64_t mx = (int64_t)px - (int64_t)LK_COLOR_CX;
        int64_t my = (int64_t)py - (int64_t)LK_COLOR_CY;
        if (mx * mx + my * my > medallion_rr) {
          continue;
        }
      }
      if (clip_reflect) {
        int64_t rel = (int64_t)px - (int64_t)LK_COLOR_CX;
        int64_t off = reflect_r - (int64_t)j;
        if (rel * rel + off * off > reflect_rr) {
          continue;
        }
      }

      sx = (w == 1) ? 0
                    : (int64_t)i * (int64_t)(sw - 1) / (int64_t)(w - 1);
      texel = image->data + ((size_t)(int)sy * (size_t)sw + (size_t)(int)sx) * 2U;
      colour = image_rgb444(texel, a);
      /* ONE quantisation, at the DESTINATION pixel, through the engine's
       * one blue-noise policy. The wire `dither` field is frozen and ignored:
       * the threshold comes from the generated tile and the channel phase,
       * not from that flag. */
      q = lk_color_quant_px(colour.r, colour.g, colour.b, px, py, (int)dither);
      c_plot(c, px, py, lk_rgba_from222(q, colour.a));
    }
  }
  return 1;
}
