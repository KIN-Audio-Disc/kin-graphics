/* gyrfalcon_internal.h — private surface shared between gyrfalcon translation
 * units. Not installed, not part of the public contract.
 *
 * Everything here is engine plumbing that more than one .c needs: the glyph
 * table, the one blue-noise threshold helper, the single work writer, and the
 * CD physics. Nothing in
 * this header belongs in gyrfalcon.h, which stays the deliberate shared
 * vocabulary for callers. */
#ifndef GYRFALCON_INTERNAL_H
#define GYRFALCON_INTERNAL_H

#include "gyrfalcon_color.h"

/* The MSDF runtime's ABI types are private to this engine's implementation:
 * the installed gyrfalcon headers stay standalone. Sepia's two TUs are
 * compiled into libgyrfalcon from this lane. */
#include <sepia/sepia.h>
#include "gyrfalcon_res.h"
#include "gyrfalcon_ops.h"

/* font_6x8.c — ASCII 32..127, column-major, bit row = (byte >> row) & 1.
 * Read by c_text (ctext.c); the only glyph source in the engine. */
extern const uint8_t font_6x8[96][6];

/* rgb222.c — the ONE threshold source: the generated 32x32 blue-noise tile
 * with fixed channel phases red (0,0), green (11,13), blue (21,25). Shared
 * with prims_ring.c's coverage decision and the golden tests; the tile bytes
 * stay read-only in tools/blue_noise/out/blue_noise_32x32.h. */
unsigned gfx_blue_noise_threshold(int x, int y, unsigned channel);

/* ccanvas.c — canvas plumbing, promoted out of the old single TU because
 * five draw translation units plot through it.
 *   c_px        the one work-buffer address expression (3 bytes/pixel)
 *   c_op_begin  public draw-call counter
 *   c_plot      THE work writer: clip, aperture, composite, dirty bits
 *   c_fill_span the row-specialised writer: same gate and bookkeeping as
 *               c_plot for one accepted span, evaluated once per row
 *   c_fill_col  the column twin (an axis-0 gradient is constant per column)
 */
void c_op_begin(lk_ccanvas *c);
void c_plot(lk_ccanvas *c, int x, int y, lk_rgba s);
/* prims_line.c — the ONE integer distance-to-segment predicate shared with
 * prims_shape.c's native thick-line raster. It answers 255/0 only; the
 * composite and its single c_op_begin live in c_shape_line. */
uint8_t gfx_segment_coverage(int x, int y, int x0, int y0, int x1, int y1,
                             int weight, int cap);

/* gyrfalcon_res.c's MSDF view: a FONT_FACE with HAS_MSDF plus a committed
 * MSDF resource produce a borrowed sepia_font_t and an RGB atlas viewport.
 * No host-side binding, no allocation and no font state outside the store. */
typedef struct {
  sepia_font_t face;      /* glyphs/kerns point into the committed LOD */
  const uint8_t *atlas;   /* RGB888, row-major, into the same LOD */
  int atlas_w, atlas_h;
} gfx_msdf_face_view;

int gfx_res_view_msdf_face(const gfx_res_store *store, uint8_t font,
                           gfx_msdf_face_view *view);

/* The one MSDF 24-byte header predicate, shared by the commit barrier and
 * the draw-time face view. `declared` is the LOD's own byte count, so a
 * header that fits neither the LOD window nor its payload is refused before
 * either reader borrows a glyph or atlas pointer into the pool. */
int gfx_res_msdf_header_ok(const uint8_t *data, uint32_t declared);

/* The one native wire-text entry: resolve the bound face from the caller's
 * store, decode UTF-8, then rasterise through Sepia's one coverage authority. */
int gfx_text_msdf_res(lk_ccanvas *c, const gfx_res_store *store, int x, int y,
                      int font, uint16_t angle_bam16, uint16_t em_q8, int align,
                      const char *text, int n, int tracking_q8, int word_q8,
                      int flags, lk_rgba face, lk_rgba band,
                      int face_on, int band_on, int band_weight,
                      const char **why);
/* The one work-buffer address expression: pixel (x, y) lives 3 bytes in at
 * (y*stride + x)*3. Plot, span fill, clear and the quantiser all come through
 * here, and it is inline so the per-pixel and per-row loops carry no call. */
static inline uint8_t *c_px(lk_ccanvas *c, int x, int y) {
  return c->work + ((size_t)y * (size_t)c->stride + (size_t)x) * 3u;
}
/* Fill [x0, x1) on row `y` with `s`, applying exactly c_plot's gate: canvas
 * box, pushed clip, round aperture, the canvas' blend mode (alpha 0 touches
 * without writing under source-over; an opaque source is a plain store only
 * when no mode is set), one dirty line bit, one bbox union and the exact
 * accepted-pixel count. The span is `int64_t` (not `long`): the engine target
 * is ILP32, where `long` is 32-bit, so `(long)x + (long)w` for an extreme
 * origin is signed-overflow UB exactly like `int`. `int64_t` makes an
 * off-canvas span wrap-free on every ABI, and the writer's own
 * box/clip/aperture intersection then rejects it. */
void c_fill_span(lk_ccanvas *c, int y, int64_t x0, int64_t x1, lk_rgba s);
/* The vertical twin: fill [y0, y1) in column `x`. Same gate/bookkeeping. */
void c_fill_col(lk_ccanvas *c, int x, int64_t y0, int64_t y1, lk_rgba s);

/* prims_rect.c — the ONE rect fill body. `c_rect`, every bar of
 * `c_rect_outline` and `c_round_rect`'s `r <= 0` path come through here, so
 * the box test, the TEXEL rejection, the side ceiling and the paint dispatch
 * exist once and a rounded rect with no radius cannot differ from the plain
 * rect it degenerates to. `x`/`y` are `int64_t` for the outline's derived bar
 * coordinate (`y + h - t`), which leaves `int` for an extreme origin on any
 * ABI. */
void gfx_rect_fill_raw(lk_ccanvas *c, int64_t x, int64_t y, int w, int h,
                       lk_cpaint p);

/* Shipped side ceiling on a rect fill (`gfx_rect_fill_raw`) and on the
 * corner-rounded variant: the colour rasteriser resolves a paint per pixel, so
 * a tight bound caps the O(w*h) work sooner than the pixel count alone would
 * suggest. Moving it moves where a draw no-ops, so it is one number, here. */
#define C_RECT_MAX_SIDE 1024

/* prims_disc.c / prims_round_rect.c — THE disc predicate, in the one form
 * both callers advance it: `rem = r*r - dy*dy` with `*dx` carried across rows.
 * Leaves in `*dx` the largest value with dx*dx <= rem, i.e.
 * floor(sqrt(r*r - dy*dy)), which is exactly the c_disc lattice (gyrfalcon_color.h "Geometry
 * conventions"). `rem(dy)` is unimodal, so the two walks converge in
 * amortised O(1) per row from whatever the previous row left in `*dx`, and
 * c_disc's row span and c_round_rect's corner inset come from this one
 * expression: they cannot disagree about what a radius-r disc is.
 * Precondition: rem >= 0 (both callers keep |dy| <= r). */
static inline void gfx_disc_halfspan(int rem, int *dx) {
  while ((*dx + 1) * (*dx + 1) <= rem)
    (*dx)++;
  while (*dx * *dx > rem)
    (*dx)--;
}

/* ccanvas.c — exact aperture half-span lookup, indexed by `d + LK_COLOR_R`
 * for a one-axis offset d in [-R, R]: entry = floor(sqrt(R^2 - d^2)). It is
 * the same predicate lk_color_visible() evaluates, precomputed so a row or
 * column walk can turn the aperture into one interval instead of one test
 * per pixel. Pinned against the arithmetic predicate by tests/test_color.c. */
extern const uint8_t gfx_aperture_halfspan[2 * LK_COLOR_R + 1];

/* Private inline twin of the public gfxi_clip_test seam (csupport.c keeps the
 * exported wrapper for link-compatible callers). c_plot is per pixel, and the
 * out-of-line call it used to make was measurable: inlining here removes it
 * from the hot path without changing the header's public contract. */
static inline int gfxi_clip_test_inline(int x, int y, int w, int h,
                                        const lk_rect *clip, int clip_depth) {
  if (x < 0 || y < 0 || x >= w || y >= h)
    return 0;
  if (clip_depth > 0) {
    int idx = clip_depth > GFX_CLIP_MAX ? GFX_CLIP_MAX - 1 : clip_depth - 1;
    const lk_rect *r = &clip[idx];
    if (x < r->x || y < r->y || x >= r->x + r->w || y >= r->y + r->h)
      return 0;
  }
  return 1;
}

/* cd_spectrum.c — CD colour physics consumed by the cd_plate.c pixel loop.
 * The negative-control state (cd_perturb) stays file-local: it must live in
 * the same TU as cd_bruton, its only reader, or the hook is a silent no-op. */
extern const uint32_t cd_rcp_q24[129];
uint32_t cd_hash2(uint32_t x, uint32_t y, uint32_t s);
void cd_bruton(uint32_t w, uint32_t *r, uint32_t *g, uint32_t *b);

/* CD physics constants. Defined here (not in cd_spectrum.c) because the loop
 * that consumes them is cd_plate.c: one definition, no duplicated consent.
 * Real CD track pitch in nm: physics, not a knob (the 800..2500 slider
 * range was never a pressing). */
#define CD_PITCH_NM 1600
/* Groove shimmer rings (the track-coherent jitter source). */
#define CD_GROOVE_N 360
/* Fixed tangential skew, Q14 (0.15): coat and grating read oppositely
 * biased halfway vectors, so white streaks and rainbow part on spin. */
#define CD_SKEW_Q14 2458
/* Per-order envelope reciprocal constants K = 255*65536/W (W = 8028,
 * 16056, 24084): each order gets the falloff centred on its own band
 * region (the band-centred part of the old Gaussian, kept; the exp
 * form itself is the cost cut). Tent: env = 255 - min(255,(q*K)>>16). */
#define CD_ENV_K1 2081
#define CD_ENV_K2 1041
#define CD_ENV_K3 694
/* Third-order reciprocal: 43691/131072 = 1/3 within 2.5e-5. */
#define CD_THIRD_NUM 43691
#define CD_THIRD_SHIFT 17

#endif /* GYRFALCON_INTERNAL_H */
