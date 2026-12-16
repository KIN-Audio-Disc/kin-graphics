/* gyrfalcon_color.h — Gyrfalcon: the V1 colour rasteriser public API.
 *
 * Contract: docs/KIN_SPEC.md §3b (the LS012B7DD06 240x240 64-colour round
 * panel, RGB 2-2-2 on a 6-bit parallel bus) + §8 (the V1-colour column:
 * working colour buffer, then one blue-noise quantisation at the final stage)
 * + §9 O14.
 *
 * Composite-then-quantise split: every draw entry point composites integer
 * source-over into the caller-owned RGB888 working buffer (or whatever
 * `c_blend_mode` last set, see "Compositing mode" below — one composite, one
 * mode field, no second path); the single frame
 * writer `c_quantize_to` packs that work buffer into a destination in one
 * `lk_color_pack_t` format (RGB222 and RGB565 share one blue-noise policy,
 * exact levels snap; RGBA8888 copies for the browser). Nothing else writes
 * a packed frame. The paint vocabulary is `lk_cpaint`
 * (SOLID/TEXEL/GRADIENT/PATTERN). Two verbs take a source instead of a
 * paint: `c_image`, an opaque true-colour blit that consumes packed RGB222
 * directly — the panel's own packing is a legal *source* format as well as the
 * canonical destination, which is the only route to full 64-colour content at
 * any size (TEXEL stops at 16 entries) — and `c_blit_a8`, an 8-bit coverage
 * mask composited in a paint colour, the source kind antialiased text, MSDF
 * glyphs and soft shape masks all resolve to.
 *
 * Freestanding, integer-only, allocation-free. The canvas owns no memory:
 * the caller supplies `work` (stride*h*3 bytes RGB888, the only source of
 * pixels) and, optionally, `fb` (stride*h bytes RGB222, one byte per pixel,
 * low 6 bits `rrggbb`) as one possible destination. `stride == w` (one byte
 * or one pixel per column step).
 *
 * Invariant: **`work` is the only source of pixels; `fb` is one possible
 * destination.** A packing is a packer (`lk_color_pack_px`), never an
 * engine: `c_quantize_to` writes any packing into any caller buffer, and a
 * canvas with `fb == NULL` is legal (c_quantize_frame then no-ops).
 * Adding a format therefore adds a packer, not a second rasteriser.
 *
 * Round aperture: the V1 panel is round (active area φ30.24 mm). Pixel
 * (x, y) shows iff (x-120)^2 + (y-120)^2 <= 120^2 (see `lk_color_visible`).
 * Every colour plot rejects aperture-outside pixels before touching `work`.
 *
 * Cost + flush model (line-only — O13b region addressing is OPEN, so there
 * is no region update here; anything fancier than changed-lines is marked
 * provisional in the docs): one dirty bit per gate line (240 bits), and
 * `panel_bytes == dirty_lines * stride` (240 B per changed line: one
 * MSB+LSB line-pair transfer per O13). Full frame: 240*240 = 57600 B in
 * ~25 ms inside the 30.3 ms floor (fV max 33 Hz).
 */
#ifndef GYRFALCON_COLOR_H
#define GYRFALCON_COLOR_H

#include <stddef.h>
#include <stdint.h>

#include "gyrfalcon.h"

#define LK_COLOR_W 240
#define LK_COLOR_H 240
/* One pixel per column step in both buffers (work row = stride*3 bytes,
 * fb row = stride bytes). */
#define LK_COLOR_STRIDE 240
/* Bytes in one 240x240 RGB222 destination frame.
 *
 * DEPRECATED ALIAS: a fixed, implicit packed-frame size is exactly what welds
 * a packing to the engine. New code sizes a destination with
 * lk_color_pack_bytes(pack, w, h); this macro survives only because the
 * committed golden runner, the dumper and the bench size static RGB222
 * buffers with it. */
#define LK_COLOR_FB_BYTES (LK_COLOR_STRIDE * LK_COLOR_H)       /* 57600 */
#define LK_COLOR_WORK_BYTES (LK_COLOR_STRIDE * LK_COLOR_H * 3) /* 172800 */
/* 240 gate lines need 240 bits; 8 words of 32 cover them. */
#define LK_COLOR_DIRTY_WORDS 8
/* Clip-rect capacity. Must equal GFX_CLIP_MAX (gyrfalcon.h): the shared
 * gfxi_clip_test clamps its index against that bound. */
#define LK_COLOR_CLIP_MAX 8
/* State-scope capacity. Must equal GFX_STATE_MAX (gyrfalcon.h): a scope saves
 * the clip rect as well as the pen, so it can never nest deeper than the clip
 * stack it has to restore. */
#define LK_COLOR_STATE_MAX 8

/* Aperture geometry: centre (120, 120), radius 120 (all in pixels). */
#define LK_COLOR_CX 120
#define LK_COLOR_CY 120
#define LK_COLOR_R 120
#define LK_COLOR_R2 (LK_COLOR_R * LK_COLOR_R) /* 14400 */

/* ---- Packings: a packing is a packer, never an engine -------------------
 *
 * The working buffer is RGB888 and is the only source of pixels. A *packing*
 * turns one working pixel into bytes for one destination. `fb` is merely the
 * first such destination (the RGB222 panel frame); `c_quantize_to` writes any
 * packing into any caller-owned buffer.
 *
 * Byte order is fixed here so every consumer decodes the same bytes on every
 * host (D5):
 *
 *   LK_PACK_RGB222    1 B/px, 6 bits used: `00rrggbb` (red bits 5..4, green
 *                     3..2, blue 1..0; byte = `rrggbb` in the low 6 bits).
 *                     The LS012B7DD06's 6-bit parallel-bus packing. Bits 7..6
 *                     are RESERVED, currently always zero, and never written:
 *                     the per-pixel field they were held for (a
 *                     temporal-dither phase) is rejected on power grounds
 *                     (see rgb222.c — temporal dither dirties every pixel
 *                     every frame and forfeits the dirty-line flush), and
 *                     nothing else may claim them. Any future use has to be
 *                     written up here, in this frame contract, before code
 *                     sets them.
 *   LK_PACK_RGB565    2 B/px, one LITTLE-ENDIAN 16-bit word
 *                     `rrrrrggggggbbbbb`: byte 0 (lower address) holds the
 *                     low byte `gggbbbbb`, byte 1 the high byte `rrrrrggg`.
 *                     The KDP wire / mirror format.
 *   LK_PACK_RGBA8888  4 B/px, byte order R, G, B, A in memory. Alpha is
 *                     always 255 inside the aperture: the working buffer has
 *                     no alpha plane (compositing already resolved it), so a
 *                     packed RGBA pixel is the composited result plus an
 *                     opaque alpha. Pixels outside the aperture are written
 *                     as four zero bytes (nothing shows there).
 *
 * Sizes for one 240x240 frame: RGB222 57,600 B; RGB565 115,200 B; RGBA8888
 * 230,400 B. RGBA8888 is therefore NOT the default destination: it costs
 * roughly twice the largest frame docs/DISPLAY.md §7 budgets (115,200 B for
 * the wire) and four times the panel frame. It exists for hosted consumers
 * (browser / desktop / iOS reference view), which pack into their own
 * buffer via c_quantize_to. The panel frame stays RGB222.
 *
 * One policy packs every destination: RGB222 (0..3/channel) and RGB565
 * (5/6/5 bits) apply the same generated 32x32 blue-noise threshold with fixed
 * channel phases at the destination pixel; RGBA8888 copies the working RGB
 * verbatim. The wire `dither` field is FROZEN and inert in both flags: it must
 * not create a second quantiser. Exact levels still snap in every position.
 */
typedef enum {
  LK_PACK_RGB222 = 0, /* 1 byte/px — the V1 panel frame (the default) */
  LK_PACK_RGB565,     /* 2 bytes/px, little-endian word — KDP wire */
  LK_PACK_RGBA8888    /* 4 bytes/px, R,G,B,A in memory — hosted reference */
} lk_color_pack_t;

/* Bytes per pixel for `pack`; 0 for a value that is not a packing. */
int lk_color_pack_bpp(lk_color_pack_t pack);

/* Destination bytes a w x h frame needs: w*h*lk_color_pack_bpp(pack), or 0
 * for an unknown packing or a non-positive dimension. This is the honest
 * replacement for LK_COLOR_FB_BYTES: bounds follow the packing, not a
 * compiled-in frame size. */
size_t lk_color_pack_bytes(lk_color_pack_t pack, int w, int h);

/* The pure packer seam: pack ONE working pixel (`work_px`, 3 bytes RGB888)
 * at (x, y) into `dst` in `pack`'s byte order, writing exactly
 * lk_color_pack_bpp(pack) bytes and returning that count (0 for an unknown
 * packing, in which case `dst` is not touched). `x`/`y` are the pixel
 * coordinates so the position-dependent blue-noise packers (RGB222, RGB565)
 * can resolve their tile threshold. RGBA8888 ignores them because it copies.
 * No allocation, no state:
 * same inputs => same bytes. */
size_t lk_color_pack_px(lk_color_pack_t pack, uint8_t *dst,
                        const uint8_t *work_px, size_t x, size_t y);

/* Packed RGB222 pixel as stored in `fb`: bits 5..4 red, 3..2 green, 1..0
 * blue, top two bits zero. Channel value 0..3 expands to 0..255 via *85. */
typedef struct {
  uint8_t v; /* rrggbb */
} lk_rgb222;

/* Working pixel: 8-bit channels, alpha 0..255 (0 transparent, 255 opaque).
 * Alpha has no hardware meaning on the panel (KIN_SPEC §8); it exists only
 * so layer blends resolve in the working buffer before quantisation. */
typedef struct {
  uint8_t r, g, b, a;
} lk_rgba;

/* ---- Compositing mode: canvas STATE, read by the one composite ----------
 *
 * Every draw composites through one function (`c_composite` in ccanvas.c) and
 * that function resolves exactly one mode: this state. Set it with
 * `c_blend_mode`; it persists until the next set, across every verb (rect,
 * disc, ring, line, text, blit, image, point) and across frames, and `c_init`
 * starts it at LK_BLEND_SRC_OVER. It is state on the canvas, not a per-call
 * argument, because a blend is a layer property: a caller that has to thread
 * a mode through twelve verbs will get one of them wrong.
 *
 * The numbers are the KDP wire's `blend_mode` payload (ops/ops.json, opcode
 * 0x42) and are FROZEN: 0/1/2 shipped in that table before the engine had a
 * mode, so they keep their positions and everything implemented since is
 * APPENDED. Renumbering would silently re-mean every encoded stream.
 *
 * The blend channels are sRGB and NON-PREMULTIPLIED (W3C Compositing and
 * Blending 9.1), and blending happens in sRGB — never linearised — because
 * the design language was authored against browser behaviour, and a linear
 * MULTIPLY/SCREEN disagrees with that reference on most pixel pairs. Integer
 * only, every division by 255 with +127 first (255*255 lands on 255, not
 * 254), no table, no allocation (D2/D5).
 *
 * The working buffer stores no alpha, so the backdrop of every pixel is
 * OPAQUE (ab == 255). That is what makes the composite below exact rather
 * than approximate, and it is why two wire values stay reserved: SRC and
 * SRC_IN are Porter-Duff operators whose result is only defined against a
 * destination alpha this buffer does not keep.
 *
 *   0  LK_BLEND_SRC            RESERVED — refused, never drawn as SRC_OVER
 *   1  LK_BLEND_SRC_OVER       Co = as*Cs + (1-as)*Cb          (the default)
 *   2  LK_BLEND_SRC_IN         RESERVED — refused, same reason as SRC
 *   3  LK_BLEND_MULTIPLY       B = Cb*Cs
 *   4  LK_BLEND_SCREEN         B = 1 - (1-Cb)*(1-Cs)
 *   5  LK_BLEND_DARKEN         B = min(Cb, Cs)
 *   6  LK_BLEND_LIGHTEN        B = max(Cb, Cs)
 *   7  LK_BLEND_DIFFERENCE     B = |Cb - Cs|
 *   8  LK_BLEND_EXCLUSION      B = Cb + Cs - 2*Cb*Cs
 *   9  LK_BLEND_HARD_LIGHT     B = Cs <= 0.5 ? MULTIPLY(Cb, 2*Cs)
 *                                            : SCREEN(Cb, 2*Cs - 1)
 *  10  LK_BLEND_OVERLAY        HARD_LIGHT with the arguments swapped
 *  11  LK_BLEND_COLOR_DODGE    B = Cb == 0 ? 0 : Cs == 1 ? 1
 *                                          : min(1, Cb/(1-Cs))
 *  12  LK_BLEND_COLOR_BURN     B = Cb == 1 ? 1 : Cs == 0 ? 0
 *                                          : 1 - min(1, (1-Cb)/Cs)
 *  13  LK_BLEND_SOFT_LIGHT     W3C 9.1.10, piecewise at Cs = 0.5
 *  14  LK_BLEND_LIGHTER        Co = min(1, as*Cs + Cb)   (p5 ADD, additive)
 *  15  LK_BLEND_COPY           Co = Cs, ao = as          (p5 REPLACE)
 *  16  LK_BLEND_DESTINATION_OUT Co = (1-as)*Cb, ao = ab*(1-as) (p5 REMOVE,
 *                                                        i.e. ERASE)
 *
 * Every B above is one channel of the separable blend function; the composite
 * that consumes it is Co = as*B + (1-as)*Cb for a blend, and the three
 * non-blend rows state their own closed form. `ao` is resolved but never
 * stored — there is no alpha plane — so COPY at as < 255 keeps the source RGB
 * and loses the alpha (the erase that wants an alpha uses DESTINATION_OUT,
 * whose opaque form lands on black, which is what an erased pixel is in a
 * buffer with no alpha). */
#define LK_BLEND_SRC 0           /* reserved: refused */
#define LK_BLEND_SRC_OVER 1      /* the default, and what every verb had */
#define LK_BLEND_SRC_IN 2        /* reserved: refused */
#define LK_BLEND_MULTIPLY 3
#define LK_BLEND_SCREEN 4
#define LK_BLEND_DARKEN 5
#define LK_BLEND_LIGHTEN 6
#define LK_BLEND_DIFFERENCE 7
#define LK_BLEND_EXCLUSION 8
#define LK_BLEND_HARD_LIGHT 9
#define LK_BLEND_OVERLAY 10
#define LK_BLEND_COLOR_DODGE 11
#define LK_BLEND_COLOR_BURN 12
#define LK_BLEND_SOFT_LIGHT 13
#define LK_BLEND_LIGHTER 14
#define LK_BLEND_COPY 15
#define LK_BLEND_DESTINATION_OUT 16
#define LK_BLEND_MAX LK_BLEND_DESTINATION_OUT

/* Stroke caps and joins carried by stroke_style (0xCE). Closed rings and arcs
 * have no endpoints, so these are pen state and push/pop scope today; an open
 * stroked path that consumes them must cite these constants, not new numbers. */
#define LK_CAP_BUTT 0
#define LK_CAP_ROUND 1
#define LK_CAP_SQUARE 2
#define LK_CAP_MAX LK_CAP_SQUARE
#define LK_JOIN_MITER 0
#define LK_JOIN_ROUND 1
#define LK_JOIN_BEVEL 2
#define LK_JOIN_MAX LK_JOIN_BEVEL

typedef enum {
  LK_CSOLID = 0,
  LK_CTEXEL = 1,
  LK_CGRADIENT = 2,
  LK_CPATTERN = 3
} lk_cpaint_kind;

/* PATTERN selector residues. Every selector is a function of the pixel
 * indices only — the residue the retired 1-bit `paint.c` adopted
 * (`(x ^ y) & 1`) kept verbatim as selector 0 — so a pattern is identical on
 * every host, frame after frame (D2/D5). "on" pixels composite `solid`
 * through the canvas' blend mode (source-over unless `c_blend_mode` set
 * another); "off" pixels resolve to transparent black and leave the
 * working buffer untouched (they are still visited, so they count in
 * `touched_pixels`). Out-of-range selectors mask to 2 bits (never an error).
 *
 * Unlike TEXEL (which only `c_blit` can read), a pattern resolves in
 * `c_paint_at`, so EVERY verb that samples a paint honours it — c_rect,
 * c_rect_outline, c_disc, c_line, c_ring, c_arc — for the cost of one CPU
 * AND per pixel. Nothing rejects it; c_text (explicit fg/bg) and c_blit
 * (TEXEL only) are the two verbs that take a colour/palette, not a paint. */
#define LK_CPAT_CHECKER 0 /* (x ^ y) & 1        — 50% checkerboard */
#define LK_CPAT_HSTRIPE 1 /* y & 1              — 1px horizontal rules */
#define LK_CPAT_VSTRIPE 2 /* x & 1              — 1px vertical rules */
#define LK_CPAT_DOTS 3    /* !((x|y) & 1)       — 25% dot lattice */
#define LK_CPAT_MAX 3

typedef struct {
  uint8_t kind; /* lk_cpaint_kind; unknown values render transparent black */
  uint8_t axis; /* GRADIENT: 0 horizontal (t = x/239), else vertical */
  uint8_t bpp;  /* TEXEL: source bits per pixel, 1/2/4 (else blit draws nil) */
  uint8_t trans_on;   /* TEXEL: nonzero => palette index trans_idx is skipped */
  lk_rgba solid;      /* SOLID / PATTERN ink (alpha composites) */
  lk_rgba lo, hi;     /* GRADIENT endpoints across the full 240 span */
  const lk_rgba *pal; /* TEXEL palette, 1u << bpp entries (caller-owned) */
  uint8_t trans_idx;  /* TEXEL transparent palette index */
  uint8_t pattern;    /* PATTERN: LK_CPAT_* selector (masked to 2 bits) */
} lk_cpaint;

/* ---- The pen: the canvas state a draw reads instead of an argument ------
 *
 * The pen is canvas STATE exactly like the clip stack and `blend`: it survives
 * any number of draws, it is not a draw (no pixel, no `gfx_ops` count), and
 * the wire's `fill`/`no_fill`/`stroke`/`no_stroke`/`pen_alpha` state ops write
 * it. It is the reason a NEW draw op carries no colour: `ring` and `arc` take
 * their stroke colour and thickness from here, so there is nothing on the wire
 * to disagree with the pen.
 *
 * DEFAULTS, and what they are for: FILL ON, STROKE OFF, ALPHA 255. A working
 * buffer has no alpha and no "no ink" colour, so "fill is enabled" has to mean
 * a colour is live (channels 0,0,0, i.e. black) from c_init onwards; "stroke is OFF"
 * is what lets a stroking draw promise to draw NOTHING rather than borrow the
 * fill colour or a default one (ops/ops.json `no_stroke`); and ALPHA 255 is
 * what makes the pen paint OPAQUE by default, which is the only default that
 * leaves every frame drawn before the alpha existed byte-identical (the
 * un-alpha'd `gfx_rgb565_to_rgba` answers 255, so the default alpha adds
 * nothing to and removes nothing from any pixel). Weight therefore starts at 0
 * too: with the stroke off there is no thickness to honour, and 0 is the value
 * that draws nothing if a caller reads it anyway.
 *
 * ALPHA is ONE field for BOTH halves of the pen, and it is deliberately not a
 * field on the `fill` and `stroke` wire payloads: those are frozen (appending
 * a byte would shift every following field of every frame that uses them, a
 * wire VERSION break for an additive capability), so the alpha travels in its
 * own state op, `pen_alpha` (ops/ops.json opcode 80), and lives here as the
 * one number every pen-consuming draw multiplies its coverage by - ring, arc,
 * ellipse, polygon, curve, pen_rect and pen_disc all read it through
 * c_pen_alpha at the single place the pen becomes a paint (src/ops_exec.c
 * pen_paint). Setting it enables NOTHING: no_fill/no_stroke keep it stored for
 * the next enable exactly as they keep the colours, and alpha 0 is legal state
 * that composites as zero coverage rather than being refused.
 *
 * COLOUR IS HELD AT 8 BITS PER CHANNEL, and that is deliberate: the ink a
 * pen-consuming draw paints IS the colour a producer set, byte for byte. The
 * wire has TWO ways in — `fill`/`stroke` carry an RGB565 word (the legacy
 * path, and the one the payloads are frozen around) and `pen_rgb888` (opcode
 * 83) carries three u8 channels — and both land in the same three fields
 * here. A 565 word is widened ONCE, in the setter (c_pen_fill/c_pen_stroke),
 * by the same gfx_rgb565_to_rgba the paint path used before the pen stored
 * 8-bit channels; because 565 -> 8-bit -> 565 is an exact identity over all
 * 65,536 words (gfx_rgb565_to_rgba's widening reproduces its own high bits),
 * the legacy path is byte-identical — c_pen_fill_colour still answers the very
 * word it was given — while an 8-bit token cannot lose the low bits that the
 * 565 packing used to discard. THAT LOSS WAS NOT A ROUNDING DETAIL: leafOS's
 * inks are 8-bit tokens its Look page edits at runtime, and (80,140,255)
 * became (82,142,255) through 565, which on an RGB222 panel with error
 * diffusion flips dither decisions and moved 5,322 work-buffer bytes and 84
 * panel bytes across five paint sites. There is ONE authority per fact: the
 * pen stores channels, and the 565 view is a projection of them
 * (c_pen_fill_colour / c_pen_stroke_colour) that the PAINT path never uses.
 *
 * There is no `c_pen_*` draw verb: the pen is what a draw READS, so a
 * fill-driven or stroke-driven op reads these fields, and the accessors
 * declared with the pen verbs below are the read side (the op executor uses
 * them today, which is why the pen has no private twin). */
typedef struct {
  uint8_t mask;           /* LK_STYLE_* bits; bits 3..7 are reserved */
  uint8_t fill_r, fill_g, fill_b, fill_a;
  uint8_t stroke_r, stroke_g, stroke_b, stroke_a;
  uint8_t text_r, text_g, text_b, text_a;
  uint8_t stroke_weight;      /* whole pixels; 0 draws nothing */
  uint8_t text_stroke_weight; /* glyph stroke band, in whole pixels */
  uint8_t stroke_cap;         /* LK_CAP_* */
  uint8_t stroke_join;        /* LK_JOIN_* */
} lk_pen;

/* The pinned 12-byte Sepia shadow record. It is canvas STATE (wire op
 * text_shadow 0xD5), never a text payload field, and is saved by push/pop. */
typedef struct {
  uint8_t enable;
  uint8_t colour;     /* 0 fill, 1 stroke, 2 text ink */
  uint8_t opacity;
  uint8_t reserved;   /* must be 0 */
  uint16_t angle_bam16;
  int16_t distance_q8;
  uint16_t blur_q8;
  int16_t grow_q8;
} lk_text_shadow;

_Static_assert(sizeof(lk_text_shadow) == 12U,
               "the native shadow state is Sepia's pinned 12-byte ABI");

/* v6 style mask. Bits 3..7 are RESERVED and a set reserved bit is refused
 * all-or-nothing by c_pen_set_style_v6 before anything is written. */
#define LK_STYLE_FILL_ON        0x01U
#define LK_STYLE_STROKE_ON      0x02U
#define LK_STYLE_TEXT_STROKE_ON 0x04U
#define LK_STYLE_MASK_KNOWN     0x07U

/* One state scope, saved verbatim by c_state_push and restored by
 * c_state_pop: the pen, the compositing mode, the clip rect in force and the
 * affine transform matrix.
 *
 * Still NOT in the snapshot, named here so the scope cannot be quietly
 * incomplete later: rect/ellipse mode (no canvas field, no op yet). When it
 * lands, its canvas field joins this struct and every open scope covers it by
 * construction. The transform matrix DID land (src/xform.c) and its field
 * (`xform` below) is in the snapshot for exactly that reason: a matrix a push
 * saved and a pop forgot would leave push/pop silently unable to restore it,
 * and "silently" is the one thing this stack is not allowed to be.
 *
 * The pen's ALPHA needs no field of its own here, and that is the point: it
 * lives in lk_pen (`pen.alpha`), and c_state_push copies lk_pen VERBATIM, so
 * `scope->pen = c->pen` already saves it and `c->pen = scope->pen` already
 * restores it. A second alpha field in lk_cstate is exactly how a snapshot
 * falls out of step with the state it claims to save — so there is none, and
 * tests/test_pen_alpha.c proves a push/modify/pop restores the alpha by frame
 * hash rather than by reading the field back. */
typedef struct {
  lk_pen pen;
  lk_text_shadow shadow; /* wire 0xD5 state in force at push */
  int blend;        /* LK_BLEND_* in force at push */
  lk_xform xform;   /* the affine matrix in force at push (lk_xform,
                     * gyrfalcon.h); identity unless c_xform_set set one */
  int clip_depth;   /* clip_depth at push: pop unwinds back to exactly this */
  lk_rect clip_top; /* the rect in force at push (clip[clip_depth - 1]);
                     * unused when clip_depth == 0. Kept as a RECT, not just a
                     * depth, so a pop restores the scope's clip exactly even
                     * when a clip_reset inside the scope unwound past it and a
                     * later clip overwrote the slot it came from. */
} lk_cstate;

typedef struct {
  int w, h, stride; /* stride = w (pixels per row) */
  uint8_t *work;    /* CALLER-owned RGB888, stride*h*3 bytes — never owned;
                     * the only source of pixels */
  uint8_t *fb;      /* OPTIONAL caller-owned RGB222 destination, stride*h
                     * bytes; written only by c_quantize_frame. NULL is
                     * legal: the canvas then renders into `work` only and
                     * c_quantize_frame no-ops (pack with c_quantize_to). */
  uint32_t dirty_lines[LK_COLOR_DIRTY_WORDS]; /* 1 bit / gate line */
  int dirty_line_count; /* maintained incrementally (cost) */
  lk_rect dirty_rect;   /* union bbox; w == 0 => empty (debug only: the
                         * flusher is line-only, O13b stays OPEN) */
  lk_rect clip[LK_COLOR_CLIP_MAX];
  int clip_depth; /* balanced push/pop count; may exceed LK_COLOR_CLIP_MAX
                   * (pushes past capacity store no rect — never overwrite) */
  lk_text_shadow shadow; /* wire 0xD5; all-zero/off at c_init */
  lk_pen pen;     /* fill/stroke state every pen-driven draw reads; c_init
                   * starts at fill ON, stroke OFF (see lk_pen) */
  lk_xform xform; /* the affine matrix every VERTEX-defined draw maps its
                   * vertices through (src/xform.c, gyrfalcon.h). Canvas
                   * state: c_init starts at lk_xform_identity, c_xform_set /
                   * c_xform_reset write it, and c_state_push snapshots it. An
                   * identity matrix is EXACT for every integer vertex, so a
                   * frame that never sets one is byte-identical to a frame
                   * from before this field existed. */
  lk_cstate state[LK_COLOR_STATE_MAX]; /* push/pop scopes, innermost last */
  int state_depth; /* scopes currently open: 0..LK_COLOR_STATE_MAX, never over */
  int blend;          /* LK_BLEND_*: the compositing mode every draw uses.
                       * Set by c_blend_mode; c_init starts at SRC_OVER. */
  int gfx_ops;        /* public draw calls this frame */
  int touched_pixels; /* work pixels composited this frame */
} lk_ccanvas;

int c_pen_set_text_shadow(lk_ccanvas *c, lk_text_shadow s);
lk_text_shadow c_pen_text_shadow(const lk_ccanvas *c);


/* Round-aperture predicate: 1 iff the pixel shows on the round V1 panel. */
int lk_color_visible(int x, int y);

/* Channel pack/unpack: pack clamps each channel to 0..3; expand maps
 * 0..3 -> {0, 85, 170, 255} (ch*85, the kin-emu dump mapping too). */
uint8_t lk_rgb222_pack(uint8_t r, uint8_t g, uint8_t b);
lk_rgba lk_rgba_from222(uint8_t v222, uint8_t alpha);

/* Paint constructors (all integer, all deterministic). */
lk_cpaint lk_cpaint_solid(lk_rgba fg);
lk_cpaint lk_cpaint_gradient(lk_rgba lo, lk_rgba hi, int axis);
lk_cpaint lk_cpaint_texel(const lk_rgba *pal, int bpp, int trans_on,
                          uint8_t trans_idx);
lk_cpaint lk_cpaint_pattern(lk_rgba fg, int pattern);

/* NULL-canvas contract: every draw entry point below no-ops on NULL `c`.
 * Precondition: callers keep geometry inside `int` range; only clipping and
 * the round aperture are guaranteed by the engine.
 *
 * c_init owns no memory and never writes either buffer. `work` (w*h*3 bytes
 * RGB888) is required; `fb` (w*h bytes RGB222) is one possible destination
 * and may be NULL — that is the canonical de-welded shape:
 *   c_init(&c, work, NULL, w, h); ...draw...;
 *   c_quantize_to(&c, LK_PACK_RGB565, dst, stride, dither);
 * The canvas state, the cost record and the dither path are identical
 * whether or not a permanent packed buffer exists. */
void c_init(lk_ccanvas *c, uint8_t *work, uint8_t *fb, int w, int h);
void c_clear(lk_ccanvas *c, lk_rgba col); /* opaque fill, alpha ignored */
void c_dirty_reset(lk_ccanvas *c);
gfx_stats c_stats_get(const lk_ccanvas *c);

/* ---- Partial-flush accessors -------------------------------------------
 *
 * `dirty_lines` is the canvas' validating bitmap of gate lines: bit `y &
 * 31` of word `y >> 5` is set the first time a draw accepts a pixel on gate
 * line `y`, and it is never cleared until c_dirty_reset. A consumer that
 * ships only changed lines over the panel bus walks the bitmap and relays a
 * line iff its bit is set — the bitmap is the authority, so `panel_bytes ==
 * c_dirty_lines(c) * stride` is the exact bus cost. `c_dirty_lines` returns
 * the incrementally maintained count (the golden runner checks it against a
 * popcount of the bitmap for every scene); `c_dirty_rect` copies the bounding
 * box of everything accepted since the last reset (telemetry/debug — the
 * shipped flush is line-only, O13b region addressing stays OPEN). Neither
 * touches the canvas; a NULL canvas reads as 0 / an empty rect.
 *
 * Deliberately NOT a quantiser filter: `fb` stays the canonical full frame
 * for every byte, including the zeroed aperture-outside pixels, so
 * c_quantize_frame never skips a line. */
int c_dirty_lines(const lk_ccanvas *c);
void c_dirty_rect(const lk_ccanvas *c, lk_rect *out);
/* Clip stack: a push intersects with the innermost rect (and the canvas box)
 * and stores the result; a pop drops one level. A push at LK_COLOR_CLIP_MAX
 * is REFUSED (returns 0) without moving depth or a stored rect: `clip_depth`
 * is always a valid index into clip[], so a legal clip; push; clip cannot
 * ratchet past the array across frames. */
int c_clip_push(lk_ccanvas *c, lk_rect r);
void c_clip_pop(lk_ccanvas *c);

/* The `which` selector of the wire's pen_rgb888 op (83) and of
 * c_pen_set_rgb888. The wire's u8 IS this value — the op names the HALF of
 * the pen it writes, because the pen has two colours and a single setter for
 * both would silently move the one the producer did not name. Any value
 * outside this pair is refused (counted and named by the executor), never
 * applied to a half that does not exist. */
#define LK_PEN_INK_FILL 0
#define LK_PEN_INK_STROKE 1

/* Pen writes (the lk_pen fields above). NULL canvas no-ops. `weight` is
 * clamped to 0..255, which is the whole u8 domain the wire carries: the clamp
 * is not a truncation, and a weight of 0 means "draws nothing" rather than
 * "thin default" — see c_ring's `t <= 0` gate, which is the one place that
 * rule lives. The colour is kept when the pen is switched off, so the next
 * enable op may set only what changed.
 *
 * `colour565` is the LEGACY path's type: the word is widened to 8-bit channels
 * once, here, with gfx_rgb565_to_rgba — the same widening the paint path
 * performed before the pen stored channels — so a frame drawn through `fill` /
 * `stroke` is byte-identical to what it drew before, and its colour round-trips
 * 565 -> channels -> 565 exactly. A producer holding 8-bit ink (a palette
 * token it sets at runtime) must NOT take this path: c_pen_set_rgb888 is the
 * one that cannot quantise. */
void c_pen_fill(lk_ccanvas *c, uint16_t colour565);
void c_pen_no_fill(lk_ccanvas *c);
void c_pen_stroke(lk_ccanvas *c, uint16_t colour565, int weight);
void c_pen_no_stroke(lk_ccanvas *c);

/* THE 8-BIT COLOUR WRITE — the engine half of the wire's pen_rgb888 (opcode
 * 83). `which` is LK_PEN_INK_FILL or LK_PEN_INK_STROKE and `r`/`g`/`b` are
 * clamped to 0..255, which is the whole domain the wire's three u8 fields
 * carry (not a truncation). Returns 1 when the colour was written and 0 when
 * `which` names neither half, having written NOTHING — the refusal is the
 * caller's to count and name (src/ops_exec.c GFX_OP_PEN_RGB888), and it is
 * returned rather than ignored because "a colour went to a half that does not
 * exist" is exactly the kind of quiet no-op this executor promises never to
 * emit. It ENABLES NOTHING: an rgb888 write after `no_fill` leaves the fill
 * off and the colour stored for the next `fill`, exactly as pen_alpha's
 * coverage waits for its enable. */
int c_pen_set_rgb888(lk_ccanvas *c, int which, int r, int g, int b);

/* The pen's alpha — ONE number for both halves, 0..255, DEFAULT 255. `alpha`
 * is clamped to that domain, which is the whole u8 the wire's pen_alpha op
 * carries: the clamp is not a truncation, and 0 is stored as 0 (zero coverage,
 * which composites as nothing) rather than being nudged to a visible value.
 *
 * This op ENABLES NOTHING. Setting the alpha does not turn the fill or the
 * stroke on: a stroking draw after `no_stroke` + a pen_alpha still draws
 * NOTHING, and the stored alpha waits for the next `stroke`/`fill`, exactly as
 * the colours do. Alpha is the coverage a pen-consuming draw multiplies its
 * ink by, not a fifth enable bit.
 *
 * It is NOT a payload field on `fill` or `stroke`: those wire payloads are
 * frozen (appending a byte moves every following field of every frame that
 * uses them, which is a wire version break for an additive capability), so the
 * alpha has its own state op (ops/ops.json `pen_alpha`, opcode 80). Because it
 * is a plain lk_pen field, c_state_push/c_state_pop carry it with the rest of
 * the pen — see lk_pen and lk_cstate. */
void c_pen_set_alpha(lk_ccanvas *c, int alpha);

/* Stroke style from the wire's stroke_style (0xCE). cap/join are validated
 * against LK_CAP_MAX/LK_JOIN_MAX; blend 0 means INHERIT the canvas mode, and
 * otherwise only SRC_OVER, LIGHTER (ADD), MULTIPLY and SCREEN are accepted.
 * An invalid field refuses the whole op: no partial style is written. The
 * mode is applied to stroke pixels only; fills keep the canvas blend.
 * Returns 1 on success, 0 on refusal (the executor names the refusal). */
int c_pen_set_style(lk_ccanvas *c, int cap, int join, int blend);
int c_pen_set_style_v6(lk_ccanvas *c,
                       uint8_t mask, uint8_t fill_r, uint8_t fill_g,
                       uint8_t fill_b, uint8_t fill_a, uint8_t stroke_r,
                       uint8_t stroke_g, uint8_t stroke_b, uint8_t stroke_a,
                       uint8_t text_r, uint8_t text_g, uint8_t text_b,
                       uint8_t text_a, uint8_t stroke_weight,
                       uint8_t text_stroke_weight, uint8_t cap, uint8_t join,
                       uint8_t blend);
int lk_stroke_blend_supported(int blend);
int c_pen_stroke_cap(const lk_ccanvas *c);
int c_pen_stroke_join(const lk_ccanvas *c);
int c_pen_stroke_blend(const lk_ccanvas *c);


/* Pen reads (the draw side). A NULL canvas reads as "no ink": fill disabled,
 * stroke disabled, both colours 0, weight 0. */
int c_pen_fill_enabled(const lk_ccanvas *c);
int c_pen_stroke_enabled(const lk_ccanvas *c);
int c_pen_stroke_weight(const lk_ccanvas *c);

/* THE PAINT-SIDE COLOUR READ, and the only colour a draw may use: the pen's
 * stored 8-bit channels as a full lk_rgba with a = 255 (the pen's coverage is
 * its own field, applied by src/ops_exec.c pen_paint). Exact by construction —
 * no widening, no quantisation, no second conversion — so it answers the very
 * triple c_pen_set_rgb888 was handed and the very triple a 565 word widened to.
 * Every pen-consuming draw (ring, arc, ellipse, polygon, curve, pen_rect,
 * pen_disc) reads its ink through here; a NULL canvas reads opaque black, the
 * pen's own default. */
lk_rgba c_pen_fill_rgba(const lk_ccanvas *c);
lk_rgba c_pen_stroke_rgba(const lk_ccanvas *c);

/* THE 565 VIEW, and NOT a paint path: the stored channels projected back to
 * the RGB565 word the legacy wire field carries. For a pen set through
 * `fill`/`stroke` this answers the word it was given (565 -> channels -> 565
 * is an exact identity), which is what keeps the legacy tests and any producer
 * that echoes the wire honest. For a pen set through c_pen_set_rgb888 it is
 * LOSSY BY DEFINITION — 8-bit ink need not be a 565 expansion — so it is
 * reported for completeness and MUST NOT be handed to a verb: doing so is the
 * 565 quantisation this whole mechanism exists to remove. */
uint16_t c_pen_fill_colour(const lk_ccanvas *c);
uint16_t c_pen_stroke_colour(const lk_ccanvas *c);

/* v6 style read side. The mask gates every ink-consuming draw; the alpha is
 * already in each RGBA triple, so there is no shared pen alpha to apply and
 * no per-stroke blend: c->blend is the one compositing authority. */
uint8_t c_pen_mask(const lk_ccanvas *c);
int c_pen_text_stroke_enabled(const lk_ccanvas *c);
int c_pen_text_stroke_weight(const lk_ccanvas *c);
lk_rgba c_pen_text_rgba(const lk_ccanvas *c);
lk_rgba c_pen_text_stroke_rgba(const lk_ccanvas *c);
/* 0..255, DEFAULT 255. The read side of c_pen_set_alpha; every pen-consuming
 * draw (ring, arc, ellipse, polygon, curve, pen_rect, pen_disc) takes its
 * coverage from here, through src/ops_exec.c's one pen_paint helper, so a draw
 * that forgot it would be a visible omission in a byte comparison and not a
 * silent one. A NULL canvas reads 0, like the other read accessors: no canvas
 * means no ink, and the dispatcher refuses a pen-driven draw before the value
 * can matter. */
int c_pen_alpha(const lk_ccanvas *c);

/* State stack: a bounded, frame-scoped scope over the pen, the blend mode, the
 * affine transform matrix and the clip rect — the canvas half of the wire's
 * push/pop pair (lk_cstate above is what one scope holds).
 *
 * `c_state_push` saves the current state and returns 1; at LK_COLOR_STATE_MAX
 * it returns 0 having written NOTHING and moved no pixel. That refusal is a
 * different answer from c_clip_push's, and deliberately so: the clip stack
 * counts past capacity and stores nothing (a deeper clip can only ever be
 * looser), but a scope is a PAIR, so an accepted ninth push would be
 * indistinguishable from the eighth on the single pop that follows it. The
 * caller owns the "counted and named" half — src/ops_exec.c reports the
 * refusal and keeps the frame running.
 *
 * `c_state_pop` restores the innermost scope and returns 1, or returns 0 on an
 * empty stack having changed nothing (the executor refuses a pop below the
 * frame's base depth before it ever gets here). Restoring the clip is exact: a
 * deeper stack is unwound with c_clip_pop until the saved depth is reached,
 * and a shallower one — which the wire cannot produce, because the executor
 * floors `clip_reset` at the innermost open scope, but which a direct caller of
 * c_clip_pop can — is re-seated from the saved rect rather than re-pushed,
 * because a push would intersect with a rect that is not the one being
 * restored. */
int c_state_push(lk_ccanvas *c);
int c_state_pop(lk_ccanvas *c);

/* Transform: the affine matrix every subsequent VERTEX-defined draw maps its
 * vertices through, and wire v8's text maps its Q16 glyph POINTS through —
 * the canvas half of the wire's `transform`/`transform_reset` pair (opcodes
 * 67/68, ops/ops.json). Canvas STATE, exactly like the pen and the blend mode:
 * it survives any number of draws, it neither writes a pixel nor counts in
 * `gfx_ops`, c_init starts it at lk_xform_identity (gyrfalcon.h), and it is
 * part of what c_state_push saves.
 *
 * WHICH PRIMITIVES TAKE IT, because this is the part a sketch author needs
 * before writing a frame they cannot debug:
 *
 *   MAPPED (the shape is defined by vertices, so the matrix moves them and the
 *   verb is otherwise untouched): `line`, `triangle`, `polygon` (78), `curve`
 *   (79) — for the curve the CONTROL POINTS are mapped before tessellation, so
 *   the flatness tolerance stays a device-space bound. `ring`/`arc` take it
 *   too, but only when the map is a pure translation (lk_xform_is_translation):
 *   a translation moves the centre and leaves the radius and the BAM16 angles
 *   exactly invariant.
 *
 *   `text` TAKEs an identity, a pure translation or an orientation-preserving
 *   similarity (lk_xform_is_similarity): the aligned anchor and every glyph
 *   origin move as Q16 points (lk_xform_map_q16), the matrix angle composes
 *   with run.angle_bam16, and the recovered uniform scale multiplies em and
 *   the band/shadow distances. A shear, mirror, non-uniform scale or singular
 *   matrix is named-refused — Sepia has one angle and one em, so those maps
 *   are not exactly representable. An identity run is byte-identical to no
 *   transform; push/pop restores the pre-scope matrix.
 *
 *   REFUSED BY NAME under a non-identity matrix (the shape is defined by an
 *   axis-aligned EXTENT, and a rotation turns a span into a shear that needs
 *   inverse mapping — a different rasteriser): `fill_rect`, `round_rect`,
 *   `circle`, `ellipse`, `blit`, `cd_disc`, and `ring`/`arc` once the map has a
 *   scale or a rotation (the radius is an extent: a non-uniform one makes an
 *   ellipse, and a rotation would have to move the absolute angles). The
 *   refusal is counted and named per emission in the frame result — never
 *   drawn untransformed, and never drawn as a default shape.
 *
 * A SINGULAR matrix (determinant 0, lk_xform_is_singular) is legal state; while
 * it is in force every vertex-defined draw is refused by name, because a
 * collapsed vertex set has no interior.
 *
 * `c_xform_set` copies the six entries verbatim (a singular matrix included:
 * the gate belongs at the op boundary, not in two places); `c_xform_reset`
 * restores the identity and is harmless when no transform is active; `c_xform`
 * reads the matrix in force, and reads the identity for a NULL canvas. NULL
 * canvas no-ops on both writers. */
const lk_xform *c_xform(const lk_ccanvas *c);
void c_xform_set(lk_ccanvas *c, const lk_xform *m);
void c_xform_reset(lk_ccanvas *c);

/* Compositing mode for every subsequent draw (LK_BLEND_*, "Compositing mode"
 * above). Canvas STATE, like the clip stack: it survives any number of draws
 * and lasts until the next call. Not a draw, so it neither writes a pixel nor
 * counts in `gfx_ops` — exactly like c_clip_push/c_clip_pop.
 *
 * A value this build does not composite — an unknown int, or one of the two
 * reserved wire values — is REFUSED: the call returns with the canvas keeping
 * the mode it already had. It is never coerced to source-over, because a
 * caller or mirror that asked for a mode the engine does not have needs to
 * learn that, and plausible-looking source-over pixels are how that lesson
 * gets lost. NULL canvas no-ops. */
void c_blend_mode(lk_ccanvas *c, int mode);

/* 1 iff `mode` is a mode this build actually composites; 0 for the reserved
 * and the unknown. The ONE authority: c_blend_mode refuses on it and the op
 * executor (src/ops_exec.c) skips a wire mode on it with a named reason, so
 * "drawable" cannot mean two different things in two places. Pure: no state,
 * same answer on every host. */
int lk_blend_mode_supported(int mode);

/* Resolve a non-texel paint at (x, y): SOLID returns solid; GRADIENT
 * interpolates lo->hi with t = (x*255)/239 (axis 0) or (y*255)/239. */
lk_rgba c_paint_at(lk_cpaint p, int x, int y);

/* BAM16 unit vector: `ang` is BAM16 (LK_TURN per full turn, 0 = +x/3
 * o'clock, +16384 = +y/6 o'clock on the y-down screen). Outputs are Q16.16
 * components sampled from the committed 256-entry sine table gfx_bam_sin_q15
 * (index (ang>>8)&0xFF, cos = sin(ang + 16384)), scaled x2 so table entry
 * 32767 maps to 65534. Integer-only, deterministic (D2/D5); NULL outputs
 * are skipped. Polar menu geometry walks its arc through this helper instead
 * of adding libm. */
void lk_bam_sincos(int ang_bam, int32_t *sin_q16, int32_t *cos_q16);

void c_rect(lk_ccanvas *c, int x, int y, int w, int h, lk_cpaint p);
void c_disc(lk_ccanvas *c, int cx, int cy, int r, lk_cpaint p);

/* Filled ellipse with independent radii — the lattice rule above with the axes
 * scaled apart, NOT a second circle rule. The pixel at offset (dx, dy) from
 * the centre shows iff
 *
 *     dx*dx*ry*ry + dy*dy*rx*rx <= rx*rx*ry*ry
 *
 * evaluated exactly in 64 bits (src/prims_ellipse.c justifies route (a): the
 * per-row half-span, rather than an incremental walk). Divide through by
 * rx*rx*ry*ry and the test is (dx/rx)^2 + (dy/ry)^2 <= 1; at rx == ry == r it
 * is exactly the disc predicate, so **`c_ellipse(cx, cy, r, r, p)` is
 * BYTE-IDENTICAL to `c_disc(cx, cy, r, p)`** for every r >= 1 — same pixels,
 * same spans, same dirty record, same touched count (tests/test_ellipse.c
 * compares the work buffers). The one documented exception is r == 0, where
 * an ellipse has no interior and draws nothing while `c_disc` draws the
 * lattice's unit pixel.
 *
 * Both radii are bounded by the disc's ceiling (512, stated in
 * prims_ellipse.c): the predicate multiplies four radius-sized quantities, so
 * that bound is what keeps every intermediate product inside 64 bits. A
 * radius past it draws nothing; so does a negative radius, and `rx == 0 ||
 * ry == 0` draws nothing rather than degenerating into an unbounded scan. A
 * TEXEL paint draws nothing (it resolves only through `c_blit`), exactly as
 * for `c_disc`. Every pixel goes through `c_plot`/`c_fill_span`, so clip, the
 * round aperture, the blend mode, alpha and dirty-line tracking apply.
 *
 * The FILL pen is what the wire's `ellipse` op (opcode 77) draws with: that
 * row carries NO colour, the executor reads `c_pen_fill_enabled` /
 * `c_pen_fill_colour` and hands this verb the resulting paint, and with the
 * fill off the op draws nothing at all. The verb itself takes a paint like
 * every other verb — a pen is read once, at the op boundary, not threaded
 * through the rasteriser. */
void c_ellipse(lk_ccanvas *c, int cx, int cy, int rx, int ry, lk_cpaint p);

/* Filled triangle, exact integer scanline fill (see "Geometry conventions"
 * below for the sample rule). WINDING-AGNOSTIC: the vertices are normalised to
 * one signed area first, so either vertex order paints the same pixels.
 * Covered pixels follow the TOP-LEFT fill rule — a pixel whose centre lies
 * exactly on an edge is drawn only by the triangle for which that edge is
 * inclusive (`dy > 0`, or `dy == 0 && dx > 0` after normalisation), and of an
 * edge and its reverse exactly one is inclusive. Two triangles that share an
 * edge therefore tile a quad with no seam and with no pixel composited twice.
 * A zero-area triangle (three collinear points, or two vertices coincident)
 * draws nothing; a TEXEL paint draws nothing. Bounds are the rect's: a
 * bounding box past C_RECT_MAX_SIDE no-ops, and the box is intersected with
 * the canvas in 64-bit before the walk (which is also what makes every
 * intermediate product fit 32 bits on the ILP32 target). SOLID and an axis-1
 * gradient resolve once per row through c_fill_span; PATTERN and an axis-0
 * gradient resolve per pixel, so the lattice, the dirty bits and the touched
 * count are the same either way. */
void c_triangle(lk_ccanvas *c, int x0, int y0, int x1, int y1, int x2, int y2,
                lk_cpaint p);

/* Vertex ceiling for `c_polygon`: the wire count's whole domain (u8), so no
 * count the format can express is truncated. It is enough for a 240x240
 * panel because a row has 240 pixel centres, so at most 240 distinct
 * crossings can change which pixels a row covers. The executor sizes its
 * vertex copy and the verb sizes its row scratch from this one number. */
#define C_POLY_MAX_VERTICES 255

/* Filled polygon — ONE vertex blob, filled by a per-row scanline, with the
 * SAME coverage rule as `c_triangle` (src/prims_poly.c derives it from
 * prims_tri.c rather than restating it): pixel centres on the integer
 * lattice, the TOP-LEFT tie-break on an edge (inclusive iff `dy > 0`, or
 * `dy == 0 && dx > 0` after the edge's own direction), and of an edge and
 * its reverse exactly one is inclusive. A second rule here would seam
 * against triangle, which is the reference, so there is none.
 *
 * `xy` is `count` interleaved (x, y) pairs — the wire record's two `i16`
 * fields in wire order. `count` is 3..C_POLY_MAX_VERTICES: fewer than three
 * vertices draws nothing, and a count past the ceiling is refused WHOLE
 * rather than truncated to the first n vertices (a truncated polygon is a
 * shape the caller never described).
 *
 * The fill is NON-ZERO winding, and that is an observable choice rather than
 * an implementation detail: a walk that covers a region twice in the same
 * direction keeps winding 2 there and is filled, where even-odd would punch a
 * hole. On a simple polygon the two rules agree exactly, so this decides only
 * what malformed or self-overlapping input does. WINDING-AGNOSTIC in the
 * strong sense: reversing the vertex order negates every crossing's sign and
 * moves no crossing's position, so both orders paint the same pixels — which
 * makes a 3-vertex polygon BYTE-IDENTICAL to `c_triangle` for the same
 * vertices, a convex 4-vertex polygon byte-identical to the two `c_triangle`
 * calls that split it along a diagonal (the diagonal pixel is drawn exactly
 * once, so two filled shapes meeting leave no seam and composite no pixel
 * twice), and a CONCAVE polygon correct — which is exactly where fan
 * triangulation from vertex 0 paints the notch.
 *
 * A polygon whose vertices all lie on one line has no interior and draws
 * nothing, the triangle's `area2 == 0` rule reached for a vertex list; a
 * TEXEL paint draws nothing. Bounds are the rect's: a bounding box past
 * C_RECT_MAX_SIDE no-ops, and the box is intersected with the canvas in
 * 64-bit before the walk, which is also what makes every intermediate product
 * fit 32 bits on the ILP32 target. Vertices off the canvas are clipped by the
 * canvas and the round aperture exactly as every other verb's are — the walk
 * clamps its crossings to the canvas columns and hands the spans to
 * `c_fill_span`/`c_plot`, so there is no second clipping path. SOLID and an
 * axis-1 gradient resolve once per row; PATTERN and an axis-0 gradient
 * resolve per pixel, so the accepted set, the dirty bits and the touched
 * count are the same either way.
 *
 * The FILL pen is what the wire's `polygon` op (opcode 78) draws with: that
 * row carries NO colour, the executor reads `c_pen_fill_enabled` /
 * `c_pen_fill_colour`, and with the fill off the op draws nothing at all. The
 * verb takes a paint like every other verb — a pen is read once, at the op
 * boundary, not threaded through the rasteriser. */
void c_polygon(lk_ccanvas *c, const int16_t *xy, int count, lk_cpaint p);

/* ---- Curves: tessellate to vertices, then fill through `c_polygon` ------
 *
 * A curve op carries CONTROL POINTS and a flatness tolerance; the engine turns
 * them into a vertex list and fills that list through `c_polygon` (opcode 78's
 * verb). That is the whole design and it is deliberate: the polygon already
 * owns the coverage rule, the winding, the clipping and the paint dispatch, so
 * a curve that rasterised its own pixels would be a SECOND fill path — exactly
 * the drift this engine keeps paying for. There is no curve rasteriser here,
 * only a tessellator: no second fill rule, no second clip, no second dirty
 * bookkeeping.
 *
 * DEFINITIONS, mirrored rather than invented. The cubic chain, the
 * Catmull-Rom tangent rule and the uniform B-spline basis are the ones the
 * site's lab curve registry states and tests (`apps/store/src/lib/lab/curve
 * registry`: `curves: catmull-rom interpolates every input point`, `bspline
 * stays in the convex hull and misses interior controls`), converted to exact
 * integers here — see CURVE_Q6 below, which is what makes the /6 and /3 in
 * those formulas exact rather than rounded.
 *
 *   C_CURVE_BEZIER      a chain: control points are 1 + 3k, i.e. one start
 *                       point then k cubic segments of (c1, c2, end). A
 *                       single cubic is count 4. Always OPEN: the fill's own
 *                       implicit closure already joins last to first.
 *   C_CURVE_CATMULL_ROM interpolating: every point is a curve point, handles
 *                       (P[i+1] - P[i-1])/6 and (P[i+2] - P[i])/6.
 *   C_CURVE_BSPLINE     approximating: the uniform 1/6 basis, staying inside
 *                       the control hull.
 *
 * For the two ANCHOR kinds `closed` selects the site's own two forms: OPEN
 * clamps by repeating the end point, CLOSED wraps indices (one segment per
 * point, so a closed loop's seam keeps its curvature). Anything else in the
 * `kind` or `closed` field is refused, counted and named — both are bounded
 * enums, never a value the tessellator reinterprets.
 *
 * THE FLATNESS METRIC, AND WHY IT IS INTEGER. Write the chord of one cubic as
 * the segment P0-P3. The metric is
 *
 *     flat  <=>  max(dist(P1, segment P0P3), dist(P2, segment P0P3)) <= tol
 *
 * i.e. **the distance from each inner control point to the CHORD SEGMENT**, not
 * to the chord's line. That distinction is the whole point: a metric that
 * measures to the infinite line calls a cubic whose controls lie on the line
 * but far outside the chord "flat" and then draws a straight edge where the
 * curve loops out and back. The segment form refuses that.
 *
 * Two facts make it rigorous and computable without a square root:
 *
 *   - the curve lies in the CONVEX HULL of its four control points, and the
 *     distance to a convex set is a convex function, so its maximum over the
 *     hull is attained at a hull vertex — which is one of the control points.
 *     Hence max(dist(curve, segment)) <= the metric above. Flattening until
 *     the metric is <= tol therefore bounds the true curve's distance to the
 *     emitted edge by tol, rather than merely "looking flat".
 *   - dist(point, segment) <= t is decided by integers alone: with
 *     u = P3 - P0 and q = P - P0, compare
 *         dot(u,q) <= 0        then |q|^2 <= t^2
 *         dot(u,q) >= |u|^2    then |P3 - P|^2 <= t^2
 *         otherwise            then cross(u,q)^2 <= t^2 * |u|^2
 *     Every term is a product of coordinates, so there is no sqrt, no
 *     division and no rounding: the predicate is exact, and an exact predicate
 *     is what makes the vertex list a pure function of the input (D2/D5).
 *
 * The emitted vertex list is the pixel-lattice rendering of the sub-chord
 * polyline: each vertex is rounded to the nearest pixel centre, which costs at
 * most sqrt(2)/2 px per vertex. So the STATED BOUND the wire's row promises is
 * **tol px for the exact polyline and tol + 1 px for the drawn one**, and it
 * holds for every vertex list these verbs return — a sub-curve that cannot
 * meet it inside the depth ceiling is refused, not emitted (see the bounds
 * below). tests/test_curve.c checks the bound against its own exact rational
 * evaluation of the curve, and also checks that its own measurement detects a
 * too-coarse polyline of the same shape.
 *
 * NO FLOAT, ANYWHERE. Coordinates are carried in Q6 (1/6 px) because every
 * kind's handles are exactly representable there:
 *
 *     bezier       P               -> 6P
 *     catmull-rom  P + (a - b)/6   -> 6P + (a - b)      (and the mirrored form)
 *     bspline      (a + 4b + c)/6  -> a + 4b + c        (and the other three)
 *
 * so no handle is rounded before flattening, and a Catmull-Rom anchor is an
 * exact vertex. That domain is then scaled by 2^C_CURVE_MAX_DEPTH so every de
 * Casteljau half is EXACT at every level (a coordinate at depth d is a
 * multiple of 2^(D-d), so its midpoint is an integer and the shift to Q6 for
 * the flatness test is a division with no remainder). No approximation enters
 * the geometry; the only rounding is the final, documented pixel rounding.
 *
 * RESOLUTION AND BOUNDS, all of them counted and named at the op boundary:
 *
 *   - the recursion stops at C_CURVE_MAX_DEPTH (12) — the cap, not this, is
 *     what a real shape meets first — and a sub-curve still
 *     outside the tolerance there is REFUSED WHOLE rather than emitted
 *     coarser than tol. The ceiling therefore bounds the WORK without
 *     weakening the bound: every vertex list these verbs return satisfies the
 *     stated tolerance, and a tolerance the lattice cannot meet is a named
 *     refusal (the caller's remedy is a looser tol, which is a decision it can
 *     see and make);
 *   - the OUTPUT list is capped by the polygon's own ceiling
 *     (C_POLY_MAX_VERTICES, the wire count's whole u8 domain). A curve that
 *     would need more is refused WHOLE — 0 vertices, never the first n — and
 *     the reason says so; a curve needing exactly the cap is drawn;
 *   - a control point outside +/-C_CURVE_MAX_COORD is refused whole (see that
 *     macro: it is what keeps every intermediate product inside 64 bits);
 *   - fewer points than the kind needs, a count that is not 1 + 3k for the
 *     bezier chain, a tolerance of 0, a kind or closed value outside its enum,
 *     and a flattened shape with fewer than 3 vertices (a point, a segment, or
 *     a curve whose points are all coincident) all produce no pixels and a
 *     named reason — never a silent no-op.
 */

/* Curve kinds: the bounded enum the wire's `kind` field carries. 0..2 is the
 * whole domain; anything else is a counted, named refusal rather than an
 * unknown curve silently drawn as something else. */
#define C_CURVE_BEZIER 0
#define C_CURVE_CATMULL_ROM 1
#define C_CURVE_BSPLINE 2

/* The wire's `closed` field: a two-value enum, not a flag the tessellator
 * guesses at. */
#define C_CURVE_OPEN 0
#define C_CURVE_CLOSED 1

/* Point ceiling for one curve op: the wire count's whole domain (u8), so no
 * point list the format can express is truncated. */
#define C_CURVE_MAX_POINTS 255

/* Vertex ceiling for the tessellator's output: the polygon's, because the
 * output IS a polygon vertex list and a longer one is a shape neither verb can
 * fill. */
#define C_CURVE_MAX_VERTICES C_POLY_MAX_VERTICES

/* Control-point ceiling, in pixels. This is an ARITHMETIC bound and that is
 * its whole justification: the flatness predicate squares a cross product of
 * two coordinate differences, so a coordinate magnitude M contributes
 * 64*M^4 to the largest intermediate. M = C_CURVE_MAX_COORD puts that at
 * ~2.9e17 against INT64_MAX 9.2e18 — 32x of headroom, stated rather than
 * hoped. (It is also 4x the panel in every direction, and C_RECT_MAX_SIDE's
 * rationale applies: a fixed ceiling ends the work early. The polygon, not
 * this file, remains the authority on what is too big to DRAW.) */
#define C_CURVE_MAX_COORD 1024

/* Subdivision depth ceiling: 12 halves per cubic, so at most 4096 sub-edges
 * for ONE segment — more than the polygon's 255-vertex ceiling, which is why
 * the CAP, not this, is the ceiling a real shape meets first. The depth limit
 * is the safety net that keeps a pathological curve (or a tolerance the
 * lattice cannot satisfy) from recursing forever; reaching it is a REFUSAL,
 * never a coarser polyline, so the tolerance is a promise either way. Why 12
 * and not 8: the flatness metric is conservative by up to 4x per level, so
 * `tol` = 1 on a tightly curved 200 px cubic genuinely needs ~9-10 halves
 * before every sub-curve is within one pixel of its chord. */
#define C_CURVE_MAX_DEPTH 12

/* What a tessellation (or a curve draw) produced. `vertices` is the number of
 * int16 (x, y) pairs written into the caller's buffer (0 when a field or a
 * bound refused the emission). `reason` is NULL exactly when `vertices >= 3`,
 * i.e. when the list is fillable; otherwise it names why nothing is filled, so
 * there is no silent zero: a chord (2 vertices), a coincident set (1) and a
 * refusal (0) each say what they are. */
typedef struct {
  int vertices;
  const char *reason;
} c_curve_result;

/* Tessellate `count` control points of `kind` into `out` (interleaved i16 x, y —
 * the polygon's own record layout) and return how many vertices were written.
 * `tol` is the flatness tolerance in whole pixels (>= 1). Pure: no canvas, no
 * state, no allocation, no clock, so the same arguments give the same vertex
 * sequence on every machine — which is the property tests/test_curve.c gates. */
c_curve_result c_curve_tessellate(int kind, const int16_t *pts, int count,
                                  int tol, int closed, int16_t *out, int cap);

/* The verb the wire's `curve` op (opcode 79) calls: tessellate, then FILL the
 * vertex list through `c_polygon` with `p`. The paint is read once at the op
 * boundary from the pen (like every draw since ring), and the fill rule, the
 * winding, the clipping and the dirty bookkeeping are the polygon's — this verb
 * contributes geometry and nothing else. Returns the tessellation result, so
 * the executor can count and NAME a refusal instead of reporting a draw that
 * moved no pixel. A TEXEL paint still tessellates and then draws nothing, which
 * is c_polygon's documented behaviour, not a second gate here. */
c_curve_result c_curve(lk_ccanvas *c, int kind, const int16_t *pts, int count,
                       int tol, int closed, lk_cpaint p);

/* Filled rectangle with corner radius — a TRUE rounded rect, not a rect+disc
 * decomposition. Each corner row is inset by the same integer disc predicate
 * `c_disc` fills, `dx*dx + dy*dy <= r*r` about the corner's arc centre, walked
 * through the one shared helper, so a radius-r corner and a radius-r disc
 * cannot disagree about a pixel. Row 0 spans exactly the flat edge
 * [x+r, x+w-r). `r <= 0` is the plain rect (`c_rect`, byte-identical); `r` is
 * clamped to `min(w,h)/2`; a TEXEL paint or a side past C_RECT_MAX_SIDE draws
 * nothing. Same span writer and same per-row/per-pixel paint dispatch as
 * c_rect. */
void c_round_rect(lk_ccanvas *c, int x, int y, int w, int h, int r,
                  lk_cpaint p);

/* ---- Geometry conventions for the outline verbs below -------------------
 *
 * The authority is `c_disc`, unchanged (its golden is committed): it fills the
 * integer LATTICE — the pixel at offset (dx, dy) from the centre shows iff
 * dx*dx + dy*dy <= r*r, i.e. pixel CENTRES, no half-pixel term, evaluated as
 * the exact integer test `dx = floor(sqrt(r*r - dy*dy))`. So a radius-r disc
 * contains (cx +/- r, cy) and (cx, cy +/- r), and is symmetric in both axes.
 * That is the settled convention: DISPLAY.md §8 left the radius rule open
 * (upstream tests pixel centres with a half-pixel offset, ~1 px tighter); the
 * engine keeps its lattice rule and this port documents it as the authority
 * rather than changing it. All new verbs read that same convention:
 *
 *   `c_line`       — no radius; integer Bresenham on pixel centres.
 *   `c_rect_outline` — bars of `t` pixels inside the w x h box.
 *   `c_triangle`   — the same pixel-centre lattice, plus the top-left fill
 *                   rule for a centre that lands exactly on an edge
 *                   (prims_tri.c states the rule and what it costs).
 *   `c_round_rect` — a corner row is inset by the c_disc half-width for its
 *                   offset from the corner's arc centre, so a rounded corner
 *                   and a disc of the same radius agree pixel for pixel.
 *   `c_ellipse`   — the same lattice with the axes scaled apart
 *                   (dx²*ry² + dy²*rx² <= rx²*ry², in 64 bits), which reduces
 *                   to the disc predicate term for term at rx == ry, so it
 *                   cannot grow a second circle rule.
 *   `c_ring` / `c_arc` — the stroke is the continuous band [r-t, r] in
 *                   pixel-centre distance, not a stack of t rounded spokes.
 *                   Every centre in that band has Q8 coverage 255; a
 *                   half-pixel ramp outside each edge is thresholded against
 *                   the blue-noise tile at the destination pixel. The outer
 *                   edge
 *                   therefore still lands on the c_disc(r) rim, so a disc
 *                   of radius r plus a ring of radius r read as a clean rim.
 *                   ri = max(0, r-t) is the inner edge and (cx, cy) is never
 *                   plotted, so a ring can never paint its centre, however
 *                   thick it is. Partial arcs clip the same coverage by the
 *                   Q8 cross-product distance to the two BAM16 endpoint
 *                   rays (sin/cos from `lk_bam_sincos`, interpolated between
 *                   table entries); a full ring skips that term. Coverage is
 *                   folded into the one blue-noise threshold decision —
 *                   c_plot is
 *                   called with full pen ink or not called at all, never with
 *                   partial alpha, so the frame writer cannot dither twice.
 *
 * Radii are pixels; `r <= 0`, `t <= 0`, a radius past the disc ceiling, or a
 * TEXEL paint (c_blit's private path) draws nothing. Every sample goes through
 * `c_plot`, so clip, round aperture, alpha and dirty-line tracking apply.
 * ------------------------------------------------------------------------ */

/* Integer Bresenham segment, the retired mono `line.c` tie-break verbatim
 * (`e2 >= dy` steps x first, so a perfect diagonal steps both axes). Both
 * endpoints are always sampled and every pixel between them is covered; an
 * endpoint off-canvas is safe (clip rejects its plots). `int64_t` differences
 * only keep an absurd int endpoint pair free of signed overflow. */
void c_line(lk_ccanvas *c, int x0, int y0, int x1, int y1, lk_cpaint p);

/* Rect outline: four `t`-thick bars (top, bottom, left, right) inside the
 * w x h box. When `t*2 >= w` or `t*2 >= h` the bars would overlap, so the
 * verb folds to a plain fill of the whole box (the mono rule, kept). */
void c_rect_outline(lk_ccanvas *c, int x, int y, int w, int h, int t,
                    lk_cpaint p);

/* Full-circle outline of thickness `t` at radius `r` (see the conventions
 * above). The row-bounded annulus walk covers the whole band, so the ink set
 * is hole-free and 8-connected at every radius; the gate floods 8-adjacency
 * over the painted set AND checks every solid-core pixel is inked. Each pixel
 * is visited once, so even a semi-transparent ring never composites the same
 * pixel twice. */
void c_ring(lk_ccanvas *c, int cx, int cy, int r, int t, lk_cpaint p);

/* Partial ring: sweeps from `ang0_bam` to `ang1_bam` in the direction of
 * increasing BAM16 angle (0 = +x/3 o'clock, +16384 = +y/6 o'clock on the
 * y-down screen), thickness `t`, radius `r`. The sweep length is
 * (ang1 - ang0) mod LK_TURN, so a full turn is NOT expressible here — use
 * `c_ring`, which is exactly the full sweep. The far endpoint is a BAM16 RAY,
 * not one nearest pixel: the sweep ends exactly at ang1 in angle, and any
 * pixel within half a pixel of that ray AND inside the radial band is covered.
 * Independently rounding the endpoint to a pixel can place it more than half
 * a pixel outside the band, so that pixel is deliberately NOT inked (see
 * DISPLAY.md §8.1). Every accepted pixel is plotted once, which matters at
 * alpha < 255; ang1 == ang0 emits exactly one ray, de-duplicated where two
 * radii round to the same pixel. */
void c_arc(lk_ccanvas *c, int cx, int cy, int r, int t, int ang0_bam,
           int ang1_bam, lk_cpaint p);

/* ---- The v6 native shape path -----------------------------------------
 *
 * p5 semantics are native: ONE wire row becomes ONE call below, and the
 * engine — not the producer — decides which ink paints which pixel from this
 * style record. FILL and STROKE are independent; stroke owns any overlap and
 * fill coverage is cleared there. Fill and stroke coverage are formed in one
 * bounded per-row pass and composited by one `c_plot` per accepted pixel,
 * with ONE `c_op_begin` and one touched-pixels increment per op. There is no
 * dual pass and no accumulated coverage. `weight` is the style's whole-pixel
 * stroke weight; cap/join break stroke-band corner ties (MITER keeps them,
 * BEVEL drops them), and the canvas' one blend governs every composite.
 *
 * The geometry lattice is the existing verb's: rect radius uses c_round_rect's
 * disc predicate, ellipse uses c_ellipse's scaled predicate, and triangle /
 * polygon / curve use prims_tri.c's top-left rule and non-zero winding. The
 * old paint-only verbs remain the reference a fill-only shape is compared to.
 */
typedef struct {
  lk_cpaint fill;
  lk_cpaint stroke;
  int fill_on;            /* style mask bit 0 */
  int stroke_on;          /* style mask bit 1 */
  int weight;             /* stroke_weight; <= 0 means no stroke band */
  int cap;                /* LK_CAP_* */
  int join;               /* LK_JOIN_* */
} lk_shape_style;

/* Native thick line: ONE bounded distance-to-segment coverage raster with
 * BUTT/ROUND/SQUARE caps from st.cap, weight 1..32 from st.weight and one
 * c_plot per accepted pixel. There is no parallel Bresenham run; c_line
 * remains the original one-pixel verb for callers that name it. */
void c_shape_line(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                  lk_shape_style st);

void c_shape_rect(lk_ccanvas *c, int x, int y, int w, int h, int radius,
                  lk_shape_style st);
void c_shape_ellipse(lk_ccanvas *c, int cx, int cy, int rx, int ry,
                     lk_shape_style st);
void c_shape_triangle(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                      int x2, int y2, lk_shape_style st);
void c_shape_polygon(lk_ccanvas *c, const int16_t *xy, int count,
                     lk_shape_style st);
/* Tessellate through c_curve_tessellate, then call c_shape_polygon: no second
 * rasteriser. Refusals are returned for the executor to COUNT and NAME. */
c_curve_result c_shape_curve(lk_ccanvas *c, int kind, const int16_t *pts,
                             int count, int tol, int closed,
                             lk_shape_style st);
/* p5 `point` is STROKE ink: weight 1 is one c_point sample, weight > 1 is the
 * ellipse stroke band of that radius. Fill-only is never a substitute. */
void c_shape_point(lk_ccanvas *c, int x, int y, lk_shape_style st);

/* Raw pixel access. `c_point` is one sample through `c_plot` — clip, round
 * aperture, the canvas' blend mode and dirty-line tracking all apply, alpha 0
 * is a no-op (except in COPY, which replaces at any alpha). `c_get` reads the
 * working buffer (never `fb`, which is a quantised
 * derivative) and reports alpha 255 for any in-box pixel, including one
 * nothing has drawn on; an out-of-box read returns transparent black
 * (alpha 0). `c_get` is the test/effects side of the pair, not a fast path. */
void c_point(lk_ccanvas *c, int x, int y, lk_rgba s);
lk_rgba c_get(const lk_ccanvas *c, int x, int y);

/* CD data-side face (op cd_disc, opcode 11; engine row names this symbol).
 * Integer Stam grating + radial-dome Fresnel coat + fixed zone fill.
 * Fixed-point contract (see docs/effects/cd-effect.json in the platform
 * repo):
 * phase_bam / light_bam are BAM16 (masked to 16 bits: 0 = +x, +16384 =
 * +y on the y-down screen); gain is u8 with 128 = 1.0 (clamped
 * 0..255); flags packs maxOrder[1:0] (0 decodes as 1, range 1..3),
 * wear[3:2] (0..3, grading only), groove[4] (track shimmer on/off),
 * lod[6:5] (0 FULL, 1 orders<=2, 2 orders<=1 + no groove, 3 FULL),
 * bit[7] reserved; seed is the per-disc wear seed (masked to 8 bits).
 * Radii below 8 or above 128 no-op. One draw call; touched pixels equal
 * the plotted disc pixels. No FP in the pixel path (D2). */
void c_cd_disc(lk_ccanvas *c, int cx, int cy, int r, int phase_bam,
               int light_bam, int gain, int flags, int seed);
/* Negative-control hook for the parity gate (tests only): nonzero
 * shifts the Bruton input 1nm so a perturbed build provably differs.
 * Default 0; production and wasm builds never set it. */
void c_cd_perturb_set(int on);
/* Recoloured 6x8 text: every set glyph bit composites `fg`; when `opaque`
 * is nonzero every unset cell pixel composites `bg`, else it is skipped. */
void c_text(lk_ccanvas *c, int x, int y, lk_font_id f, const char *s,
            lk_rgba fg, lk_rgba bg, int opaque);

/* Wire v8 text: the ONE MSDF run verb. `em_q8` is Sepia's Q8 size authority
 * (not a fixed size), `angle_bam16` rotates in y-down BAM16 about the aligned
 * anchor (x, y), and `align` is 0 left / 1 centre / 2 right — HORIZONTAL only;
 * VERTICAL CENTRING IS CALLER-SIDE. A canvas similarity composes its angle and
 * scale into this run as described above. `band_on`
 * independently enables the glyph-stroke pass in `band`; with the face bit
 * off and band_on set, only the band draws. One bounded coverage code per
 * glyph cell (0 none, 1 face, 2 band; stroke wins) reaches one c_plot per
 * accepted pixel. `n` is 1..232 and `text` is NOT NUL-terminated. */
/* `face_view` is the opaque gfx_msdf_face_view from the engine's private
 * header: a face bound from the wire, never a host-side replay or a second
 * bitmap. `shadow` is the pinned 12-byte Sepia shadow record. */
void c_text_msdf(lk_ccanvas *c, const void *face_view, int x, int y,
                 uint16_t angle_bam16, uint16_t em_q8, int align,
                 const char *text, int n, int tracking_q8, int word_q8,
                 int flags, lk_rgba face, lk_rgba band, lk_rgba shadow_ink,
                 int face_on, int band_on, int band_weight);

/* Native gradients (wire 0x09/0x0A). `stops` is count little-endian records
 * of (u8 pos, u16 RGB565 colour); the executor has already validated the
 * stop list and the degenerate axis. Both verbs interpolate integer RGB from
 * the bracketed stops and write each accepted pixel through c_plot with
 * `ink`'s alpha and the canvas blend: no host-side rasteriser, no second
 * composite path. */
void c_gradient_linear(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                       uint8_t count, const uint8_t *stops, lk_cpaint ink);
void c_gradient_radial(lk_ccanvas *c, int cx, int cy, int r,
                       uint8_t count, const uint8_t *stops, lk_cpaint ink);
/* Paletted blit through a TEXEL paint: `bits` packs `bpp` bit planes
 * MSB-first, source stride = (w*bpp + 7)/8; index `trans_idx` is skipped
 * when the paint's `trans_on` is set, every other index composites
 * pal[index] through the canvas' blend mode. A non-TEXEL paint (or bad bpp)
 * draws nothing. */
void c_blit(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *bits,
            lk_cpaint p);

/* Opaque true-colour image blit: `src` is `w * h` bytes of packed RGB222
 * (`00rrggbb`, one byte per pixel), walked with `src_stride` bytes per row so
 * a sub-rect of a larger buffer can be blitted without a copy. This is the
 * only verb that draws full-palette content: the paint vocabulary tops out at
 * TEXEL's 16 palette entries (`1 << bpp`, bpp <= 4), so a photograph or cover
 * art — 64 colours, one byte per pixel — is unreachable by c_rect/c_blit/
 * c_text at any size.
 *
 * Only the low 6 bits of each source byte are colour: bits 7..6 are RESERVED
 * and ignored, exactly as c_quantize_frame_lut treats them (the shared expander
 * `lk_rgba_from222` masks per channel, and c_image masks the byte as well).
 * Each source pixel composites as an opaque colour — the byte carries no alpha
 * and the verb replaces the destination — and the round-panel mask is baked
 * into the bytes by the producer, not applied here. So a producer that masks
 * and dithers to RGB222 round-trips pixel-exactly: blit 1:1 at the origin, then
 * c_quantize_frame(c, 0), and the packed frame equals the source buffer.
 *
 * Clipped to the canvas box and the clip stack like every other writer: every
 * pixel goes through c_plot, so the dirty lines, the dirty bbox, `gfx_ops`,
 * `touched_pixels` and the round aperture behave exactly as for a c_rect of
 * the same area. `src_stride < w` is rejected (it cannot address the rows it
 * claims); a NULL canvas, NULL `src`, `w <= 0`, `h <= 0`, or an empty canvas
 * draws nothing. Integer only, no allocation, no libm; a wide origin or a
 * large `w` is intersected in 64 bits, so no `x + xx` (or `yy * src_stride`)
 * sum can overflow `int`. */
void c_image(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *src,
             int src_stride);

/* 8-bit coverage blit: the third *source kind*, and the one that is NOT a
 * colour format. `cov` is one byte per pixel of pure coverage — 0 means
 * "nothing here", 255 means "the paint's colour, fully" — walked with `stride`
 * bytes per row, so a sub-rectangle of a wider mask blits without a copy.
 * Coverage is the primitive every antialiased producer already has: an MSDF
 * glyph sampled on the CPU, an SDF shape, a matte, a shadow. It carries no
 * colour and no palette, so the verb takes a **paint** (`lk_cpaint`) and
 * composites `cov`'s mask in that paint's colour. Nothing here knows about
 * fonts: text is one producer of a coverage mask, not a mode of this verb.
 *
 * Why it exists: text has to be drawn BETWEEN other elements. The other two
 * source verbs cannot do that — `c_blit` reads a palette index (16 colours)
 * and `c_image` a packed RGB222 byte (opaque by contract) — so a glyph would
 * have to be composited over the finished frame, which makes z-order
 * impossible. A mask in a paint colour is an ordinary draw at its call site.
 *
 * Alpha rule (the engine's existing rounding, reused verbatim):
 *     a = (paint.a * cov + 127) / 255
 * i.e. round-half-up over 255, the same `+127` division `c_composite` applies
 * to every channel (source-over's `(s*a + d*(255-a) + 127)/255` and every
 * blend mode's) and the one the
 * exact quantiser uses (`(v*3 + 127)/255`). So cov == 255 reproduces the
 * paint's own alpha and `c_blit_a8` of an all-255 mask is byte-identical to a
 * `c_rect` of the same area with the same paint; and coverage modulates the
 * paint's alpha rather than replacing it, so a 50%-alpha paint at cov 128
 * yields the same alpha a 25% paint would.
 *
 * cov == 0 SKIPS the pixel: no `c_plot` call, so no byte written, no dirty
 * line bit, no bbox union, no `touched_pixels`. That is the *source-skip*
 * convention, the one `c_blit`'s `trans_idx` and `c_text`'s unset cells when
 * `opaque == 0` already use — not LK_CPATTERN's, which resolves to transparent
 * black and still visits every pixel (a pattern gap is a paint decision, an
 * absent source pixel is not a draw). Consequence, asserted in the gate: an
 * all-zero mask leaves the canvas byte-for-byte untouched and marks nothing
 * dirty. cov > 0 always goes through `c_plot`, so a paint whose own alpha is 0
 * (or whose modulated alpha rounds to 0) still counts as touched without
 * writing — identical to a `c_rect` of an alpha-0 paint.
 *
 * Paints: SOLID composites `solid`; GRADIENT and PATTERN resolve per pixel
 * through `c_paint_at(p, x, y)` with the *destination* coordinates, so a
 * gradient is positioned on the canvas exactly as `c_rect` positions it and a
 * pattern's residue is phase-locked to the panel. TEXEL draws nothing, exactly
 * as it does for every verb but `c_blit`: a palette index is meaningless
 * without a bit source, so the verb rejects it up front (no pixel visited, no
 * dirty bit — the same choice `rect_fill_raw` makes) rather than resolving it
 * to transparent black and marking lines dirty for a draw that cannot paint.
 *
 * Rounding, clipping and cost are the shared ones: every pixel goes through
 * `c_plot`, so the clip stack, the round aperture, the dirty-line mask, the
 * dirty bbox and `touched_pixels` behave exactly as for a `c_rect` of the same
 * area — z-order is call order, and a mask composites between other draws.
 *
 * Guards: NULL canvas, NULL `cov`, `w <= 0`, `h <= 0`, `stride < w` (a stride
 * narrower than the row it claims cannot address it) and an empty canvas all
 * draw nothing and are not errors. Integer only, no allocation, no float, no
 * libm; the canvas-box intersection is computed in 64 bits like `c_image`'s,
 * so an origin near INT_MAX cannot make `x + xx` signed-overflow UB. */
void c_blit_a8(lk_ccanvas *c, int x, int y, int w, int h, const uint8_t *cov,
               int stride, lk_cpaint p);

/* Destination-agnostic frame writer: walks `work` exactly as
 * c_quantize_frame always has and packs the frame into `dst` in `pack`'s
 * byte order, `dst_stride` bytes per row (>= w*lk_color_pack_bpp(pack); the
 * row pitch lets a caller write into a wider surface). It never reads `fb`.
 *
 * Every destination uses the same blue-noise policy for its colour channels
 * (RGBA8888 copies): exact levels (0/85/170/255 in RGB222) still snap in every
 * tile position, and only in-between values move with position. The wire
 * `dither` field is FROZEN and inert: both flag values produce the same frame.
 * Pixels outside the round aperture are written as
 * lk_color_pack_bpp(pack) zero bytes unconditionally: draws never touch
 * `work` there, so without this the border would be caller-garbage.
 * A NULL canvas, a NULL `dst` or an unknown packing writes nothing.
 * Deterministic (D5). */
void c_quantize_to(lk_ccanvas *c, lk_color_pack_t pack, uint8_t *dst,
                   size_t dst_stride, int dither);

/* The default RGB222 destination: exactly
 *   c_quantize_to(c, LK_PACK_RGB222, c->fb, (size_t)c->stride, dither)
 * and a no-op when the canvas has no `fb` (`fb == NULL`). `fb` stays the
 * canonical full frame for every byte, including the zeroed aperture-outside
 * pixels, so it never skips a line. Deterministic (D5). */
void c_quantize_frame(lk_ccanvas *c, int dither);

/* ---- Output-side palette LUT (the CLUT stage) ---------------------------
 *
 * Apply a caller-owned 64-entry palette LUT during the frame pack. Entry i is
 * the RGB222 byte that 6-bit code i becomes; `lut` is indexed by the packed
 * code and its result is masked to 0x3f, so a table entry cannot invent colour
 * bits the panel does not have. The table is read once per pixel and is NOT
 * retained: pass it again next frame. An identity table is defined to produce
 * byte-identical output to c_quantize_frame.
 *
 * This is what makes palette swaps, tints, fades and palette cycling possible
 * WITHOUT redrawing a single op: the draw verbs, `work`, the dirty record and
 * the cost model are all untouched, and only the 57,600-byte pack changes. A
 * 64-entry table is exactly the panel's colour space, so a swap is a 64-byte
 * write, not a re-render — which is the entire justification for the stage.
 *
 * The packed byte is NOT fully spoken for, and the rule says so exactly:
 *
 *     v  = the byte this pixel packs to
 *     fb = (lut[v & 0x3f] & 0x3f) | (v & 0xc0)
 *
 * Bits 5..0 are the colour code; bits 7..6 are RESERVED, currently always
 * zero, and this verb passes them through untouched — a colour remap has no
 * business deciding what those bits mean. They are deliberately NOT used for a
 * temporal-dither phase (the candidate they were held for): a per-pixel phase
 * would dirty every dithered pixel every frame and forfeit the dirty-line
 * flush, so the power budget rejects it. That is an owner decision, recorded so
 * it is not re-proposed. Three consequences, all deliberate:
 *   - the index mask (`v & 0x3f`) makes an out-of-range read impossible;
 *   - the result mask (`... & 0x3f`) stops a table entry with bits 6..7 set
 *     (0xFF) from injecting them — the entry is colour only;
 *   - the input's own `v & 0xc0` is ORed straight back, so a reserved field
 *     already present in `fb` survives the pack. Because of that the pack and
 *     the remap are one pass: a pack-then-remap pair would have zeroed the very
 *     bits it is meant to preserve.
 * The reserved bits are 0 in every frame this engine writes today (the plain
 * writer clears the byte to the 6-bit code), and they stay unused: temporal
 * dither is rejected on power grounds (see rgb222.c's header), so nothing in
 * this tree sets them. A future use of the field would have to be documented
 * as part of this frame contract before code writes it.
 *
 * The rest of the contract, exactly:
 *   - it packs through the SAME blue-noise helper as c_quantize_frame; there
 *     is no separate exact writer and no `dither` argument — the wire field is
 *     frozen and inert, and the stage has no second colour decision;
 *   - aperture-outside bytes are written 0, exactly as the plain writer leaves
 *     them: they are not panel pixels, so there is no field to preserve and
 *     code 0's entry cannot light the border;
 *   - `lut == NULL` is the plain writer, `c_quantize_frame(c, 0)`, verbatim —
 *     which also leaves bits 7..6 zero, because that is what the plain writer
 *     has always done;
 *   - identity (`lut[i] == i`) is byte-identical to c_quantize_frame (with
 *     bits 7..6 zero in `fb`); the committed goldens are the proof, and
 *     tests/test_color.c asserts it for every scene.
 *
 * Cost: one dependent load per aperture pixel (the address of the palette read
 * is the code just computed) plus one read of the destination byte for the
 * reserved field. A caller who does not need a palette should keep calling
 * `c_quantize_frame`: the plain writer carries no branch, no table and no
 * spare pass for this feature. Deterministic (D5). */
void c_quantize_frame_lut(lk_ccanvas *c, const uint8_t lut[64]);

/* rgb222.c — one working pixel (each channel 0..255) to packed RGB222 at
 * destination (x, y), using the one blue-noise tile policy. The pure packer
 * lk_color_pack_px(LK_PACK_RGB222, ...) returns the same byte. `dither` is a
 * frozen wire field and is ignored. Exposed so the golden tests pin the math. */
uint8_t lk_color_quant_px(uint32_t r, uint32_t g, uint32_t b, int x, int y,
                          int dither);

#endif /* GYRFALCON_COLOR_H */
