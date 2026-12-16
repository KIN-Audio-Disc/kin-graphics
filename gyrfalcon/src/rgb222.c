/* rgb222.c — the ONE quantiser and the packers of the RGB888 work surface.
 *
 * RGB888 (0..255/channel) is the only working surface. RGB222 (0..3/channel,
 * packed `rrggbb`) and RGB565 (`rrrrrggggggbbbbb`, little-endian word) are
 * DESTINATIONS produced by the same policy: one generated 32x32 blue-noise
 * threshold per channel at the destination pixel, with fixed channel phases.
 * RGBA8888 remains a verbatim copy (R, G, B, 255 in memory) — quantising a
 * copy would be a second authority.
 *
 * The tile is generated offline and included read-only from
 * tools/blue_noise/out/blue_noise_32x32.h. It is the only threshold source in
 * this engine; prims_ring.c's coverage decision reads the same helper. There
 * is no temporal phase, no error diffusion, no float, no heap and no clock:
 * a frame remains a pure function of its draw calls. Spatial-only threshold
 * keeps the dirty-line flush honest, which is why bits 7..6 of the packed
 * RGB222 byte stay RESERVED (their only candidate use was a temporal phase,
 * rejected on power grounds).
 *
 * Per channel, for a byte v:
 *   q3 = v*3; base = q3/255; rem = q3%255;
 *   rem == 0                -> base            (exact levels 0/85/170/255)
 *   otherwise              -> base + (rem + threshold >= 256 ? 1 : 0)
 * RGB565 uses the identical expression scaled to 5/6/5 levels. Values above
 * 255, reachable only through the public helper, keep the old public slow
 * arithmetic (v*3 + 127)/255 verbatim.
 *
 * The wire `dither` field is FROZEN: lk_color_quant_px and c_quantize_to keep
 * their signatures and ignore it. It must not fork a second algorithm. Both
 * flags therefore produce byte-identical frames, while in-between values
 * still vary with tile position. c_quantize_frame_lut uses the same helper as
 * the plain writer; only its 64-entry colour remap and reserved-bit masking
 * are extra.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

#include "../tools/blue_noise/out/blue_noise_32x32.h"

uint8_t lk_rgb222_pack(uint8_t r, uint8_t g, uint8_t b) {
  uint32_t qr = r > 3u ? 3u : (uint32_t)r;
  uint32_t qg = g > 3u ? 3u : (uint32_t)g;
  uint32_t qb = b > 3u ? 3u : (uint32_t)b;
  return (uint8_t)((qr << 4) | (qg << 2) | qb);
}

lk_rgba lk_rgba_from222(uint8_t v222, uint8_t alpha) {
  lk_rgba o;
  o.r = (uint8_t)(((uint32_t)(v222 >> 4) & 3u) * 85u);
  o.g = (uint8_t)(((uint32_t)(v222 >> 2) & 3u) * 85u);
  o.b = (uint8_t)(((uint32_t)v222 & 3u) * 85u);
  o.a = alpha;
  return o;
}

/* Deterministic channel phases: red (0,0), green (11,13), blue (21,25).
 * Out-of-domain callers fold to channel 0; all engine callers pass 0..2. */
unsigned gfx_blue_noise_threshold(int x, int y, unsigned channel) {
  static const unsigned phase_x[3] = {0u, 11u, 21u};
  static const unsigned phase_y[3] = {0u, 13u, 25u};
  unsigned ch = channel < 3u ? channel : 0u;
  unsigned ix = ((unsigned)x + phase_x[ch]) & 31u;
  unsigned iy = ((unsigned)y + phase_y[ch]) & 31u;
  return (unsigned)g_gyrfalcon_blue_noise_32x32[iy * 32u + ix];
}

/* The shared round-up rule for a byte channel with `levels` output levels
 * (4 for RGB222, 32/64 for RGB565's 5/6/5 bits). Exact input levels have
 * rem == 0 and snap in every tile position. */
static uint32_t c_quant_ch_levels(uint32_t v, unsigned levels,
                                  unsigned threshold) {
  uint32_t q = v * (levels - 1u);
  uint32_t base = q / 255u;
  uint32_t rem = q % 255u;
  if (rem == 0u)
    return base;
  return base + (rem + threshold >= 256u ? 1u : 0u);
}

/* RGB222 channel. Only the public helper can carry a value above 255; keep
 * its pre-existing slow arithmetic byte-for-byte for that domain. */
static uint32_t c_quant_ch_222(uint32_t v, unsigned threshold) {
  if (v > 255u)
    return (v * 3u + 127u) / 255u;
  return c_quant_ch_levels(v, 4u, threshold);
}

/* One working pixel -> packed RGB222 (top two bits zero). The single
 * quantisation used by the public helper, the pure packer, the frame writer
 * and the palette stage. */
static uint8_t c_quant_rgb222(uint32_t r, uint32_t g, uint32_t b, int x,
                              int y) {
  uint32_t qr =
      c_quant_ch_222(r, gfx_blue_noise_threshold(x, y, 0u));
  uint32_t qg =
      c_quant_ch_222(g, gfx_blue_noise_threshold(x, y, 1u));
  uint32_t qb =
      c_quant_ch_222(b, gfx_blue_noise_threshold(x, y, 2u));
  return (uint8_t)((qr << 4) | (qg << 2) | qb);
}

uint8_t lk_color_quant_px(uint32_t r, uint32_t g, uint32_t b, int x, int y,
                          int dither) {
  (void)dither; /* frozen wire field: inert, never a second algorithm */
  return c_quant_rgb222(r, g, b, x, y);
}

/* One RGB888 pixel of the working plane, packed through the same helper as
 * lk_color_quant_px. Used by the frame writer's palette stage. */
static uint8_t c_quant_px_work(const uint8_t *px, int x, int y) {
  return c_quant_rgb222(px[0], px[1], px[2], x, y);
}

/* ---- Packings ----------------------------------------------------------
 *
 * Sizes first: one declaration of the byte cost, so a caller can bound a
 * destination without knowing which packing it picked (and without
 * LK_COLOR_FB_BYTES' baked-in 240x240 assumption). */
int lk_color_pack_bpp(lk_color_pack_t pack) {
  switch (pack) {
  case LK_PACK_RGB222:
    return 1;
  case LK_PACK_RGB565:
    return 2;
  case LK_PACK_RGBA8888:
    return 4;
  }
  return 0; /* not a packing: callers treat the size as 0 and write nothing */
}

size_t lk_color_pack_bytes(lk_color_pack_t pack, int w, int h) {
  int bpp = lk_color_pack_bpp(pack);
  if (bpp <= 0 || w <= 0 || h <= 0)
    return 0u;
  return (size_t)w * (size_t)h * (size_t)bpp;
}

/* The pure per-pixel packers. RGB222 and RGB565 read the same work pixel and
 * apply the same blue-noise policy at (x, y); only their bit packing differs.
 * RGBA8888 copies. All integer, no state: same inputs => same bytes. */
size_t lk_color_pack_px(lk_color_pack_t pack, uint8_t *dst,
                        const uint8_t *work_px, size_t x, size_t y) {
  if (dst == 0 || work_px == 0)
    return 0u;
  switch (pack) {
  case LK_PACK_RGB222:
    dst[0] = lk_color_quant_px(work_px[0], work_px[1], work_px[2], (int)x,
                               (int)y, 0);
    return 1u;
  case LK_PACK_RGB565: {
    int px = (int)x, py = (int)y;
    uint32_t r = c_quant_ch_levels(
        work_px[0], 32u, gfx_blue_noise_threshold(px, py, 0u));
    uint32_t g = c_quant_ch_levels(
        work_px[1], 64u, gfx_blue_noise_threshold(px, py, 1u));
    uint32_t b = c_quant_ch_levels(
        work_px[2], 32u, gfx_blue_noise_threshold(px, py, 2u));
    uint32_t v = (r << 11) | (g << 5) | b;
    dst[0] = (uint8_t)(v & 0xFFu); /* little-endian: low byte first */
    dst[1] = (uint8_t)(v >> 8);
    return 2u;
  }
  case LK_PACK_RGBA8888:
    dst[0] = work_px[0];
    dst[1] = work_px[1];
    dst[2] = work_px[2];
    dst[3] = 255u; /* the working buffer has no alpha plane: fully opaque */
    return 4u;
  }
  return 0u; /* unknown packing: dst untouched */
}

/* Zero [p, p + n) bytes. A plain byte loop so the compiler can still turn the
 * RGB222 aperture-outside spans into the memset this writer always used. */
static void c_zero_bytes(uint8_t *p, size_t n) {
  for (size_t k = 0; k < n; k++)
    p[k] = 0u;
}

/* The frame writer: resolve the aperture once per row, zero everything
 * outside it in the packing's own width, and hand every visible pixel to the
 * ONE pure packer. There is no dither branch and no format-specific second
 * colour decision: the wire flag is frozen and ignored. */
void c_quantize_to(lk_ccanvas *c, lk_color_pack_t pack, uint8_t *dst,
                   size_t dst_stride, int dither) {
  int bpp;
  (void)dither; /* frozen wire field: inert, never a second algorithm */
  if (c == 0 || dst == 0 || c->work == 0)
    return;
  bpp = lk_color_pack_bpp(pack);
  if (bpp <= 0)
    return;
  /* Every pixel is written: draws only ever touch the round aperture, so
   * without the explicit 0 below 21.5% of the destination would be whatever
   * the caller left there. Inside-aperture pixels go through the same
   * packer as a standalone lk_color_pack_px call. */
  for (int y = 0; y < c->h; y++) {
    uint8_t *drow = dst + (size_t)y * dst_stride;
    size_t row_bytes = (size_t)c->w * (size_t)bpp;
    size_t run_lo, run_hi; /* aperture run, in bytes, inclusive of its start */
    long dy = (long)y - (long)LK_COLOR_CY;
    long lo = 0;
    long hi = -1;
    if (dy >= -(long)LK_COLOR_R && dy <= (long)LK_COLOR_R) {
      long dxm = (long)gfx_aperture_halfspan[dy + LK_COLOR_R];
      lo = (long)LK_COLOR_CX - dxm;
      hi = (long)LK_COLOR_CX + dxm;
      if (lo < 0)
        lo = 0;
      if (lo > (long)c->w)
        lo = (long)c->w; /* a canvas narrower than the aperture: no row bytes */
      if (hi > (long)c->w - 1)
        hi = (long)c->w - 1;
    }
    /* Aperture-outside bytes are written 0 in the packing's own width. */
    run_lo = (size_t)lo * (size_t)bpp;
    run_hi = (size_t)(hi + 1) * (size_t)bpp;
    c_zero_bytes(drow, run_lo);
    c_zero_bytes(drow + run_hi, row_bytes - run_hi);
    {
      uint8_t *d = drow + run_lo;
      for (long x = lo; x <= hi; x++, d += (size_t)bpp)
        (void)lk_color_pack_px(pack, d, c_px(c, (int)x, y), (size_t)x,
                               (size_t)y);
    }
  }
}

/* The default destination: the RGB222 panel frame at `c->fb`, and a no-op
 * when the canvas was initialised fb-less (work is the only source of
 * pixels; `fb` is one possible destination). */
void c_quantize_frame(lk_ccanvas *c, int dither) {
  if (c == 0 || c->fb == 0)
    return;
  c_quantize_to(c, LK_PACK_RGB222, c->fb, (size_t)c->stride, dither);
}

/* The output-side palette LUT (the CLUT stage).
 *
 *   v   = code | reserved            (the byte this pixel packs to)
 *   fb  = (lut[v & 0x3f] & 0x3f) | (v & 0xc0)
 *
 * Bits 5..0 are the RGB222 colour code (`rrggbb`); bits 7..6 are RESERVED and
 * unused (see this file's header: they were held for a temporal-dither phase,
 * which is rejected on power grounds). The packed byte is not fully spoken
 * for, but a colour remap has no business deciding what those two bits mean:
 * the entry is masked to 0x3f (a table must not be able to inject them) and
 * the input byte's `v & 0xc0` is ORed straight back through. That is the whole
 * masking rule; there is no third mask.
 *
 * The reserved field is currently always zero in production, because the only
 * other writer of this plane (c_quantize_frame / c_quantize_to) clears the byte
 * to the 6-bit code. Reading the destination byte is what keeps the field
 * alive across this verb: the pack and the remap are ONE pass here precisely
 * because a pack-then-remap pair would have already zeroed the bits it is
 * supposed to preserve. Any future user of the field must be written up in the
 * frame contract (gyrfalcon_color.h) before code starts setting it; nothing in
 * this engine writes bits 7..6 today, and nothing should.
 *
 * Aperture-outside bytes are written 0, exactly as the plain writer leaves
 * them: they are not panel pixels, so there is no per-pixel field to preserve
 * and code 0's entry must not light a border that does not exist. `lut == NULL`
 * is `c_quantize_frame(c, 0)` verbatim — which also leaves bits 7..6 zero,
 * because that is what the plain writer has always done. */
void c_quantize_frame_lut(lk_ccanvas *c, const uint8_t lut[64]) {
  if (lut == 0) {
    /* No table: exactly the plain writer (no-op cases included), and the
     * reserved bits are left as the packer leaves them — zero. */
    c_quantize_frame(c, 0);
    return;
  }
  if (c == 0 || c->fb == 0 || c->work == 0)
    return;
  /* Same aperture walk and same blue-noise pack as c_quantize_to's RGB222
   * arm; the remap and the reserved-field mask are the only extra steps. */
  for (int y = 0; y < c->h; y++) {
    uint8_t *frow = c->fb + (size_t)y * (size_t)c->stride;
    size_t row_bytes = (size_t)c->w;
    long dy = (long)y - (long)LK_COLOR_CY;
    long lo = 0;
    long hi = -1;
    if (dy >= -(long)LK_COLOR_R && dy <= (long)LK_COLOR_R) {
      long dxm = (long)gfx_aperture_halfspan[dy + LK_COLOR_R];
      lo = (long)LK_COLOR_CX - dxm;
      hi = (long)LK_COLOR_CX + dxm;
      if (lo < 0)
        lo = 0;
      if (lo > (long)c->w)
        lo = (long)c->w; /* a canvas narrower than the aperture */
      if (hi > (long)c->w - 1)
        hi = (long)c->w - 1;
    }
    c_zero_bytes(frow, (size_t)lo);
    c_zero_bytes(frow + (size_t)(hi + 1), row_bytes - (size_t)(hi + 1));
    for (long x = lo; x <= hi; x++) {
      uint8_t v = (uint8_t)(c_quant_px_work(c_px(c, (int)x, y), (int)x, y) |
                            (frow[x] & 0xC0u));
      frow[x] = (uint8_t)((lut[v & 0x3Fu] & 0x3Fu) | (v & 0xC0u));
    }
  }
}
