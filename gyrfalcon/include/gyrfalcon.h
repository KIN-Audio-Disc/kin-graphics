/* gyrfalcon.h — Gyrfalcon: the shared surface of the colour rasteriser.
 *
 * Gyrfalcon draws the V1 round panel (LS012B7DD06, 240x240 64-colour RGB 2-2-2
 * on a 6-bit parallel bus, KIN_SPEC §3b/§8) and nothing else: the 1-bit mono
 * rasteriser that shared this tree was retired (see README.md). What lives
 * here is the vocabulary the colour engine and its callers genuinely share —
 * integer geometry, the BAM16 angle convention, the per-frame cost record and
 * the two seams (`gfxi_clip_test`, `gfxi_dirty_stats`) that the colour canvas
 * calls instead of carrying private twins.
 *
 * Freestanding, integer-only, allocation-free: no float, no heap, no RNG, no
 * clock. A frame is a pure function of its draw calls (determinism rules,
 * AGENTS.md §2).
 *
 * Portability note: this header pulls in <stddef.h>/<stdint.h> only, which the
 * freestanding `-nostdlib` wasm32 toolchain provides as compiler headers.
 */
#ifndef GYRFALCON_H
#define GYRFALCON_H

#include <stddef.h>
#include <stdint.h>

/* Binary angle measure (BAM16): LK_TURN units per full turn, 0 = +x
 * (3 o'clock), +16384 = +y (6 o'clock on the y-down screen). */
#define LK_TURN 65536

/* Clip-stack capacity: the deepest rect a canvas can remember. `clip_depth`
 * may exceed this (it counts every balanced push); the deepest *stored* rect
 * then wins, so an over-deep push never over-clips — see c_clip_push. */
#define GFX_CLIP_MAX 8

/* State-scope capacity: the deepest push/pop scope a canvas can open, and
 * deliberately the same number as GFX_CLIP_MAX — a scope saves the clip rect
 * as well as the pen and the blend mode, so a state stack that could nest
 * deeper than the clip stack would describe a clip depth no canvas can hold.
 * `state_depth` never exceeds this: a push at capacity is REFUSED (see
 * c_state_push), unlike a clip push, which counts past capacity and stores
 * nothing — the wire's push op is a PAIR, so a silently accepted ninth scope
 * would have no pop that could tell it apart from the eighth. */
#define GFX_STATE_MAX 8

typedef struct {
  int x, y, w, h;
} lk_rect;

typedef enum { LK_FONT_6X8 = 0 } lk_font_id;

/* ---- The affine transform: 16.16 fixed point, integer only --------------
 *
 * The 2D affine map the wire's `transform` op (opcode 67) carries as a 3x3
 * row-major matrix36. The third row is a constant — the wire's m[6..8] must be
 * exactly {0, 0, 65536}, and an op that says otherwise is REFUSED rather than
 * projected (src/ops_exec.c GFX_OP_TRANSFORM) — so the canvas stores the six
 * entries that can differ:
 *
 *     | a  c  e |        x' = (a*x + c*y + e) / 65536
 *     | b  d  f |        y' = (b*x + d*y + f) / 65536
 *     | 0  0  1 |
 *
 * Vector convention: (x, y) is a POINT, so `e`/`f` are the translation and
 * `a b c d` map the axes. The 16.16 scale is LK_XFORM_ONE: a = d = LK_XFORM_ONE
 * with b = c = e = f = 0 is the identity (lk_xform_identity).
 *
 * THE ROUNDING RULE, stated here once because it is the whole class of bug
 * this op invites: the exact value is one signed integer numerator over
 * LK_XFORM_ONE — (a*x + c*y + e), a single dot product — and it is rounded to
 * the nearest integer ONCE, ties toward +infinity, as (num + LK_XFORM_HALF)
 * floored by LK_XFORM_ONE. Never per coefficient, never per axis, never again
 * on the way to a verb. The one implementation is src/xform.c
 * (lk_xform_map_x / lk_xform_map_y); nothing else in the engine rounds a
 * transformed coordinate. Two roundings disagree by a pixel.
 *
 * The result is SATURATED to the 16-bit vertex domain, [-32768, 32767]. That
 * is not a convenience: it is the domain the vertex verbs take (`int16_t *xy`
 * in c_polygon, `int16_t *pts` in c_curve) and the domain the wire's own
 * vertex fields carry, so a mapped vertex that leaves it is unrepresentable
 * rather than merely far away. Saturation keeps the op drawable and clipped by
 * the existing clip test instead of losing a shape whose other vertices are
 * still on the panel, and it bounds c_line's per-pixel walk. A mirror that
 * reproduces this rule reproduces every pixel. */
#define LK_XFORM_ONE 65536
#define LK_XFORM_HALF 32768

typedef struct {
  int32_t a, b, c, d, e, f;
} lk_xform;

/* The identity: a = d = LK_XFORM_ONE, everything else 0. Mapped through it, an
 * integer vertex is returned unchanged EXACTLY (not approximately: the
 * numerator is a multiple of LK_XFORM_ONE plus LK_XFORM_HALF, so the single
 * rounding lands back on the same integer), which is why "no transform" and
 * "identity transform" are byte-identical frames by arithmetic rather than by
 * a fast path that would hide a broken mapping. */
extern const lk_xform lk_xform_identity;

/* 1 iff `m` is the identity (NULL is not: a caller that wants "no matrix"
 * passes lk_xform_identity's address, so a forgotten initialisation cannot
 * look like "no transform"). Pure: no state, same answer on every host. */
int lk_xform_is_identity(const lk_xform *m);

/* 1 iff `m`'s LINEAR part is the identity — i.e. the map is a pure
 * translation. That is the one non-identity shape an extent-and-angle
 * primitive (ring, arc) can take exactly: the centre is a vertex, while the
 * radius and the BAM16 angles are invariant under a translation. */
int lk_xform_is_translation(const lk_xform *m);

/* 1 iff det(a b; c d) == 0, i.e. the linear part collapses the plane onto a
 * line or a point. Such a matrix maps every vertex onto a set with no area, so
 * no vertex-defined primitive has an interior: the op executor refuses those
 * draws BY NAME while it is in force (src/ops_exec.c) rather than relying on
 * each verb happening to draw nothing. Evaluated by comparing products of
 * magnitudes, so no intermediate can overflow. */
int lk_xform_is_singular(const lk_xform *m);

/* Map one integer vertex through `m`: nearest integer, ties toward +infinity,
 * one rounding, saturated to [-32768, 32767] (see above). `m` NULL maps
 * nothing and returns the coordinate unchanged. Pure and deterministic; the
 * arguments are ints so a caller cannot hand the mapping a coordinate its
 * arithmetic cannot bound. NEVER call this on a glyph box: it rounds a
 * Q16 subpixel origin to an int16 vertex and throws away the fraction the
 * MSDF sampler needs. Text uses lk_xform_map_q16 below. */
int lk_xform_map_x(const lk_xform *m, int x, int y);
int lk_xform_map_y(const lk_xform *m, int x, int y);

/* ---- The similarity sub-domain (wire v8 `text`) -------------------------
 *
 * Sepia has ONE BAM16 angle and ONE Q8 em per run, so a text draw can carry
 * an identity, a pure translation, or an orientation-preserving similarity
 * (rotation + UNIFORM POSITIVE scale: a == d, b == -c, non-singular) exactly.
 * Shear, mirror, non-uniform scale and singular maps are not representable:
 * they are named refusals, never approximations. `lk_xform_similarity` names
 * the reason so a producer learns WHICH assumption failed; NULL is a separate
 * reason rather than being mistaken for the identity.
 *
 * The three recovery helpers are pure and deterministic. `angle_bam16`
 * searches the committed 256-entry Q1.15 sine table (gfx_bam_sin_q15) for the
 * nearest table direction to (a, b), taking the first on a tie; it returns a
 * multiple of 256 BAM16, the resolution that table actually has. `scale_q16`
 * is the integer square root of a^2 + b^2, so the scale is exact at 90-degree
 * entries and within one Q16 LSB elsewhere. Both assume `lk_xform_similarity`
 * answered OK; for NULL or a non-similarity they answer 0 (an unusable angle
 * and scale), which is never mistaken for identity's ONE.
 *
 * `lk_xform_map_q16` moves a Q16 point through the FULL affine (linear part
 * plus e/f), keeping the subpixel fraction. Both outputs are computed from the
 * ORIGINAL inputs before either is written; each uses ONE arithmetic right
 * shift by 16 after its own dot product, never lk_xform_map_*'s int16 round
 * and saturate. NULL maps to the input unchanged. This is the only coordinate
 * mapper a glyph anchor or glyph origin may use. */
typedef enum {
  LK_XFORM_SIMILARITY_OK = 0,
  LK_XFORM_SIMILARITY_SINGULAR,
  LK_XFORM_SIMILARITY_MIRROR,
  LK_XFORM_SIMILARITY_SHEAR,
  LK_XFORM_SIMILARITY_NON_UNIFORM,
  LK_XFORM_SIMILARITY_NULL
} lk_xform_similarity_kind;

lk_xform_similarity_kind lk_xform_similarity(const lk_xform *m);
int lk_xform_is_similarity(const lk_xform *m);
uint16_t lk_xform_angle_bam16(const lk_xform *m);
uint32_t lk_xform_scale_q16(const lk_xform *m);
void lk_xform_map_q16(const lk_xform *m, int64_t x_q16, int64_t y_q16,
                      int64_t *out_x_q16, int64_t *out_y_q16);

/* Per-frame cost record (`dirty_lines` + `panel_bytes` are the flush cost on
 * the line-only parallel bus, `gfx_ops` counts public draw calls,
 * `touched_pixels` counts pixels a draw actually resolved). */
typedef struct {
  int dirty_lines, panel_bytes, gfx_ops, touched_pixels;
} gfx_stats;

/* FNV-1a 64 over a packed framebuffer in memory order (D5): byte-order
 * independent, so identical bytes hash identically on every host. */
uint64_t gfx_hash_frame(const uint8_t *fb, size_t nbytes);

/* Shared BAM16 sine table: sin(2*pi*i/256) * 32767, rounded; i = 64 is +1.
 * Walked by lk_bam_sincos (cd_spectrum.c) and the CD face: index (ang>>8)&0xFF,
 * cos = sin(idx + 64). One definition (bam.c), no drift. */
extern const int16_t gfx_bam_sin_q15[256];

/* Canvas-box + pushed-clip test, shared by every colour pixel writer
 * (csupport.c). `clip_depth` may exceed GFX_CLIP_MAX; the index is clamped to
 * the deepest stored rect. Returns 1 when (x, y) passes. */
int gfxi_clip_test(int x, int y, int w, int h, const lk_rect *clip,
                   int clip_depth);

/* Dirty-mask line count + panel cost (csupport.c). `words` is the caller's
 * dirty-mask word count, `stride` the bytes per dirty line. */
gfx_stats gfxi_dirty_stats(const uint32_t *dirty, int words, int stride,
                           int gfx_ops, int touched_pixels);

#endif /* GYRFALCON_H */
