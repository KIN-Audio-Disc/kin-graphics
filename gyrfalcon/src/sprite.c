/* sprite.c — the ONE integer RGB444 sprite blit (the rotator branch of
 * GFX_OP_IMAGE; the old sprite id is reserved in wire v5).
 *
 * This file exists for the three art blits leafOS currently paints with direct
 * c_point loops:
 *
 *   1. the rotated medallion snapshot (medallion.c lk_radial_blit_medallion):
 *      inverse rotation, fused Q16 +32768 rounding, clamp, destination
 *      blue-noise quantisation,
 *      and the DISC clip dx^2 + dy^2 <= r^2 (medallion.c:342);
 *   2. a 1:1 RGB444 tile (image.c lk_image_draw): tight 2 B/texel, one
 *      blue-noise threshold at the DESTINATION pixel, clamped opacity, and
 *      the medallion
 *      SQUARE footprint's own disc clip when the box IS that square
 *      (image.c:349);
 *   3. the mirrored, row-faded reflection (image.c lk_image_draw_reflect):
 *      source rows reversed, alpha = base*(h-1-j)/(h-1), no float, and the
 *      disc mirrored about the reflection axis when the box sits there
 *      (image.c:428).
 *
 * The three clips are the SHAPES of those blits, not a second rasteriser: they
 * are integer predicates evaluated before the texel is read or quantised, and
 * an excluded pixel is neither sampled nor plotted. They are selected by the
 * same angle/box/flag facts the leafOS loops select them with, so a plain tile
 * away from the medallion keeps its square corners.
 *
 * There is ONE nested loop and ONE plot call here, not one loop per mode. The
 * mode fields choose the source coordinate, the row's coverage, the walk's
 * extent and the footprint clip; expansion, quantisation and the write are
 * shared. Every pixel
 * goes through c_plot — the engine's single work writer — so clip, the round
 * aperture, the dirty mask, the bbox and touched_pixels are exactly what a
 * c_rect or gfx_res_draw_image pays. The destination tile phase is the
 * panel's because lk_color_quant_px is called with the DESTINATION (x, y), as
 * it is in both leafOS loops; the frame writer applies the same blue-noise
 * policy when it packs the work surface.
 *
 * Integer only: the rotation products are 64-bit, the +32768 bias is the
 * half-up Q16 rounding lk_bam_sincos needs (its table is twice Q15, so cos 0
 * is 65534, not 65536), and neither the fade nor the expansion divides except
 * by the source box's own (h-1). No float, no allocation, no clock, no second
 * rasteriser, and no transform path: the executor refuses this op under a
 * non-identity matrix exactly as it refuses `blit`.
 */
#include "gyrfalcon_res.h"

#include "gyrfalcon_internal.h" /* c_op_begin, c_plot: the one work writer */

/* One RGB444 texel, expanded by nibble * 17 exactly as leafOS's lk_image_at
 * expands the pica wire art. Byte 0 is green in its high nibble and blue in
 * its low one; byte 1's low nibble is red. Full 0..255 levels: the 565 word
 * this format replaces would lose the low bits that decide a blue-noise
 * threshold.
 */
static lk_rgba sprite_rgb444(const uint8_t *px, int alpha) {
  lk_rgba colour;
  colour.r = (uint8_t)((uint32_t)(px[1] & 0x0FU) * 17U);
  colour.g = (uint8_t)((uint32_t)(px[0] >> 4) * 17U);
  colour.b = (uint8_t)((uint32_t)(px[0] & 0x0FU) * 17U);
  colour.a = (uint8_t)alpha;
  return colour;
}

int gfx_res_draw_sprite(lk_ccanvas *c, int x, int y, int w, int h,
                        const gfx_res_view *image, uint16_t angle,
                        uint8_t flags, uint8_t dither, uint8_t alpha) {
  int rotated;
  int mirror;
  int fade;
  int x0, x1, y0, y1;
  int dy, dx;
  int clip_rot_disc = 0;
  int clip_medallion_box = 0;
  int clip_reflect = 0;
  int64_t disc_rr = 0;
  int64_t reflect_r = 0;
  int32_t sin_q16 = 0;
  int32_t cos_q16 = 0;

  if (c == 0 || image == 0 || image->data == 0 || c->work == 0) {
    return 0;
  }
  if (w <= 0 || h <= 0) {
    return 0;
  }
  /* The caller (ops_exec.c) owns these two bounded enums; keeping the checks
   * here as well means a direct caller cannot reach a silent approximation by
   * skipping the executor. */
  if ((flags & ~(uint8_t)GFX_SPRITE_FLAG_KNOWN) != 0U ||
      dither > (uint8_t)GFX_SPRITE_DITHER_ORDERED) {
    return 0;
  }
  if (image->fmt != GFX_RES_FMT_RGB444) {
    return 0; /* no 565 expansion here: the wire row refuses it by name */
  }
  if ((uint32_t)w != (uint32_t)image->w || (uint32_t)h != (uint32_t)image->h) {
    return 0; /* no scaler: the box is the LOD's box or nothing */
  }
  if ((uint64_t)w * (uint64_t)h * 2U > (uint64_t)image->bytes) {
    return 0; /* the payload cannot address the box that was asked for */
  }

  rotated = (angle != 0U);
  mirror = (flags & (uint8_t)GFX_SPRITE_FLAG_MIRROR_Y) != 0U;
  fade = (flags & (uint8_t)GFX_SPRITE_FLAG_ROW_FADE) != 0U;
  if (fade && alpha == 0U) {
    return 0; /* lk_image_draw_reflect exits before the walk at base 0 */
  }

  if (rotated) {
    /* The medallion's -r..r for a 2r x 2r resource: 2*(w/2)+1 by 2*(h/2)+1
     * destination pixels, with (x, y) the centre rather than a corner. */
    lk_bam_sincos((int)angle, &sin_q16, &cos_q16);
    x0 = -(w / 2);
    x1 = w / 2;
    y0 = -(h / 2);
    y1 = h / 2;
    /* lk_radial_blit_medallion walks the SQUARE but paints the DISC. The
     * panel aperture (r = 120) is not that clip: the medallion's radius is
     * half the snapshot side, and its corners must stay untouched. */
    clip_rot_disc = 1;
    disc_rr = (int64_t)(w / 2) * (int64_t)(w / 2);
  } else {
    /* The plain blit: exactly w x h pixels, 1:1, from a top-left origin. */
    x0 = 0;
    x1 = w - 1;
    y0 = 0;
    y1 = h - 1;
    /* image.c's `medallion` test is a FOOTPRINT test, not a size constant:
     * when the 1:1 square is centred on the panel it IS the medallion square
     * and carries the same disc footprint (for the shipped 176x176 art,
     * r = 88 exactly). A tile elsewhere keeps its four corners. */
    if (w == h && x == (int)LK_COLOR_CX - w / 2 &&
        y == (int)LK_COLOR_CY - h / 2) {
      clip_medallion_box = 1;
      disc_rr = (int64_t)(w / 2) * (int64_t)(w / 2);
    }
    /* image.c's centre reflection is the footprint immediately BELOW the
     * panel centre. R is the distance from the centre to the reflection axis
     * (the top of the box), so the mirrored disc shrinks away from the foot. */
    if (mirror != 0 && fade != 0 && y > (int)LK_COLOR_CY &&
        x == (int)LK_COLOR_CX - w / 2) {
      clip_reflect = 1;
      reflect_r = (int64_t)y - (int64_t)LK_COLOR_CY;
    }
  }

  c_op_begin(c);
  for (dy = y0; dy <= y1; ++dy) {
    /* j is the DESTINATION row index in [0, h-1]; the rotated walk reaches
     * h/2 past the last source row, so clamping keeps the fade's divisor
     * meaningful at that rim row. */
    int j = rotated ? dy + h / 2 : dy;
    int a = (int)alpha;
    if (j < 0) {
      j = 0;
    } else if (j >= h) {
      j = h - 1;
    }
    if (fade) {
      /* The reflection's integer row ramp: a(j) = base*(h-1-j)/(h-1) for
       * h > 1, with h == 1 keeping base. A row that rounds down to zero is
       * skipped whole, exactly as lk_image_draw_reflect does. */
      a = (h == 1) ? (int)alpha
                   : ((int)alpha * (h - 1 - j)) / (h - 1);
      if (a <= 0) {
        continue;
      }
    }
    for (dx = x0; dx <= x1; ++dx) {
      int sx;
      int sy;
      const uint8_t *texel;
      lk_rgba colour;
      int px;
      int py;
      uint8_t q;

      if (rotated) {
        /* The inverse map, written once: dx*cos + dy*sin and -dx*sin +
         * dy*cos in 64-bit integers, then the FUSED +32768 and >>16. Splitting
         * this into two Q16 multiplies would shrink every offset by a pixel
         * because lk_bam_sincos answers twice its Q15 table. */
        int64_t rx = ((int64_t)dx * (int64_t)cos_q16 +
                      (int64_t)dy * (int64_t)sin_q16 + 32768) >> 16;
        int64_t ry = (-(int64_t)dx * (int64_t)sin_q16 +
                      (int64_t)dy * (int64_t)cos_q16 + 32768) >> 16;
        int64_t u = rx + (int64_t)(w / 2);
        int64_t v = ry + (int64_t)(h / 2);
        if (u < 0) {
          u = 0;
        } else if (u > (int64_t)(w - 1)) {
          u = (int64_t)(w - 1);
        }
        if (v < 0) {
          v = 0;
        } else if (v > (int64_t)(h - 1)) {
          v = (int64_t)(h - 1);
        }
        sx = (int)u;
        sy = (int)v;
        px = x + dx;
        py = y + dy;
      } else {
        /* 1:1 source columns, and rows reversed only when MIRROR-Y is set.
         * Both source and destination boxes are the LOD's own w x h, so the
         * edge-to-edge map j*(h-1)/(h-1) collapses to j exactly. */
        sx = dx;
        sy = mirror ? (h - 1 - j) : j;
        px = x + dx;
        py = y + dy;
      }
      if (rotated && mirror) {
        sy = h - 1 - sy;
      }
      /* FOOTPRINTS FIRST, before a source byte or a blue-noise threshold is
       * read:
       * the clip is the shape of the blit, not a mask over a finished pass.
       * The rotated disc is centred on (x, y), the medallion square's on the
       * panel centre, and the reflection's on the reflection axis. */
      if (clip_rot_disc != 0 &&
          (int64_t)dx * (int64_t)dx + (int64_t)dy * (int64_t)dy > disc_rr) {
        continue;
      }
      if (clip_medallion_box != 0) {
        int64_t mx = (int64_t)px - (int64_t)LK_COLOR_CX;
        int64_t my = (int64_t)py - (int64_t)LK_COLOR_CY;
        if (mx * mx + my * my > disc_rr) {
          continue;
        }
      }
      if (clip_reflect != 0) {
        int64_t rel = (int64_t)px - (int64_t)LK_COLOR_CX;
        int64_t off = reflect_r - (int64_t)j;
        if (rel * rel + off * off > reflect_r * reflect_r) {
          continue;
        }
      }
      texel = image->data + ((size_t)sy * (size_t)image->w + (size_t)sx) * 2U;
      colour = sprite_rgb444(texel, a);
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
