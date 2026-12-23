/* ops_exec.c — decode a KDP v5 op stream and drive the colour rasteriser.
 *
 * The consumer half of ops-out. It exists so that ONE rasteriser in native
 * integer C produces the pixels, and the same bytes that describe those pixels
 * are the mirror transport. The guest never rasterises; a browser never has its
 * own copy of the drawing rules.
 *
 * Two rules shape this file:
 *
 *  1. VALIDATE BEFORE DRAWING. Pass 1 walks the op list computing payload
 *     sizes and touching no pixel; the CRC is checked; only then does pass 2
 *     draw. A truncated or corrupt frame therefore leaves the canvas
 *     byte-identical — asserted by the `ops-stream` gate, because "the frame
 *     was rejected" and "the frame was half-drawn" look the same to a caller
 *     that only reads the status.
 *
 *  2. NOTHING IS SKIPPED SILENTLY. Every opcode in the table is classified
 *     here as supported or unsupported with a reason, and the gate proves the
 *     classification covers the table exactly in both directions. An op this
 *     build cannot draw is skipped, counted, and named in the result — because
 *     a decoder that quietly drops ops is how a mirror and a panel drift apart
 *     with nobody noticing.
 *
 * The supported set is exactly what the engine has a verb for. Each row's
 * supported case is a direct mapping onto that verb — the triangle and the
 * rounded rect included, now that `c_triangle` and `c_round_rect` exist and
 * state their coverage rules in gyrfalcon_color.h (a triangle used to be
 * refused rather than approximated by a decomposition a mirror would not
 * share, and a rounded rect was refused for exactly that reason: a rect+disc
 * composite disagrees with a true rounded-rect mirror about the corner
 * pixels). Ops still without a verb (gradients, input, and the two reserved
 * blend modes) are reported unsupported with a reason, never approximated.
 *
 * THE TRANSFORM STAGE (opcodes 67 `transform` and 68 `transform_reset`) is a
 * single matrix with THREE kinds of consumer, and that split is one a producer
 * can see. It moves the VERTICES of the primitives defined by vertices — line,
 * triangle, polygon (78), and curve (79), whose control points are mapped
 * before tessellation so its tolerance stays a device-space bound — plus the
 * centre of ring/arc when the map is a pure translation. Wire v8 adds `text`:
 * a glyph run has Q16 anchor/origin POINTS, not an int16 glyph box, so an
 * identity, a translation or an orientation-preserving similarity maps those
 * points and composes the recovered angle into the run's ONE BAM16 angle; a
 * shear, mirror, non-uniform or singular map is named-refused. Everything
 * else defined by an axis-aligned EXTENT (fill_rect, round_rect, circle,
 * ellipse, blit, cd_disc) and every stroked extent that a scale or a rotation
 * would turn into an ellipse (ring/arc beyond a translation) is REFUSED BY NAME
 * while a non-identity matrix is in force. Inverse-mapping a span is a
 * different rasteriser, and drawing a shape UNTRANSFORMED instead would leave
 * a picture that looks right while the matrix is a lie. Every refusal goes
 * through the one channel this file already had — counted in `ops_skipped`
 * and NAMED in `first_skipped_reason` — rather than through a second one.
 *
 * The pen's STATE ops are supported: push, pop, fill, no_fill, stroke,
 * no_stroke, pen_alpha and pen_rgb888 (83) write canvas state
 * (c_state_push/c_state_pop/c_pen_* in src/pstate.c, the canvas half of the
 * mechanism the clip stack already had), and they count in `ops_drawn` while
 * touching no pixel. ring/arc are draws that CONSUME that state instead of
 * carrying a colour: they read the pen's stroke colour, weight and alpha and
 * call the c_ring/c_arc verbs that already existed (a NEW draw op takes no
 * colour — ops/ops.json `ring`). A ring with no stroke set is therefore a
 * counted, named skip and not a black ring: the fill colour is never borrowed
 * to make an op visible (ops.json `no_stroke`).
 *
 * `ellipse` (opcode 77) closes the other half of that pair: it is the FIRST
 * draw that consumes the pen's FILL, so the fill state the pen has carried
 * since it landed finally has a consumer and no draw has to invent a colour.
 * The rule is symmetric with ring/arc and deliberately so — no colour on the
 * wire, and with the fill off the op is a counted, named skip rather than a
 * black shape (ops.json `no_fill`, `ellipse`).
 *
 * `polygon` (opcode 78) is the second: a vertex blob and the pen's fill, no
 * colour, and the engine's ONE coverage rule reused rather than re-derived
 * (c_polygon, src/prims_poly.c quotes prims_tri.c's top-left rule and proves
 * a 3-vertex polygon is byte-identical to c_triangle). It is also the case
 * that exercises the CLOSED wire's variable payload: the executor reads the
 * count field the row declares and copies exactly that many 4-byte records,
 * the same way the `text` case copies its `len` bytes — never a fixed size,
 * never a cast at the buffer.
 *
 * `curve` (opcode 79) is the same shape one level up: a control-point blob
 * plus a kind, a closed flag and a flatness tolerance, and the ENGINE
 * tessellates those into vertices and fills them through `c_polygon`. It
 * deliberately does NOT rasterise: the polygon's fill rule, winding, clipping
 * and dirty bookkeeping are the only ones in the engine, so a curve that drew
 * its own pixels would be a second fill path to disagree with the panel about.
 * The case below is therefore a bounded blob copy plus one verb call, and the
 * tessellator's refusals (cap exceeded, fewer than three vertices, an
 * out-of-enum kind, a zero tolerance) arrive as a counted, NAMED skip rather
 * than as a draw that moved no byte.
 *
 * Blend mode (and the pen) are state whose VALUE can be undrawable: opcode
 * 0x42 is supported, and the payload's mode byte is checked against
 * lk_blend_mode_supported — so a reserved mode is a counted, named skip with
 * no pixel written, exactly like a thick line.
 *
 * THE PEN'S ALPHA (opcode 80) is the one addition to the pen since it landed,
 * and it exists because the pen could previously paint OPAQUE ONLY:
 * gfx_rgb565_to_rgba (src/ops_wire.c) answers a = 255 for every RGB565 word,
 * and `fill`/`stroke` carry a colour and nothing else, so a pen-driven draw
 * could not reach leafOS's actual visual language (a half-covered ring, an
 * ink that composites over a backdrop). The alpha is ONE u8 state op, NOT a
 * field appended to fill/stroke: those payloads are frozen, and appending a
 * byte would shift every following field of every frame that uses them — a
 * wire version break for a purely additive capability. It reaches the engine
 * as a full lk_rgba through pen_paint below, the SINGLE place a pen becomes a
 * paint, so every pen-consuming draw (ring, arc, ellipse, polygon, curve, and
 * the two colour-bearing survivors fill_rect and circle) picks it up and none
 * can read it by a second path. `pen_alpha` enables NOTHING: it does not turn
 * the fill or the stroke on, and no_fill/no_stroke keep the value stored for
 * the next enable exactly as they keep the colours.
 *
 * WIRE v4 established the shape this file still draws: it retired the pen's
 * own RECT and DISC into the ops that already carried their geometry —
 * `pen_rect` into GFX_OP_FILL_RECT and `pen_disc` into GFX_OP_CIRCLE.
 * The reason they existed at
 * all was that c_rect and c_disc read their colour at a fixed payload offset
 * (FILL_RECT_COLOUR_OFF, CIRCLE_COLOUR_OFF) and never consulted the pen, so a
 * pen-driven producer had no way to paint the two shapes a sketch paints most.
 * The fix is the same fix and it now lives on the survivor: those two cases
 * hand their wire colour to pen_paint, so the pen's ALPHA reaches c_rect and
 * c_disc without a second opcode, a second verb or a second answer about the
 * edge pixel. At the default alpha 255 the frames are byte-identical to v3's;
 * at 128 the same box composites at half coverage. What the survivors do NOT
 * inherit is pen_rect/pen_disc's `no_fill` gate: they carry their own ink, so a
 * fill_rect or a circle after `no_fill` still draws, exactly as in v3.
 * `line` is deliberately still not pen-driven — c_line's width semantics differ
 * from the pen weight's, so that is a separate change, reported as a follow-up
 * rather than smuggled in beside these.
 *
 * WIRE v5 does not change a pixel or an active payload. It RESERVES the seven
 * ids v3/v4 dropped, so none can be reissued as a fresh opcode, and it moves
 * `state_core` off sprite's retired number. The retired catalogue is generated
 * into ops/generated/ops_wire.h (GFX_RETIRED_OPS); this file is the one place
 * that turns those rows into a refusal. A retired id is refused in BOTH dialect
 * walks before a length byte is read, with KDP's own reason string, so it can
 * never become an unknown-extension skip in a flagged frame.
 *
 * `pen_rgb888` (83) closes the COLOUR half of the pen, and it is the last one
 * that was missing: fill and stroke carry an RGB565 word, which is lossy
 * relative to the 8-bit palette a host sets at runtime. The op writes three u8
 * channels straight into the half of the pen its `which` field names, and the
 * pen stores channels (gyrfalcon_color.h lk_pen), so every colourless draw
 * above consumes the EXACT token — none of them quantises, and the 565 view
 * survives only as a projection the paint path never uses. The legacy path is
 * untouched byte for byte: `fill`/`stroke` widen their word once, in the
 * setter, through the same gfx_rgb565_to_rgba pen_paint used to call, and
 * 565 -> channels -> 565 is an exact identity over all 65,536 words.
 *
 * THE FOUR NATIVE 8-BIT OPS (0xC5..0xC8: line_rgba, rect_outline_rgba,
 * point_rgba, coverage_blit) carry alpha and RGB888 in their payloads and
 * paint through c_line, c_rect_outline, c_point and c_blit_a8 respectively.
 * They are ADDITIVE: no existing opcode, payload, vector or engine verb moved.
 * Their ink is four u8 fields read into an lk_rgba once, at the op boundary —
 * no gfx_rgb565_from_rgba/to_rgba round trip, because a 565 word changes an
 * 8-bit token such as (80,140,255) into (82,142,255) and those low bits decide
 * dither decisions on the RGB222 panel. The work pixels are therefore exactly
 * what a direct call to the named verb paints. These are native wire ops, not
 * sketch imports and not new rasterisers: rect_outline is still the engine's
 * four-bar fold, the coverage mask still goes through c_plot and the clip and
 * dirty bookkeeping the verb already owns.
 *
 * THE RESOURCE STORE (opcodes 0x80..0x84: res_declare, res_chunk, res_commit,
 * res_evict, font_face) is the newest addition, and it REPLACES a refusal.
 * Those five rows used to read "resource streaming belongs to the host, not the
 * renderer" and "there is no glyph atlas store; text uses the built-in 6x8
 * face", and `blit` read "the renderer has no resource store to blit from".
 * They were honest: the store did not exist. It does now
 * (include/gyrfalcon_res.h, src/res_store.c), and the four streaming ops feed
 * it exactly as docs/KDP.md §4 orders while `blit` and `text` read it.
 *
 * The store is the CALLER'S, not the canvas': `gfx_exec_frame` keeps its
 * signature and passes no store, so every existing caller sees byte-identical
 * behaviour (an image with no store draws nothing, which is §4 rule 3 anyway,
 * and a text run with no store uses the built-in face exactly as before), while
 * `gfx_exec_frame_res` takes one and makes the resources reachable. It is
 * allocated by the caller rather than embedded in lk_ccanvas for a measured
 * reason stated in the header: leafOS embeds lk_ccanvas by value in lk_core and
 * gates lk_core's exact size.
 *
 * WHAT THIS FILE DOES AND DOES NOT DO with a resource. It decodes the wire,
 * calls the store, and then draws through the store's two draw loops — which
 * write through c_plot, the engine's one work writer, so the clip stack, the
 * round aperture, the dirty mask and the cost record see every resource pixel.
 * There is NO second glyph rasteriser (an atlas is a table the producer
 * streams, and `text` reads its bits) and no image decoder (jpeg/png are stored
 * and refused by name at draw time). Every refusal below is a counted, NAMED
 * skip, in the one channel this file already had: a missing resource draws
 * NOTHING rather than blanking the frame (docs/KDP.md §4 rule 3).
 */
#include "gyrfalcon_ops.h"

#include "gfx_backend.h"
#include "gyrfalcon_res.h"
#include "gyrfalcon_internal.h" /* font_6x8, for the v6 glyph stroke band */

/* Byte length the executor will copy out of a text op before rendering it.
 * The wire's `len` is a u8, so 255 is the whole domain — this is not a
 * truncation, it is the buffer being exactly as big as the field can be.
 * c_text needs a NUL-terminated string and the wire blob is not terminated,
 * so the copy is required; it is a bounded stack frame, never an allocation. */
#define GFX_OPS_TEXT_CAP 255

/* The vertex buffers in this file are sized for the WHOLE domain of the wire's
 * u8 count, so a count can never exceed them and a runtime bound check is dead
 * code. It used to be written as one anyway, on purpose, so a cap that moved
 * below the field's domain would still be enforced — and that is exactly what
 * made gyrfalcon uncompilable for ARM: GCC proves the comparison always false
 * under -Wtype-limits (inside -Wextra) and this tree is -Werror. AppleClang did
 * not warn, so the host gate never saw it and only a cross build did.
 *
 * Keeping the guarantee and dropping the dead branch: if either cap ever moves
 * below the field's domain, THIS FILE STOPS COMPILING, on every target, which is
 * a louder and earlier failure than a refusal an op could only reach in theory. */
_Static_assert(C_POLY_MAX_VERTICES >= 255U, "C_POLY_MAX_VERTICES must cover the whole u8 vertex-count domain (the polygon buffer is sized for it)");
_Static_assert(C_CURVE_MAX_POINTS >= 255U, "C_CURVE_MAX_POINTS must cover the whole u8 point-count domain (the curve buffer is sized for it)");

typedef struct {
  uint8_t opcode;
  uint8_t supported;
  const char *reason; /* NULL only when supported */
} op_class;

/* One row per wire opcode in ops/ops.json. Keep this list in the same spirit
 * as the table itself: if an opcode has no row, the gate goes red, and adding
 * an op to ops.json without classifying it here is a build error rather than a
 * silent run-time skip. */
static const op_class g_class[] = {
    {GFX_OP_END_FRAME, 1, NULL},
    {GFX_OP_CLEAR, 1, NULL},
    {GFX_OP_STYLE, 1, NULL}, /* one 18-byte pen authority; no pixel */
    {GFX_OP_RECT, 1, NULL}, /* one p5 rect; fill and/or stroke in one op */
    {GFX_OP_LINE, 1, NULL},
    {GFX_OP_TRIANGLE, 1, NULL},
    {GFX_OP_GRADIENT_LINEAR, 1, NULL},
    {GFX_OP_GRADIENT_RADIAL, 1, NULL},
    {GFX_OP_CD_DISC, 1, NULL},
    {GFX_OP_CLIP, 1, NULL},
    {GFX_OP_CLIP_RESET, 1, NULL},
    {GFX_OP_TRANSFORM, 1, NULL},
    {GFX_OP_TRANSFORM_RESET, 1, NULL},
    {GFX_OP_PUSH, 1, NULL},
    {GFX_OP_POP, 1, NULL},
    {GFX_OP_RING, 1, NULL},
    {GFX_OP_ARC, 1, NULL},
    {GFX_OP_ELLIPSE, 1, NULL},
    {GFX_OP_POLYGON, 1, NULL},
    {GFX_OP_CURVE, 1, NULL},
    {GFX_OP_RES_DECLARE, 1, NULL},
    {GFX_OP_RES_CHUNK, 1, NULL},
    {GFX_OP_RES_COMMIT, 1, NULL},
    {GFX_OP_RES_EVICT, 1, NULL},
    {GFX_OP_FONT_FACE, 1, NULL},
    {GFX_OP_INPUT_DESC, 0, "input is the host's, and it does not affect pixels"},
    {GFX_OP_INPUT_STATE, 0, "input is the host's, and it does not affect pixels"},
    {GFX_OP_TEXT, 1, NULL},
    {GFX_OP_TEXT_SHADOW, 1, NULL}, /* the one shadow STATE owner */
    {GFX_OP_POINT, 1, NULL},
    {GFX_OP_COVERAGE_BLIT, 1, NULL},
    {GFX_OP_IMAGE, 1, NULL},
    {GFX_OP_STATE_CORE, 1, NULL},
    {GFX_OP_STATE_HOST, 1, NULL},
    {GFX_OP_MOTION_STATE, 1, NULL}, /* core motion readback; no raster effect */
};

#define CLASS_COUNT (sizeof(g_class) / sizeof(g_class[0]))

/* The RESERVED ids, not a second classification table: a retired opcode is
 * refused by name before either dialect walk reads a payload length, so a
 * flagged frame cannot downgrade it to an unknown-extension skip. Every row is
 * generated from ops.json wire.retired; neither the numbers nor the names are
 * retyped here. */
typedef struct {
  uint8_t opcode;
  const char *name;
  const char *replacement;
} retired_op;

static const retired_op g_retired[] = {
#define GFX_RETIRED_ROW(ident, name, replacement) \
  {(uint8_t)(ident), name, replacement},
GFX_RETIRED_OPS
#undef GFX_RETIRED_ROW
};

#define RETIRED_COUNT (sizeof(g_retired) / sizeof(g_retired[0]))

static const retired_op *find_retired(uint8_t opcode) {
  size_t i;
  /* No retirement is ever shadowed: genops refuses an active layout row on
   * a retired number. Two retired names may share 0x0D (wire v6's
   * fill_rect_v6 and wire v7's rect_v6); the first is the newest retirement
   * and supplies the refusal's name. */
  for (i = 0U; i < RETIRED_COUNT; ++i) {
    if (g_retired[i].opcode == opcode) {
      return &g_retired[i];
    }
  }
  return NULL;
}

const char *gfx_op_retired_name(uint8_t opcode) {
  const retired_op *row = find_retired(opcode);
  return (row != NULL) ? row->name : NULL;
}

const char *gfx_op_retired_replacement(uint8_t opcode) {
  const retired_op *row = find_retired(opcode);
  return (row != NULL) ? row->replacement : NULL;
}

static const op_class *classify(uint8_t opcode) {
  size_t i;
  for (i = 0U; i < CLASS_COUNT; ++i) {
    if (g_class[i].opcode == opcode) {
      return &g_class[i];
    }
  }
  return NULL;
}

int gfx_op_supported(uint8_t opcode) {
  const op_class *entry = classify(opcode);
  return (entry != NULL && entry->supported != 0U) ? 1 : 0;
}

const char *gfx_op_unsupported_reason(uint8_t opcode) {
  const op_class *entry = classify(opcode);
  if (find_retired(opcode) != NULL) {
    /* KDP's reason, byte for byte: a producer sees the same refusal whether
     * the frame was decoded by kdp_frame_decode or by this executor. */
    return GFX_EXEC_RETIRED_REASON;
  }
  if (entry == NULL) {
    return "opcode is not in the KDP v5 table";
  }
  return entry->reason;
}

size_t gfx_op_class_count(void) { return CLASS_COUNT; }

uint8_t gfx_op_class_opcode(size_t index) {
  if (index >= CLASS_COUNT) {
    return 0xFFU; /* not a KDP v5 opcode: the caller asked past the table */
  }
  return g_class[index].opcode;
}

/* Clip and state bookkeeping. The canvas owns a push/pop stack for each; the
 * wire's `clip` sets a rect and `clip_reset` clears it, `push`/`pop` open and
 * close a state scope. Mapping a set onto a push is safe only if the matching
 * reset unwinds exactly what this frame pushed: a reset that popped blindly
 * would eat a clip the HOST had installed before the frame, so the frame
 * records the depth it started at and never pops past it. The same applies to
 * the state stack (`state_depth`), for the same reason. */
/* The public opaque type from gfx_backend.h. Making the executor state the
 * same struct means a backend receives it by pointer and cannot reach its
 * fields: the seam is one function call, not a second renderer. */
struct gfx_backend_exec {
  lk_ccanvas *canvas;
  /* The caller's resource store, or NULL when the caller used gfx_exec_frame
   * rather than gfx_exec_frame_res. NULL is not a degraded mode: it is a host
   * that streams nothing, and every resource op then refuses by name while
   * `text` uses the built-in face and `blit` draws nothing — both of which are
   * exactly what docs/KDP.md §4 rule 3 asks for when a resource is absent. */
  gfx_res_store *res;
  /* Three generic RGB slots, written by GFX_OP_PALETTE_SET and read by
   * GFX_OP_TEXT_RUN through its `slot` field, which is what the retired
   * text_styled row used to be the only reader of. Frame-scoped and alpha 255:
   * a state op in
   * one frame cannot tint the next, and a palette word carries no coverage. */
  lk_rgba palette[3];
  int base_clip_depth;
  int pushed;
  int base_state_depth;
  /* Counted refusals this frame: a ninth push, and a pop with no scope open.
   * Both keep the frame running; the counters are what makes them visible
   * instead of silent. */
  int state_refused;
  int state_underflow;
};
typedef struct gfx_backend_exec exec_state;

/* ---- The transform stage: refusals, and the one place vertices are mapped
 *
 * SCOPE, and the reason it is a SPLIT rather than "all or nothing": a
 * primitive defined by vertices (a segment's two endpoints, a triangle's
 * three, a polygon's n, a curve's control points) is transformed by moving
 * those vertices, and the verb's own fill rule, clip, aperture, dirty
 * bookkeeping and touched count are untouched — the matrix changes WHICH
 * pixels are inside, never how a pixel is written. `text` is the one
 * extent-shaped row with real POINTS: its aligned anchor and glyph origins are
 * Q16 coordinates, so a similarity maps them without an inverse-mapping
 * rasteriser, and Sepia's one angle/em carry the rotation and uniform scale.
 * Every other primitive defined by an axis-aligned EXTENT (x,y,w,h or cx,cy +
 * radius) has no vertices to move: under a rotation its rows become sheared
 * spans, which is inverse mapping and a different rasteriser. Until that
 * exists, such an extent op is REFUSED — counted, named, no pixels — instead
 * of drawn as if the matrix were not there.
 *
 * Returned ONCE per emission, before the op's own gates, so the reason a
 * producer sees names the transform rather than the payload. NULL means "the
 * op may proceed". A NULL `m` cannot reach here: c_xform reads the identity for
 * a NULL canvas, and the identity refuses nothing. */
static const char *xform_refusal(const lk_xform *m, uint8_t opcode) {
  int identity = lk_xform_is_identity(m);

  switch (opcode) {
  case GFX_OP_RECT:
    if (identity) {
      return NULL;
    }
    return "rect: a non-identity transform is not applied to an extent";
  case GFX_OP_ELLIPSE:
    if (identity) {
      return NULL;
    }
    return "ellipse: a non-identity transform is not applied to an extent";
  case GFX_OP_TEXT:
    /* THE ONE TEXT OP (wire v8): a glyph run is made of Q16 POINTS, so an
     * identity, a translation or a rotation+uniform scale is exact. Each
     * non-similarity gets its OWN name — Sepia has one BAM16 angle and one
     * Q8 em, so an affine/shear residue cannot be represented rather than
     * merely being imprecise. The verb maps the origin points and composes
     * the angle (src/text_msdf.c); this gate only decides representability.
     */
    switch (lk_xform_similarity(m)) {
    case LK_XFORM_SIMILARITY_OK:
      return NULL;
    case LK_XFORM_SIMILARITY_SINGULAR:
      return "text: the transform matrix is singular";
    case LK_XFORM_SIMILARITY_MIRROR:
      return "text: the transform matrix is a mirror";
    case LK_XFORM_SIMILARITY_SHEAR:
      return "text: the transform matrix is a shear";
    case LK_XFORM_SIMILARITY_NON_UNIFORM:
      return "text: the transform matrix is not a uniform scale";
    default:
      return "text: the transform matrix is not a similarity";
    }
  case GFX_OP_COVERAGE_BLIT:
    if (identity) {
      return NULL;
    }
    return "coverage_blit: a non-identity transform is not applied to an extent";
  case GFX_OP_IMAGE:
    /* A scaled destination box is still an axis-aligned extent, and the
     * source box has no vertices to move. The loop's edge-to-edge map is its
     * own integer mapping, not a canvas matrix: a second transform path is
     * refused by name here as it is for every other extent. A rotated image
     * carries its own
     * inverse rotation inside the committed box, which is also not the
     * canvas matrix, so the refusal covers both branches. */
    if (identity) {
      return NULL;
    }
    return "image: a non-identity transform is not applied to an extent";
  case GFX_OP_CD_DISC:
    if (identity) return NULL;
    return "cd_disc: a non-identity transform is not applied to an extent";
  case GFX_OP_GRADIENT_LINEAR:
    if (identity) return NULL;
    return "gradient_linear: a transform is not applied to its pixel extent";
  case GFX_OP_GRADIENT_RADIAL:
    if (identity) return NULL;
    return "gradient_radial: a transform is not applied to its pixel extent";
  case GFX_OP_RING:
    if (lk_xform_is_translation(m)) {
      return NULL; /* the centre is a vertex; r and the angles are invariant */
    }
    return "ring: the transform matrix is not a pure translation";
  case GFX_OP_ARC:
    if (lk_xform_is_translation(m)) {
      return NULL; /* centre moves; r, weight and the BAM16 angles do not */
    }
    return "arc: the transform matrix is not a pure translation";
  case GFX_OP_LINE:
  case GFX_OP_POINT:
  case GFX_OP_TRIANGLE:
  case GFX_OP_POLYGON:
  case GFX_OP_CURVE:
    if (!lk_xform_is_singular(m)) {
      return NULL;
    }
    /* Legal state, undrawable content: the vertex set collapses onto a line or
     * a point, so no vertex-defined primitive has an interior. Refusing here
     * (counted, named) is the difference between "the frame said so" and "the
     * verb silently drew nothing", which is the same distinction the curve
     * tessellator's refusals are made for. */
    return "the transform matrix is singular (determinant 0): the vertex set "
           "has no interior";
  /* Geometry-free ops are named, not left to a permissive default: adding
   * a new opcode must force an explicit decision here or it is refused. */
  case GFX_OP_CLEAR: /* fills the panel; no geometry to map */
  case GFX_OP_STYLE:
  case GFX_OP_TEXT_SHADOW:
  case GFX_OP_PUSH:
  case GFX_OP_POP:
  case GFX_OP_INPUT_DESC:
  case GFX_OP_INPUT_STATE:
  case GFX_OP_CLIP:
  case GFX_OP_CLIP_RESET:
  case GFX_OP_TRANSFORM:
  case GFX_OP_TRANSFORM_RESET:
  case GFX_OP_STATE_CORE:
  case GFX_OP_STATE_HOST:
  case GFX_OP_MOTION_STATE:
  case GFX_OP_RES_DECLARE:
  case GFX_OP_RES_CHUNK:
  case GFX_OP_RES_COMMIT:
  case GFX_OP_RES_EVICT:
  case GFX_OP_FONT_FACE:
    return NULL;
  default:
    return "opcode has no transform rule and is refused by default";
  }
}

/* Map `count` (x, y) pairs in place through `m`. BOTH coordinates are read
 * before either is written, so each mapped vertex is a function of the ORIGINAL
 * vertex — mapping y after x would make the result depend on the write order,
 * which is the second face of the "round twice" bug. The values stay in the
 * int16 domain because lk_xform_map_* saturates there (gyrfalcon.h), which is
 * also the domain the vertex verbs take. */
static void xform_map_pairs(const lk_xform *m, int16_t *xy, int count) {
  int i;
  for (i = 0; i < count; ++i) {
    int x = (int)xy[2 * i];
    int y = (int)xy[2 * i + 1];
    xy[2 * i] = (int16_t)lk_xform_map_x(m, x, y);
    xy[2 * i + 1] = (int16_t)lk_xform_map_y(m, x, y);
  }
}

/* THE ONE PLACE A PEN BECOMES A PAINT.
 *
 * Every pen-consuming draw goes through here — ring and arc (stroke), ellipse,
 * polygon, curve (fill), and the two colour-bearing survivors fill_rect and
 * circle (their wire colour, the pen's alpha) — so the pen's ALPHA is applied
 * once, in one expression, and there is no draw that can quietly skip it. A
 * second `gfx_rgb565_to_rgba(...)` call in a new case is exactly how an alpha
 * gets dropped on one shape while its neighbours composite properly, which is
 * why the helper exists rather than seven copies of two lines.
 *
 * The INK arrives already resolved by the pen's own accessor
 * (c_pen_fill_rgba / c_pen_stroke_rgba), and that is a second reason this is
 * the only place a pen becomes a paint: the pen stores 8-BIT channels
 * (gyrfalcon_color.h lk_pen), so the colour a draw paints is the colour a
 * producer set, with no 565 quantisation anywhere on the path — the lossy
 * projection exists only as c_pen_fill_colour/c_pen_stroke_colour, which no
 * draw uses (see the pen_rgb888 case below).
 *
 * The accessors answer a = 255 — a solid ink has no coverage of its own — so
 * the pen's alpha is the coverage the wire carries, and it is written over
 * that 255 here. At the default alpha 255 this is a no-op on the byte and
 * every frame drawn before the op existed is unchanged, which is what makes
 * the default cost nothing (proved by frame hash, not by a fast path).
 *
 * The ink is passed in rather than read here because the stroke and the fill
 * are two different colours on one pen; the alpha is the one number they
 * share. A paint is resolved ONCE at the op boundary (never per pixel) — the
 * verbs take an lk_cpaint, they do not know a pen exists. */
static lk_cpaint pen_paint(const lk_ccanvas *c, lk_rgba ink) {
  (void)c; /* v6: the alpha is already the ink's own RGBA byte */
  return lk_cpaint_solid(ink);
}

/* THE ONE STYLE -> SHAPE HANDOFF.
 *
 * A native shape op carries geometry only. This is where the unified 18-byte
 * style record becomes two resolved paints plus the stroke geometry: mask bits
 * 0/1, both inks, weight, cap/join and the canvas' single blend (already set
 * by c_pen_set_style_v6). Both bits off is a counted, NAMED skip; no shape
 * ever borrows one ink to stand in for the other. The bounded stroke band has
 * an engine ceiling, so an oversized weight is named-refused whole rather
 * than truncated.
 */
#define GFX_SHAPE_STROKE_MAX GFX_DOMAIN_STYLE_STROKE_WEIGHT_MAX
static int shape_style(const lk_ccanvas *c, const char *no_ink,
                       const char *big_weight,
                       lk_shape_style *st, const char **why) {
  uint8_t mask = c_pen_mask(c);
  if ((mask & (LK_STYLE_FILL_ON | LK_STYLE_STROKE_ON)) == 0U) {
    *why = no_ink;
    return 0;
  }
  st->fill_on = (mask & LK_STYLE_FILL_ON) != 0U;
  st->stroke_on = (mask & LK_STYLE_STROKE_ON) != 0U;
  st->fill = pen_paint(c, c_pen_fill_rgba(c));
  st->stroke = pen_paint(c, c_pen_stroke_rgba(c));
  st->weight = c_pen_stroke_weight(c);
  st->cap = c_pen_stroke_cap(c);
  st->join = c_pen_stroke_join(c);
  if (st->stroke_on && (unsigned)st->weight > GFX_SHAPE_STROKE_MAX) {
    *why = big_weight;
    return 0;
  }
  return 1;
}

/* Draw one op. Returns 1 when it reached the canvas, 0 when it must be skipped
 * for a payload reason, in which case `*why` names the reason. */
/* The stop list is validated WHOLE before a pixel: count, exact blob length,
 * reserved byte, strict position order and the pinned 0/255 endpoints. No
 * clamp, no truncation and no partial draw. */
static int gradient_stops_ok(const uint8_t *count_at, const uint8_t *reserved,
                             const uint8_t *stops, size_t fixed,
                             size_t payload_size, const char **why) {
  unsigned count = (unsigned)*count_at;
  unsigned i;
  if (count < GFX_DOMAIN_GRADIENT_COUNT_MIN ||
      count > GFX_DOMAIN_GRADIENT_COUNT_MAX) {
    *why = "gradient: count is outside the generated 2..255 domain";
    return 0;
  }
  if (payload_size != fixed + (size_t)count * GFX_DOMAIN_GRADIENT_STOP_BYTES) {
    *why = "gradient: the stop blob is not exactly 3*count bytes";
    return 0;
  }
  if (*reserved != 0U) {
    *why = "gradient: the reserved byte is nonzero";
    return 0;
  }
  if (stops[0] != GFX_DOMAIN_GRADIENT_POSITION_MIN ||
      stops[(size_t)(count - 1U) * GFX_DOMAIN_GRADIENT_STOP_BYTES] !=
          GFX_DOMAIN_GRADIENT_POSITION_MAX) {
    *why = "gradient: the first stop must be 0 and the last 255";
    return 0;
  }
  for (i = 1U; i < count; ++i) {
    if (stops[(size_t)i * GFX_DOMAIN_GRADIENT_STOP_BYTES] <=
        stops[(size_t)(i - 1U) * GFX_DOMAIN_GRADIENT_STOP_BYTES]) {
      *why = "gradient: stop positions are unsorted or duplicated";
      return 0;
    }
  }
  return 1;
}

/* The resource-streaming cases, kept together because they are one state
 * machine: declare/chunk/commit/evict/face all refuse by name from the store
 * and all read their fields at the generated offsets. Pass 1 has already
 * proved the payload, so no size argument is needed here. */
static int draw_res_op(exec_state *state, uint8_t opcode, const uint8_t *p,
                       const char **why) {
  switch (opcode) {
  case GFX_OP_RES_DECLARE: {
    const char *refused = gfx_res_declare(
        state->res, gfxi_get_u16(p + GFX_OP_RES_DECLARE_RES_OFF),
        (int)gfxi_get_u8(p + GFX_OP_RES_DECLARE_KIND_OFF),
        (int)gfxi_get_u8(p + GFX_OP_RES_DECLARE_LOD_OFF),
        (int)gfxi_get_u16(p + GFX_OP_RES_DECLARE_W_OFF),
        (int)gfxi_get_u16(p + GFX_OP_RES_DECLARE_H_OFF),
        (int)gfxi_get_u8(p + GFX_OP_RES_DECLARE_FMT_OFF),
        gfxi_get_u32(p + GFX_OP_RES_DECLARE_BYTES_OFF));
    if (refused != NULL) {
      *why = refused;
      return 0;
    }
    return 1;
  }

  case GFX_OP_RES_CHUNK: {
    const char *refused = gfx_res_chunk(
        state->res, gfxi_get_u16(p + GFX_OP_RES_CHUNK_RES_OFF),
        gfxi_get_u32(p + GFX_OP_RES_CHUNK_OFFSET_OFF),
        p + GFX_OP_RES_CHUNK_PAYLOAD,
        gfxi_get_u16(p + GFX_OP_RES_CHUNK_N_OFF));
    if (refused != NULL) {
      *why = refused;
      return 0;
    }
    return 1;
  }

  case GFX_OP_RES_COMMIT: {
    const char *refused =
        gfx_res_commit(state->res, gfxi_get_u16(p + GFX_OP_RES_COMMIT_RES_OFF),
                       gfxi_get_u32(p + GFX_OP_RES_COMMIT_CRC32_OFF));
    if (refused != NULL) {
      *why = refused;
      return 0;
    }
    return 1;
  }

  case GFX_OP_RES_EVICT:
    gfx_res_evict(state->res, gfxi_get_u16(p + GFX_OP_RES_EVICT_RES_OFF));
    return 1;

  case GFX_OP_FONT_FACE: {
    const char *refused = gfx_res_font_face(
        state->res, (int)gfxi_get_u8(p + GFX_OP_FONT_FACE_FONT_OFF),
        (int)gfxi_get_u8(p + GFX_OP_FONT_FACE_FLAGS_OFF),
        (int)gfxi_get_u16(p + GFX_OP_FONT_FACE_WEIGHT_OFF),
        (int)gfxi_get_u8(p + GFX_OP_FONT_FACE_FALLBACK_OFF),
        (const char *)(p + GFX_OP_FONT_FACE_PAYLOAD),
        (int)gfxi_get_u8(p + GFX_OP_FONT_FACE_N_OFF));
    if (refused != NULL) {
      *why = refused;
      return 0;
    }
    return 1;
  }

  default:
    *why = "resource op is not dispatchable in this build";
    return 0;
  }
}

static int draw_op(exec_state *state, uint8_t opcode, const uint8_t *p,
                   size_t payload_size, const char **why) {
  lk_ccanvas *c = state->canvas;
  const lk_xform *m = c_xform(c);
  const char *xform_why = xform_refusal(m, opcode);
  lk_rgba ink;

  if (xform_why != NULL) {
    *why = xform_why;
    return 0;
  }

  switch (opcode) {
  case GFX_OP_CLEAR:
    /* The frame background is a paint definition, not pen ink: clear keeps
     * its u16 RGB565 colour in v6. */
    ink = gfx_rgb565_to_rgba(gfxi_get_u16(p + GFX_OP_CLEAR_COLOUR_OFF));
    c_clear(c, ink);
    return 1;

  case GFX_OP_STYLE: {
    uint8_t mask = gfxi_get_u8(p + GFX_OP_STYLE_MASK_OFF);
    uint8_t cap = gfxi_get_u8(p + GFX_OP_STYLE_CAP_OFF);
    uint8_t join = gfxi_get_u8(p + GFX_OP_STYLE_JOIN_OFF);
    uint8_t blend = gfxi_get_u8(p + GFX_OP_STYLE_BLEND_OFF);
    if ((mask & (uint8_t)~LK_STYLE_MASK_KNOWN) != 0U) {
      *why = "style: mask sets a reserved bit (all-or-nothing refusal)";
      return 0;
    }
    if (cap > LK_CAP_MAX || join > LK_JOIN_MAX ||
        !lk_blend_mode_supported((int)blend)) {
      *why = "style: cap/join/blend outside the named domains (SRC and SRC_IN "
             "are reserved)";
      return 0;
    }
    c_pen_set_style_v6(c, mask,
                       gfxi_get_u8(p + GFX_OP_STYLE_FILL_R_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_FILL_G_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_FILL_B_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_FILL_A_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_STROKE_R_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_STROKE_G_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_STROKE_B_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_STROKE_A_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_TEXT_R_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_TEXT_G_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_TEXT_B_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_TEXT_A_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_STROKE_WEIGHT_OFF),
                       gfxi_get_u8(p + GFX_OP_STYLE_TEXT_STROKE_WEIGHT_OFF),
                       cap, join, blend);
    return 1;
  }

  case GFX_OP_RECT: {
    lk_shape_style st;
    if (c == NULL) {
      return 1;
    }
    if (!shape_style(c, "rect: style fill and stroke bits are both off",
                     "rect: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    c_shape_rect(c, (int)gfxi_get_i16(p + GFX_OP_RECT_X_OFF),
                 (int)gfxi_get_i16(p + GFX_OP_RECT_Y_OFF),
                 (int)gfxi_get_u16(p + GFX_OP_RECT_W_OFF),
                 (int)gfxi_get_u16(p + GFX_OP_RECT_H_OFF),
                 (int)gfxi_get_u8(p + GFX_OP_RECT_RADIUS_OFF), st);
    return 1;
  }

  case GFX_OP_LINE: {
    int x0 = (int)gfxi_get_i16(p + GFX_OP_LINE_X0_OFF);
    int y0 = (int)gfxi_get_i16(p + GFX_OP_LINE_Y0_OFF);
    int x1 = (int)gfxi_get_i16(p + GFX_OP_LINE_X1_OFF);
    int y1 = (int)gfxi_get_i16(p + GFX_OP_LINE_Y1_OFF);
    lk_shape_style st;
    if (c == NULL) {
      return 1;
    }
    if (!c_pen_stroke_enabled(c)) {
      *why = "line: the style's stroke bit is off";
      return 0;
    }
    if (!shape_style(c, "line: style fill and stroke bits are both off",
                     "line: stroke_weight exceeds the generated domain",
                     &st, why)) {
      return 0;
    }
    st.fill_on = 0; /* a line is stroke-only at every weight */
    c_shape_line(c, lk_xform_map_x(m, x0, y0), lk_xform_map_y(m, x0, y0),
                 lk_xform_map_x(m, x1, y1), lk_xform_map_y(m, x1, y1), st);
    return 1;
  }

  case GFX_OP_TRIANGLE: {
    int x[3], y[3];
    lk_shape_style st;
    x[0] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_X0_OFF);
    y[0] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_Y0_OFF);
    x[1] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_X1_OFF);
    y[1] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_Y1_OFF);
    x[2] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_X2_OFF);
    y[2] = (int)gfxi_get_i16(p + GFX_OP_TRIANGLE_Y2_OFF);
    if (c == NULL) {
      return 1;
    }
    if (!shape_style(c, "triangle: style fill and stroke bits are both off",
                     "triangle: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    c_shape_triangle(c, lk_xform_map_x(m, x[0], y[0]),
                     lk_xform_map_y(m, x[0], y[0]),
                     lk_xform_map_x(m, x[1], y[1]),
                     lk_xform_map_y(m, x[1], y[1]),
                     lk_xform_map_x(m, x[2], y[2]),
                     lk_xform_map_y(m, x[2], y[2]), st);
    return 1;
  }

  case GFX_OP_GRADIENT_LINEAR: {
    const uint8_t *stops = p + GFX_OP_GRADIENT_LINEAR_PAYLOAD;
    int x0 = (int)gfxi_get_i16(p + GFX_OP_GRADIENT_LINEAR_X0_OFF);
    int y0 = (int)gfxi_get_i16(p + GFX_OP_GRADIENT_LINEAR_Y0_OFF);
    int x1 = (int)gfxi_get_i16(p + GFX_OP_GRADIENT_LINEAR_X1_OFF);
    int y1 = (int)gfxi_get_i16(p + GFX_OP_GRADIENT_LINEAR_Y1_OFF);
    if (!gradient_stops_ok(p + GFX_OP_GRADIENT_LINEAR_COUNT_OFF,
                           p + GFX_OP_GRADIENT_LINEAR_RESERVED_OFF, stops,
                           GFX_OP_GRADIENT_LINEAR_PAYLOAD, payload_size, why)) {
      return 0;
    }
    if (x0 == x1 && y0 == y1) {
      *why = "gradient_linear: a zero-length axis has no projection";
      return 0;
    }
    if (c == NULL || !c_pen_fill_enabled(c)) {
      if (c != NULL) {
        *why = "gradient_linear: the style's fill bit is off";
        return 0;
      }
      return 1;
    }
    c_gradient_linear(c, x0, y0, x1, y1,
                      gfxi_get_u8(p + GFX_OP_GRADIENT_LINEAR_COUNT_OFF),
                      stops, pen_paint(c, c_pen_fill_rgba(c)));
    return 1;
  }

  case GFX_OP_GRADIENT_RADIAL: {
    const uint8_t *stops = p + GFX_OP_GRADIENT_RADIAL_PAYLOAD;
    int r = (int)gfxi_get_u16(p + GFX_OP_GRADIENT_RADIAL_R_OFF);
    if (!gradient_stops_ok(p + GFX_OP_GRADIENT_RADIAL_COUNT_OFF,
                           p + GFX_OP_GRADIENT_RADIAL_RESERVED_OFF, stops,
                           GFX_OP_GRADIENT_RADIAL_PAYLOAD, payload_size, why)) {
      return 0;
    }
    if (r == 0) {
      *why = "gradient_radial: r == 0 has no squared-radius domain";
      return 0;
    }
    if (c == NULL || !c_pen_fill_enabled(c)) {
      if (c != NULL) {
        *why = "gradient_radial: the style's fill bit is off";
        return 0;
      }
      return 1;
    }
    c_gradient_radial(c, (int)gfxi_get_i16(p + GFX_OP_GRADIENT_RADIAL_CX_OFF),
                      (int)gfxi_get_i16(p + GFX_OP_GRADIENT_RADIAL_CY_OFF), r,
                      gfxi_get_u8(p + GFX_OP_GRADIENT_RADIAL_COUNT_OFF),
                      stops, pen_paint(c, c_pen_fill_rgba(c)));
    return 1;
  }

  case GFX_OP_CD_DISC:
    if (c == NULL || !c_pen_fill_enabled(c)) {
      if (c != NULL) {
        *why = "cd_disc: the style's fill bit is off";
        return 0;
      }
      return 1;
    }
    c_cd_disc(c, (int)gfxi_get_i16(p + GFX_OP_CD_DISC_CX_OFF),
              (int)gfxi_get_i16(p + GFX_OP_CD_DISC_CY_OFF),
              (int)gfxi_get_u16(p + GFX_OP_CD_DISC_RADIUS_OFF),
              (int)gfxi_get_u16(p + GFX_OP_CD_DISC_PHASE_OFF),
              (int)gfxi_get_u16(p + GFX_OP_CD_DISC_LIGHT_OFF),
              (int)gfxi_get_u8(p + GFX_OP_CD_DISC_GAIN_OFF),
              (int)gfxi_get_u8(p + GFX_OP_CD_DISC_FLAGS_OFF),
              (int)gfxi_get_u8(p + GFX_OP_CD_DISC_SEED_OFF));
    return 1;

  case GFX_OP_TEXT: {
    char text[GFX_OPS_TEXT_CAP + 1];
    uint8_t font = gfxi_get_u8(p + GFX_OP_TEXT_FONT_OFF);
    uint8_t align = gfxi_get_u8(p + GFX_OP_TEXT_ALIGN_OFF);
    uint8_t n = gfxi_get_u8(p + GFX_OP_TEXT_N_OFF);
    uint8_t flags = gfxi_get_u8(p + GFX_OP_TEXT_FLAGS_OFF);
    uint16_t angle = gfxi_get_u16(p + GFX_OP_TEXT_ANGLE_BAM16_OFF);
    uint16_t em_q8 = gfxi_get_u16(p + GFX_OP_TEXT_EM_Q8_OFF);
    int16_t tracking = gfxi_get_i16(p + GFX_OP_TEXT_TRACKING_Q8_OFF);
    int16_t word = gfxi_get_i16(p + GFX_OP_TEXT_WORD_Q8_OFF);
    lk_text_shadow shadow = c_pen_text_shadow(c);
    uint8_t i;
    uint8_t mask = c_pen_mask(c);
    int face_on = (mask & LK_STYLE_FILL_ON) != 0U;
    int band_on = (mask & LK_STYLE_TEXT_STROKE_ON) != 0U;
    int band_weight = c_pen_text_stroke_weight(c);

    if (align > GFX_DOMAIN_TEXT_ALIGN_MAX) {
      *why = "text: align is outside 0 left, 1 centre, 2 right";
      return 0;
    }
    if ((flags & (uint8_t)~GFX_DOMAIN_TEXT_FLAG_KNOWN) != 0U) {
      *why = "text: flags sets a bit the wire does not define";
      return 0;
    }
    if (n < GFX_DOMAIN_TEXT_N_MIN || n > GFX_DOMAIN_TEXT_N_MAX) {
      *why = "text: n is outside 1..GFX_DOMAIN_TEXT_N_MAX";
      return 0;
    }
    if (em_q8 < GFX_DOMAIN_TEXT_EM_Q8_MIN) {
      *why = "text: em_q8 is below one Q8 pixel";
      return 0;
    }
    if (band_on &&
        (unsigned)band_weight > GFX_DOMAIN_STYLE_TEXT_STROKE_WEIGHT_MAX) {
      *why = "text: the glyph stroke band exceeds Sepia's generated domain";
      return 0;
    }
    if (!face_on && !band_on && shadow.enable == 0U) {
      *why = "text: no face, band or shadow is enabled by state";
      return 0;
    }
    if (c == NULL) {
      return 1;
    }
    for (i = 0U; i < n; ++i) {
      text[i] = (char)p[GFX_OP_TEXT_PAYLOAD + i];
    }
    text[n] = '\0';
    if (!gfx_text_msdf_res(c, state->res,
                           (int)gfxi_get_i16(p + GFX_OP_TEXT_X_OFF),
                           (int)gfxi_get_i16(p + GFX_OP_TEXT_Y_OFF),
                           (int)font, angle, em_q8, (int)align, text, (int)n,
                           (int)tracking, (int)word, (int)flags,
                           c_pen_fill_rgba(c), c_pen_text_rgba(c),
                           face_on, band_on, band_weight, why)) {
      return 0;
    }
    return 1;
  }

  case GFX_OP_TEXT_SHADOW: {
    lk_text_shadow s;
    s.enable = gfxi_get_u8(p + GFX_OP_TEXT_SHADOW_ENABLE_OFF);
    s.colour = gfxi_get_u8(p + GFX_OP_TEXT_SHADOW_COLOUR_OFF);
    s.opacity = gfxi_get_u8(p + GFX_OP_TEXT_SHADOW_OPACITY_OFF);
    s.reserved = gfxi_get_u8(p + GFX_OP_TEXT_SHADOW_RESERVED_OFF);
    s.angle_bam16 = gfxi_get_u16(p + GFX_OP_TEXT_SHADOW_ANGLE_BAM16_OFF);
    s.distance_q8 = gfxi_get_i16(p + GFX_OP_TEXT_SHADOW_DISTANCE_Q8_OFF);
    s.blur_q8 = gfxi_get_u16(p + GFX_OP_TEXT_SHADOW_BLUR_Q8_OFF);
    s.grow_q8 = gfxi_get_i16(p + GFX_OP_TEXT_SHADOW_GROW_Q8_OFF);
    if (!c_pen_set_text_shadow(c, s)) {
      *why = "text_shadow: colour>2, reserved bit, or unknown enable value";
      return 0;
    }
    return 1;
  }

  case GFX_OP_POINT: {
    int x = (int)gfxi_get_i16(p + GFX_OP_POINT_X_OFF);
    int y = (int)gfxi_get_i16(p + GFX_OP_POINT_Y_OFF);
    lk_shape_style st;
    if (c == NULL) {
      return 1;
    }
    if (!c_pen_stroke_enabled(c) || c_pen_stroke_weight(c) <= 0) {
      *why = "point: stroke bit and stroke_weight > 0 are required (fill is never used)";
      return 0;
    }
    if (!shape_style(c, "point: style fill and stroke bits are both off",
                     "point: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    st.fill_on = 0;
    st.stroke_on = 1;
    c_shape_point(c, lk_xform_map_x(m, x, y), lk_xform_map_y(m, x, y), st);
    return 1;
  }

  case GFX_OP_COVERAGE_BLIT: {
    const uint16_t w = gfxi_get_u16(p + GFX_OP_COVERAGE_BLIT_W_OFF);
    const uint16_t h = gfxi_get_u16(p + GFX_OP_COVERAGE_BLIT_H_OFF);
    const uint16_t stride = gfxi_get_u16(p + GFX_OP_COVERAGE_BLIT_STRIDE_OFF);
    const uint16_t n = gfxi_get_u16(p + GFX_OP_COVERAGE_BLIT_N_OFF);
    uint8_t which = gfxi_get_u8(p + GFX_OP_COVERAGE_BLIT_INK_OFF);
    if (w > 0U && h > 0U && (size_t)stride >= (size_t)w) {
      const size_t need = (size_t)(h - 1U) * (size_t)stride + (size_t)w;
      if ((size_t)n < need) {
        *why = "coverage_blit: the coverage blob is shorter than the box's rows";
        return 0;
      }
    }
    if (c == NULL) {
      return 1;
    }
    if (which == 0U) {
      if (!c_pen_fill_enabled(c)) {
        *why = "coverage_blit: fill ink selected but the style's fill bit is off";
        return 0;
      }
      ink = c_pen_fill_rgba(c);
    } else if (which == 1U) {
      if (!c_pen_stroke_enabled(c)) {
        *why = "coverage_blit: stroke ink selected but the style's stroke bit is off";
        return 0;
      }
      ink = c_pen_stroke_rgba(c);
    } else if (which == 2U) {
      if (!c_pen_text_stroke_enabled(c)) {
        *why = "coverage_blit: text-stroke ink selected but its style bit is off";
        return 0;
      }
      ink = c_pen_text_stroke_rgba(c);
    } else {
      *why = "coverage_blit: `ink` is not 0 fill, 1 stroke or 2 text-stroke";
      return 0;
    }
    c_blit_a8(c, (int)gfxi_get_i16(p + GFX_OP_COVERAGE_BLIT_X_OFF),
              (int)gfxi_get_i16(p + GFX_OP_COVERAGE_BLIT_Y_OFF), (int)w, (int)h,
              p + GFX_OP_COVERAGE_BLIT_PAYLOAD, (int)stride,
              lk_cpaint_solid(ink));
    return 1;
  }

  case GFX_OP_IMAGE: {
    /* Unchanged sampler: image's flags/dither/alpha/angle belong to the
     * resource, not the pen, so style has no say here. */
    gfx_res_view image;
    uint16_t res = gfxi_get_u16(p + GFX_OP_IMAGE_RES_OFF);
    uint8_t flags = gfxi_get_u8(p + GFX_OP_IMAGE_FLAGS_OFF);
    uint8_t dither = gfxi_get_u8(p + GFX_OP_IMAGE_DITHER_OFF);
    uint8_t alpha = gfxi_get_u8(p + GFX_OP_IMAGE_ALPHA_OFF);
    int w = (int)gfxi_get_u16(p + GFX_OP_IMAGE_W_OFF);
    int h = (int)gfxi_get_u16(p + GFX_OP_IMAGE_H_OFF);
    int x = (int)gfxi_get_i16(p + GFX_OP_IMAGE_X_OFF);
    int y = (int)gfxi_get_i16(p + GFX_OP_IMAGE_Y_OFF);
    uint16_t angle = gfxi_get_u16(p + GFX_OP_IMAGE_ANGLE_OFF);

    if (!gfx_res_view_highest(state->res, res, &image)) {
      *why = "image: the resource has no committed LOD";
      return 0;
    }
    if ((flags & ~(uint8_t)GFX_IMAGE_FLAG_KNOWN) != 0U) {
      *why = "image: `flags` sets a bit the wire does not define";
      return 0;
    }
    if (dither > (uint8_t)GFX_IMAGE_DITHER_ORDERED) {
      *why = "image: `dither` is not 0 exact or 1 ordered";
      return 0;
    }
    if (w == 0 || h == 0 || image.w == 0U || image.h == 0U) {
      *why = "image: the box or the committed LOD has a zero extent";
      return 0;
    }
    if (angle != 0U && (w != (int)image.w || h != (int)image.h)) {
      *why = "image: a rotated image must use the LOD's own box";
      return 0;
    }
    if (angle != 0U && image.fmt != GFX_RES_FMT_RGB444) {
      *why = "image: no rotated sampler for a committed LOD that is not RGB444";
      return 0;
    }
    if (angle == 0U && (w != (int)image.w || h != (int)image.h) &&
        image.fmt != GFX_RES_FMT_RGB444) {
      *why = "image: no scaler for a committed LOD that is not RGB444: a box "
             "that is not the LOD's own box needs an RGB444 scaler";
      return 0;
    }
    if (c == NULL) {
      return 1;
    }
    if (angle != 0U) {
      if (!gfx_res_draw_sprite(c, x, y, w, h, &image, angle, flags, dither,
                               alpha)) {
        *why = "image: the rotated path refused this run (flags, dither, or a "
               "row-fade at alpha 0)";
        return 0;
      }
      return 1;
    }
    if (w == (int)image.w && h == (int)image.h && flags == 0U) {
      if (!gfx_res_draw_image(c, x, y, w, h, &image, (int)alpha)) {
        *why = "image: the committed LOD cannot be drawn (no decoder in this "
               "build for jpeg/png)";
        return 0;
      }
      return 1;
    }
    if (!gfx_res_draw_image_scaled(c, x, y, w, h, &image, flags, dither,
                                   alpha)) {
      *why = "image: the scaled path refused this run (flags, dither, or a "
             "row-fade at alpha 0)";
      return 0;
    }
    return 1;
  }

  case GFX_OP_CLIP: {
    lk_rect rect;
    rect.x = (int)gfxi_get_i16(p + GFX_OP_CLIP_X_OFF);
    rect.y = (int)gfxi_get_i16(p + GFX_OP_CLIP_Y_OFF);
    rect.w = (int)gfxi_get_u16(p + GFX_OP_CLIP_W_OFF);
    rect.h = (int)gfxi_get_u16(p + GFX_OP_CLIP_H_OFF);
    if (c != NULL && !c_clip_push(c, rect)) {
      *why = "clip: the clip stack is at LK_COLOR_CLIP_MAX (named refusal)";
      return 0;
    }
    if (c != NULL) {
      state->pushed++;
    }
    return 1;
  }

  case GFX_OP_CLIP_RESET: {
    int floor = state->base_clip_depth;
    if (c != NULL && c->state_depth > 0) {
      const int scope_floor = c->state[c->state_depth - 1].clip_depth;
      if (scope_floor > floor) {
        floor = scope_floor;
      }
    }
    while (state->pushed > 0 && c != NULL && c->clip_depth > floor) {
      c_clip_pop(c);
      state->pushed--;
    }
    state->pushed = 0;
    return 1;
  }

  case GFX_OP_TRANSFORM: {
    int32_t m6, m7, m8;
    lk_xform next;
    if (c == NULL) {
      return 1;
    }
    m6 = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 6);
    m7 = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 7);
    m8 = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 8);
    if (m6 != 0 || m7 != 0 || m8 != (int32_t)LK_XFORM_ONE) {
      *why = "transform: the third row is not {0, 0, 65536}, a projective map";
      return 0;
    }
    next.a = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 0);
    next.c = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 1);
    next.e = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 2);
    next.b = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 3);
    next.d = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 4);
    next.f = gfxi_get_i32(p + GFX_OP_TRANSFORM_PAYLOAD + 4 * 5);
    c_xform_set(c, &next);
    return 1;
  }

  case GFX_OP_TRANSFORM_RESET:
    if (c == NULL) {
      return 1;
    }
    c_xform_reset(c);
    return 1;

  case GFX_OP_PUSH:
    if (c == NULL) {
      return 1;
    }
    if (!c_state_push(c)) {
      state->state_refused++;
      *why = "push refused: GFX_STATE_MAX (8) state scopes are already open";
      return 0;
    }
    return 1;

  case GFX_OP_POP:
    if (c == NULL) {
      return 1;
    }
    if (c->state_depth <= state->base_state_depth) {
      state->state_underflow++;
      *why = "pop refused: no state scope is open in this frame";
      return 0;
    }
    c_state_pop(c);
    return 1;

  case GFX_OP_RING:
  case GFX_OP_ARC: {
    int weight;
    if (c == NULL) {
      return 1;
    }
    if (!c_pen_stroke_enabled(c)) {
      *why = "no stroke pen is set (style stroke bit off)";
      return 0;
    }
    weight = c_pen_stroke_weight(c);
    if (weight <= 0 ||
        (unsigned)weight > GFX_DOMAIN_STYLE_STROKE_WEIGHT_MAX) {
      *why = "ring/arc: stroke weight is 0 or above the generated domain";
      return 0;
    }
    {
      /* One blend governs every draw: no per-stroke override survives v6. */
      int cx;
      int cy;
      lk_cpaint paint = pen_paint(c, c_pen_stroke_rgba(c));
      if (opcode == (uint8_t)GFX_OP_RING) {
        cx = (int)gfxi_get_i16(p + GFX_OP_RING_CX_OFF);
        cy = (int)gfxi_get_i16(p + GFX_OP_RING_CY_OFF);
        c_ring(c, lk_xform_map_x(m, cx, cy), lk_xform_map_y(m, cx, cy),
               (int)gfxi_get_u16(p + GFX_OP_RING_R_OFF), weight, paint);
      } else {
        cx = (int)gfxi_get_i16(p + GFX_OP_ARC_CX_OFF);
        cy = (int)gfxi_get_i16(p + GFX_OP_ARC_CY_OFF);
        c_arc(c, lk_xform_map_x(m, cx, cy), lk_xform_map_y(m, cx, cy),
              (int)gfxi_get_u16(p + GFX_OP_ARC_R_OFF), weight,
              (int)gfxi_get_u16(p + GFX_OP_ARC_ANG0_OFF),
              (int)gfxi_get_u16(p + GFX_OP_ARC_ANG1_OFF), paint);
      }
    }
    return 1;
  }

  case GFX_OP_ELLIPSE: {
    lk_shape_style st;
    if (c == NULL) {
      return 1;
    }
    if (!shape_style(c, "ellipse: style fill and stroke bits are both off",
                     "ellipse: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    c_shape_ellipse(c, (int)gfxi_get_i16(p + GFX_OP_ELLIPSE_CX_OFF),
                    (int)gfxi_get_i16(p + GFX_OP_ELLIPSE_CY_OFF),
                    (int)gfxi_get_u16(p + GFX_OP_ELLIPSE_RX_OFF),
                    (int)gfxi_get_u16(p + GFX_OP_ELLIPSE_RY_OFF), st);
    return 1;
  }

  case GFX_OP_POLYGON: {
    int16_t xy[2 * C_POLY_MAX_VERTICES];
    uint8_t count = gfxi_get_u8(p + GFX_OP_POLYGON_COUNT_OFF);
    lk_shape_style st;
    int i;
    if (c == NULL) {
      return 1;
    }
    if (!shape_style(c, "polygon: style fill and stroke bits are both off",
                     "polygon: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    if (count < 3U) {
      *why = "polygon: fewer than 3 vertices has no interior";
      return 0;
    }
    for (i = 0; i < (int)count; ++i) {
      xy[2 * i] = gfxi_get_i16(p + GFX_OP_POLYGON_PAYLOAD + 4 * i);
      xy[2 * i + 1] = gfxi_get_i16(p + GFX_OP_POLYGON_PAYLOAD + 4 * i + 2);
    }
    xform_map_pairs(m, xy, (int)count);
    c_shape_polygon(c, xy, (int)count, st);
    return 1;
  }

  case GFX_OP_CURVE: {
    int16_t pts[2 * C_CURVE_MAX_POINTS];
    uint8_t count = gfxi_get_u8(p + GFX_OP_CURVE_COUNT_OFF);
    c_curve_result curve;
    lk_shape_style st;
    int i;
    if (c == NULL) {
      return 1;
    }
    if (!shape_style(c, "curve: style fill and stroke bits are both off",
                     "curve: stroke_weight exceeds the bounded band",
                     &st, why)) {
      return 0;
    }
    for (i = 0; i < (int)count; ++i) {
      pts[2 * i] = gfxi_get_i16(p + GFX_OP_CURVE_PAYLOAD + 4 * i);
      pts[2 * i + 1] = gfxi_get_i16(p + GFX_OP_CURVE_PAYLOAD + 4 * i + 2);
    }
    xform_map_pairs(m, pts, (int)count);
    curve = c_shape_curve(c, (int)gfxi_get_u8(p + GFX_OP_CURVE_KIND_OFF), pts,
                          (int)count, (int)gfxi_get_u8(p + GFX_OP_CURVE_TOL_OFF),
                          (int)gfxi_get_u8(p + GFX_OP_CURVE_CLOSED_OFF), st);
    if (curve.vertices < 3) {
      *why = (curve.reason != NULL) ? curve.reason
                                   : "the curve produced nothing to fill";
      return 0;
    }
    return 1;
  }

  /* The five resource-streaming verbs are a contiguous block: the store
   * owns every refusal string and every field offset, so draw_op only hands
   * the opcode and its validated payload to this one helper. */
  case GFX_OP_RES_DECLARE:
  case GFX_OP_RES_CHUNK:
  case GFX_OP_RES_COMMIT:
  case GFX_OP_RES_EVICT:
  case GFX_OP_FONT_FACE:
    return draw_res_op(state, opcode, p, why);

  case GFX_OP_STATE_CORE:
  case GFX_OP_STATE_HOST:
  case GFX_OP_MOTION_STATE:
    return 1;

  default:
    *why = "opcode is not dispatchable in this build";
    return 0;
  }
}

/* Flagged length bytes, TLV extents and retired ids are wire rules, not
 * executor policy: the same shared body KDP's decoder compiles classifies
 * them here. This engine supplies its generated layout type and payload
 * function; the named refusals below stay this engine's own. */
#define OPS_PREFIX_LAYOUT_T gfx_op_layout
#define OPS_PREFIX_PAYLOAD_FN gfx_op_payload_size
#define OPS_PREFIX_LINKAGE static
#define OPS_PREFIX_FN gfx_wire_prefix
#define OPS_PREFIX_IS_RETIRED(op) (find_retired((uint8_t)(op)) != NULL)
#include "../../shared/wire_prefix.inc"
#undef OPS_PREFIX_IS_RETIRED
#undef OPS_PREFIX_FN
#undef OPS_PREFIX_LINKAGE
#undef OPS_PREFIX_PAYLOAD_FN
#undef OPS_PREFIX_LAYOUT_T

/* ── The backend seam ──────────────────────────────────────────────────────
 * One wrapper makes the existing software executor a gfx_backend_t. Nothing
 * above this line changes: every pixel rule still lives in draw_op and the
 * c_* verbs. A GPU backend supplies its own draw_op and delegates every op
 * it has not been admitted to through gfx_backend_reference_draw_op. */
static int software_draw_op(gfx_backend_exec_t *state, uint8_t opcode,
                            const uint8_t *payload, size_t payload_size,
                            const char **why) {
  return draw_op((exec_state *)state, opcode, payload, payload_size, why);
}

static const gfx_backend_t g_backend_sw = {
  "software-c", GFX_BACKEND_REFERENCE, software_draw_op
};

const gfx_backend_t *gfx_backend_software(void) { return &g_backend_sw; }

int gfx_backend_reference_draw_op(gfx_backend_exec_t *state, uint8_t opcode,
                                  const uint8_t *payload, size_t payload_size,
                                  const char **why) {
  return software_draw_op(state, opcode, payload, payload_size, why);
}

gfx_exec_result gfx_exec_frame_backend(lk_ccanvas *canvas, gfx_res_store *res,
                                       const uint8_t *frame, size_t len,
                                       const gfx_backend_t *backend) {
  gfx_exec_result result;
  exec_state state;
  size_t offset;
  size_t frame_end = 0U;
  int saw_end = 0;
  uint8_t opcode;
  uint8_t flags;
  int flagged;
  const gfx_op_layout *layout;
  const retired_op *retired;
  size_t prefix;
  size_t payload_size;

  result.status = GFX_EXEC_OK;
  result.opcode = 0U;
  result.offset = 0U;
  result.ops_seen = 0;
  result.ops_drawn = 0;
  result.ops_skipped = 0;
  result.clip_unwound = 0;
  result.state_unwound = 0;
  result.state_refused = 0;
  result.state_underflow = 0;
  result.first_skipped_opcode = 0U;
  result.first_skipped_reason = NULL;
  result.stats.dirty_lines = 0;
  result.stats.panel_bytes = 0;
  result.stats.gfx_ops = 0;
  result.stats.touched_pixels = 0;

  /* No backend is not a degraded mode with an implied fallback: it is a
   * caller error and must be named, or a GPU caller could ship a frame that
   * silently drew with a different implementation. */
  if (backend == NULL || backend->draw_op == NULL) {
    result.status = GFX_EXEC_BAD_BACKEND;
    result.offset = 0U;
    return result;
  }

  if (frame == NULL || len < (size_t)GFX_WIRE_HEADER_BYTES + 3U) {
    result.status = GFX_EXEC_TOO_SHORT;
    result.offset = len;
    return result;
  }
  if (frame[GFX_WIRE_HDR_VERSION] != (uint8_t)GFX_WIRE_VERSION) {
    result.status = GFX_EXEC_BAD_VERSION;
    result.opcode = frame[GFX_WIRE_HDR_VERSION];
    return result;
  }
  flags = frame[GFX_WIRE_HDR_FLAGS];
  if ((flags & (uint8_t)~GFX_KDP_EXT_FLAG) != 0U ||
      frame[GFX_WIRE_HDR_RESERVED] != 0U) {
    result.status = GFX_EXEC_BAD_FLAGS;
    result.offset = (size_t)GFX_WIRE_HDR_FLAGS;
    return result;
  }
  flagged = (flags & (uint8_t)GFX_KDP_EXT_FLAG) != 0U;
  /* Chunk fields are declared in the header and reassembled by nothing. A frame
   * that claims to be one part of several is refused by name before a byte is
   * walked, because drawing a fragment is the failure this prevents. */
  if (frame[GFX_WIRE_HDR_CHUNK_COUNT] != 1U ||
      frame[GFX_WIRE_HDR_CHUNK_INDEX] != 0U) {
    result.status = GFX_EXEC_CHUNKED_UNSUPPORTED;
    result.offset = (size_t)GFX_WIRE_HDR_CHUNK_INDEX;
    return result;
  }

  /* ---- Pass 1: layout only. No pixel is touched here. ---- */
  offset = (size_t)GFX_WIRE_HEADER_BYTES;
  while (offset < len) {
    opcode = frame[offset];
    if (opcode == (uint8_t)GFX_OP_END_FRAME) {
      /* END_FRAME is the last op, and it is always opcode + u16 CRC: a frame
       * with bytes after it is either two frames concatenated or corruption,
       * and both are malformed rather than "carry on". */
      if (len - offset != 3U) {
        result.status = GFX_EXEC_MALFORMED;
        result.opcode = opcode;
        result.offset = offset;
        return result;
      }
      frame_end = offset;
      saw_end = 1;
      break;
    }
    /* A reserved id is a WHOLE-FRAME refusal, before any walk reads a length
     * byte: no pixel is drawn, no op is handed on and no extension skip is
     * attempted, whichever dialect the header declares. */
    retired = find_retired(opcode);
    if (retired != NULL) {
      result.status = GFX_EXEC_RETIRED_OPCODE;
      result.opcode = opcode;
      result.offset = offset;
      return result;
    }
    layout = gfx_op_layout_find(opcode);
    if (gfx_wire_prefix(frame, len, offset, layout, flagged, &prefix, NULL,
                        &payload_size, NULL) != OPS_PREFIX_OK) {
      /* A reserved id is a whole-frame refusal; every other classification
       * is a malformed frame, before a pixel is touched. */
      result.status = (find_retired(opcode) != NULL)
                          ? GFX_EXEC_RETIRED_OPCODE
                          : GFX_EXEC_MALFORMED;
      result.opcode = opcode;
      result.offset = offset;
      return result;
    }
    offset += prefix + payload_size;
  }
  if (!saw_end) {
    result.status = GFX_EXEC_MALFORMED;
    result.offset = len;
    return result;
  }

  /* ---- CRC, before anything is drawn ---- */
  if (gfxi_get_u16(frame + frame_end + 1U) !=
      gfx_crc16(frame + GFX_CRC_OFFSET(flags),
                frame_end - GFX_CRC_OFFSET(flags))) {
    result.status = GFX_EXEC_BAD_CRC;
    result.opcode = (uint8_t)GFX_OP_END_FRAME;
    result.offset = frame_end;
    return result;
  }

  /* ---- Pass 2: draw. Sizes were proved above, so nothing here can fail
   * except an op this build does not draw — which is counted, not fatal. ---- */
  state.canvas = canvas;
  /* The store is the caller's and outlives the frame: resources stream behind
   * live frames (docs/KDP.md §4), so the LOD committed in frame N is what frame
   * N+5's `blit` draws. NULL is a host that streams nothing. */
  state.res = res;
  {
    size_t i;
    for (i = 0U; i < 3U; ++i) {
      state.palette[i].r = 0U;
      state.palette[i].g = 0U;
      state.palette[i].b = 0U;
      state.palette[i].a = 255U;
    }
  }
  state.base_clip_depth = (canvas != NULL) ? canvas->clip_depth : 0;
  state.pushed = 0;
  state.base_state_depth = (canvas != NULL) ? canvas->state_depth : 0;
  state.state_refused = 0;
  state.state_underflow = 0;

  offset = (size_t)GFX_WIRE_HEADER_BYTES;
  while (offset < frame_end) {
    const char *why = NULL;
    const uint8_t *payload = NULL;
    int unknown_ext = 0;
    int drawn = 0;

    opcode = frame[offset];
    layout = gfx_op_layout_find(opcode);
    if (gfx_wire_prefix(frame, frame_end, offset, layout, flagged, &prefix,
                        &payload, &payload_size, &unknown_ext) != OPS_PREFIX_OK) {
      /* Pass 1 proved this cannot happen for the same bytes. It is kept so a
       * future edit to either pass degrades into a refusal instead of an
       * `offset += prefix + SIZE_MAX` wrap and an unbounded walk of untrusted
       * memory. */
      result.status = GFX_EXEC_MALFORMED;
      result.opcode = opcode;
      result.offset = offset;
      return result;
    }
    result.ops_seen++;

    if (unknown_ext != 0) {
      drawn = 0;
      why = "GFX_UNKNOWN_EXTENSION_SKIPPED";
    } else if (gfx_op_supported(opcode)) {
      drawn = backend->draw_op(&state, opcode, payload, payload_size, &why);
    } else {
      why = gfx_op_unsupported_reason(opcode);
    }

    if (drawn != 0) {
      result.ops_drawn++;
    } else {
      if (result.ops_skipped == 0) {
        result.first_skipped_opcode = opcode;
        result.first_skipped_reason = why;
      }
      result.ops_skipped++;
    }
    offset += prefix + payload_size;
  }

  /* Clip is frame-scoped, and this is the epilogue that makes it true. A frame
   * that pushes a clip and never resets it would otherwise leave the canvas
   * clipped forever: `state` is per-call, so the next frame would start at
   * depth 1, its own `clip_reset` would unwind only to 1, and after enough
   * frames `clip_depth` passes GFX_CLIP_MAX and draws keep the deepest stored
   * rect — a CRC-valid frame could blank the display until c_init. Restoring
   * to the depth the frame started at also makes the documented promise exact:
   * a frame is a pure function of its ops, and it leaves the clip stack as it
   * found it. */
  if (canvas != NULL) {
    /* State scopes are frame-scoped for the same reason, and reported the same
     * way. A frame that pushes and never pops would otherwise leave the canvas
     * one scope deeper than it found it: the next frame would start at depth
     * 1, and after GFX_STATE_MAX such frames every push would be refused — a
     * CRC-valid frame could stop being able to change the pen. Unwinding here
     * restores the pen/blend/clip the frame started with and makes
     * `state_unwound` the honest count of what it left open. Note what this
     * does NOT do: a pen or blend set with no scope open at all is not rewound
     * (it persists like c_blend_mode always has — gyrfalcon_color.h
     * "Compositing mode"); the counter describes scopes, not state writes. */
    while (canvas->state_depth > state.base_state_depth) {
      c_state_pop(canvas);
      result.state_unwound++;
    }
    while (canvas->clip_depth > state.base_clip_depth) {
      c_clip_pop(canvas);
      result.clip_unwound++;
    }
    result.stats = c_stats_get(canvas);
  }
  result.state_refused = state.state_refused;
  result.state_underflow = state.state_underflow;
  return result;
}

gfx_exec_result gfx_exec_frame_res(lk_ccanvas *canvas, gfx_res_store *res,
                                  const uint8_t *frame, size_t len) {
  return gfx_exec_frame_backend(canvas, res, frame, len, gfx_backend_software());
}

gfx_exec_result gfx_exec_frame(lk_ccanvas *canvas, const uint8_t *frame,
                               size_t len) {
  /* No store: every resource op refuses by name, `blit` draws nothing and
   * `text` uses the built-in face. That is the behaviour every existing caller
   * had before the store existed, so this entry point is unchanged in
   * everything a caller can observe — the reason strings are the only
   * difference, and they now say what is actually missing. */
  return gfx_exec_frame_res(canvas, NULL, frame, len);
}
