/* pstate.c — canvas state: the pen and the bounded push/pop scope stack.
 *
 * The canvas half of the wire's pen and scope state (ops/ops.json: push, pop,
 * fill, no_fill, stroke, no_stroke, pen_alpha, pen_rgb888, and the draws that
 * CONSUME the pen, ring/arc). Mirrors clip.c deliberately: the canvas owns the
 * storage and the verbs, the executor owns the counting and the frame base,
 * and neither invents a second mechanism beside the other.
 *
 *   clip.c            pstate.c
 *   ----------------- --------------------
 *   c_clip_push       c_state_push    (save)
 *   c_clip_pop        c_state_pop     (restore)
 *   LK_COLOR_CLIP_MAX LK_COLOR_STATE_MAX   (8, both == the shared GFX_*_MAX)
 *   clip_depth        state_depth
 *   clip_unwound      state_unwound   (counted in src/ops_exec.c)
 *
 * One deliberate difference, argued at c_state_push/c_state_pop in
 * gyrfalcon_color.h: an over-deep CLIP push is accepted and stores nothing
 * (a deeper clip can only ever be looser), while an over-deep STATE push is
 * REFUSED — a scope is a pair, so an accepted ninth push is indistinguishable
 * from the eighth on the single pop that follows it.
 *
 * Not a draw: nothing here writes a pixel or touches `gfx_ops`, exactly like
 * c_clip_push/c_clip_pop/c_blend_mode. Integer-only, allocation-free,
 * freestanding (no float, no heap, no clock — kin-engines/AGENTS.md §2).
 */
#include "gyrfalcon_ops.h" /* gfx_rgb565_to_rgba/from_rgba: the ONE wire-colour
                            * conversion, used by the legacy 565 setters below
                            * and by the 565 view of the stored channels. */

/* The state stack saves the clip rect, so it can never nest deeper than the
 * clip stack it has to restore. Same shape as ccanvas.c's clip assertion. */
_Static_assert(LK_COLOR_STATE_MAX == GFX_STATE_MAX,
               "state-scope capacity must match GFX_STATE_MAX");
_Static_assert(LK_COLOR_STATE_MAX >= 1, "a zero-capacity state stack is not a stack");

/* ---- The pen -----------------------------------------------------------
 *
 * THE PEN STORES 8-BIT CHANNELS (lk_pen), so the ink a pen-consuming draw
 * paints is the colour a producer set, bit for bit. There are two ways in and
 * they are deliberately NOT two authorities:
 *
 *   `fill` / `stroke` (u16 RGB565, the frozen legacy payloads) are widened to
 *   channels ONCE, here, by the same gfx_rgb565_to_rgba the paint path called
 *   before the pen stored channels — so a legacy frame is byte-identical, and
 *   565 -> channels -> 565 is an exact identity (gfx_rgb565_to_rgba's widening
 *   reproduces its own high bits for all 65,536 words), which is why
 *   c_pen_fill_colour still answers the word it was handed.
 *
 *   `pen_rgb888` (opcode 83) writes the channels DIRECTLY, so an 8-bit palette
 *   token cannot be quantised on the way to the panel. That path exists
 *   because 565 is lossy relative to its source: leafOS's SELECTION token
 *   (80,140,255) became (82,142,255) through it, and on an RGB222 panel with
 *   error diffusion that moved 5,322 work-buffer bytes and 84 panel bytes.
 *
 * A colour is kept when its half of the pen is switched off, so a producer can
 * set the ink once and toggle the pen (ops.json `no_fill`: "The fill colour
 * itself is kept, so the next fill op may set only what changed"). */

/* ---- The style record (wire v6) ---------------------------------------
 *
 * c_pen_set_style_v6 is the ONLY writer of the whole 18-byte v6 style. It is
 * all-or-nothing: a reserved mask bit, an out-of-range cap/join or a blend
 * the canvas cannot composite leaves the canvas untouched and returns 0, so
 * the executor can name the refusal and no half-applied style reaches a draw.
 * Validation runs on a NULL canvas too: a frame walk with no target still
 * classifies the payload.
 *
 * One blend governs EVERY draw: the record writes c->blend directly, so the
 * v5 per-stroke override is gone from both the wire and the pen. Per-ink alpha
 * lives in the three RGBA triples; there is no shared alpha field to fall out
 * of step with them. The legacy setters below remain for direct C callers and
 * the older gates, but they write these SAME fields - they are not a second
 * authority and the v6 wire never emits their opcodes.
 */
int c_pen_set_style_v6(lk_ccanvas *c, uint8_t mask, uint8_t fill_r,
                       uint8_t fill_g, uint8_t fill_b, uint8_t fill_a,
                       uint8_t stroke_r, uint8_t stroke_g, uint8_t stroke_b,
                       uint8_t stroke_a, uint8_t text_r, uint8_t text_g,
                       uint8_t text_b, uint8_t text_a, uint8_t stroke_weight,
                       uint8_t text_stroke_weight, uint8_t cap, uint8_t join,
                       uint8_t blend) {
  if ((mask & (uint8_t)~LK_STYLE_MASK_KNOWN) != 0U || cap > LK_CAP_MAX ||
      join > LK_JOIN_MAX || !lk_blend_mode_supported((int)blend)) {
    return 0;
  }
  if (c == 0) {
    return 1; /* validation-only walk: legal style, no canvas to write */
  }
  c->pen.mask = mask;
  c->pen.fill_r = fill_r;
  c->pen.fill_g = fill_g;
  c->pen.fill_b = fill_b;
  c->pen.fill_a = fill_a;
  c->pen.stroke_r = stroke_r;
  c->pen.stroke_g = stroke_g;
  c->pen.stroke_b = stroke_b;
  c->pen.stroke_a = stroke_a;
  c->pen.text_r = text_r;
  c->pen.text_g = text_g;
  c->pen.text_b = text_b;
  c->pen.text_a = text_a;
  c->pen.stroke_weight = stroke_weight;
  c->pen.text_stroke_weight = text_stroke_weight;
  c->pen.stroke_cap = cap;
  c->pen.stroke_join = join;
  c->blend = (int)blend;
  return 1;
}

uint8_t c_pen_mask(const lk_ccanvas *c) {
  return (c != 0) ? c->pen.mask : 0U;
}

int c_pen_fill_enabled(const lk_ccanvas *c) {
  return (c != 0 && (c->pen.mask & LK_STYLE_FILL_ON) != 0U) ? 1 : 0;
}

int c_pen_stroke_enabled(const lk_ccanvas *c) {
  return (c != 0 && (c->pen.mask & LK_STYLE_STROKE_ON) != 0U) ? 1 : 0;
}

int c_pen_text_stroke_enabled(const lk_ccanvas *c) {
  return (c != 0 && (c->pen.mask & LK_STYLE_TEXT_STROKE_ON) != 0U) ? 1 : 0;
}

int c_pen_stroke_weight(const lk_ccanvas *c) {
  return (c != 0) ? (int)c->pen.stroke_weight : 0;
}

int c_pen_text_stroke_weight(const lk_ccanvas *c) {
  return (c != 0) ? (int)c->pen.text_stroke_weight : 0;
}

int c_pen_stroke_cap(const lk_ccanvas *c) {
  return (c != 0) ? (int)c->pen.stroke_cap : 0;
}

int c_pen_stroke_join(const lk_ccanvas *c) {
  return (c != 0) ? (int)c->pen.stroke_join : 0;
}

int c_pen_stroke_blend(const lk_ccanvas *c) {
  /* Legacy read side: the one canvas blend IS the stroke blend in v6. */
  return (c != 0) ? c->blend : LK_BLEND_SRC_OVER;
}

/* ---- Legacy direct-C setters ------------------------------------------
 *
 * No v6 wire op reaches these. They are kept because the direct colour API
 * and the older gates call them, and each one writes the SAME lk_pen fields
 * the style record owns - there is no second ink or alpha store.
 */
void c_pen_fill(lk_ccanvas *c, uint16_t colour565) {
  lk_rgba ink;
  if (c == 0)
    return;
  ink = gfx_rgb565_to_rgba(colour565);
  c->pen.fill_r = ink.r;
  c->pen.fill_g = ink.g;
  c->pen.fill_b = ink.b;
  c->pen.fill_a = 255U;
  c->pen.mask = (uint8_t)(c->pen.mask | LK_STYLE_FILL_ON);
}

void c_pen_no_fill(lk_ccanvas *c) {
  if (c == 0)
    return;
  c->pen.mask = (uint8_t)(c->pen.mask & (uint8_t)~LK_STYLE_FILL_ON);
}

void c_pen_stroke(lk_ccanvas *c, uint16_t colour565, int weight) {
  lk_rgba ink;
  if (c == 0)
    return;
  ink = gfx_rgb565_to_rgba(colour565);
  c->pen.stroke_r = ink.r;
  c->pen.stroke_g = ink.g;
  c->pen.stroke_b = ink.b;
  c->pen.stroke_a = 255U;
  if (weight < 0) {
    weight = 0;
  } else if (weight > 255) {
    weight = 255;
  }
  c->pen.stroke_weight = (uint8_t)weight;
  c->pen.mask = (uint8_t)(c->pen.mask | LK_STYLE_STROKE_ON);
}

void c_pen_no_stroke(lk_ccanvas *c) {
  if (c == 0)
    return;
  c->pen.mask = (uint8_t)(c->pen.mask & (uint8_t)~LK_STYLE_STROKE_ON);
}

int lk_stroke_blend_supported(int blend) {
  return blend == 0 || lk_blend_mode_supported(blend);
}

int c_pen_set_style(lk_ccanvas *c, int cap, int join, int blend) {
  if (cap < 0 || cap > LK_CAP_MAX || join < 0 || join > LK_JOIN_MAX ||
      !lk_stroke_blend_supported(blend)) {
    return 0;
  }
  if (c == 0)
    return 1;
  c->pen.stroke_cap = (uint8_t)cap;
  c->pen.stroke_join = (uint8_t)join;
  if (blend != 0) {
    c->blend = blend;
  }
  return 1;
}

int c_pen_set_rgb888(lk_ccanvas *c, int which, int r, int g, int b) {
  if (which != LK_PEN_INK_FILL && which != LK_PEN_INK_STROKE)
    return 0;
  if (c == 0)
    return 1;
  if (r < 0) r = 0; else if (r > 255) r = 255;
  if (g < 0) g = 0; else if (g > 255) g = 255;
  if (b < 0) b = 0; else if (b > 255) b = 255;
  if (which == LK_PEN_INK_FILL) {
    c->pen.fill_r = (uint8_t)r;
    c->pen.fill_g = (uint8_t)g;
    c->pen.fill_b = (uint8_t)b;
  } else {
    c->pen.stroke_r = (uint8_t)r;
    c->pen.stroke_g = (uint8_t)g;
    c->pen.stroke_b = (uint8_t)b;
  }
  return 1;
}

/* The legacy shared-alpha setter maps onto BOTH inks' alpha bytes. There is
 * no separate alpha state any more: a v6 producer sets each ink's alpha in
 * its RGBA field. Kept so direct C callers and the older gate still compile;
 * no wire op emits pen_alpha. */
void c_pen_set_alpha(lk_ccanvas *c, int alpha) {
  if (c == 0)
    return;
  if (alpha < 0) alpha = 0; else if (alpha > 255) alpha = 255;
  c->pen.fill_a = (uint8_t)alpha;
  c->pen.stroke_a = (uint8_t)alpha;
}

int c_pen_alpha(const lk_ccanvas *c) {
  return (c != 0) ? (int)c->pen.fill_a : 0;
}

/* The paint-side reads: exact 8-bit channels AND each ink's own alpha. */
lk_rgba c_pen_fill_rgba(const lk_ccanvas *c) {
  lk_rgba ink;
  ink.r = (c != 0) ? c->pen.fill_r : 0U;
  ink.g = (c != 0) ? c->pen.fill_g : 0U;
  ink.b = (c != 0) ? c->pen.fill_b : 0U;
  ink.a = (c != 0) ? c->pen.fill_a : 255U;
  return ink;
}

lk_rgba c_pen_stroke_rgba(const lk_ccanvas *c) {
  lk_rgba ink;
  ink.r = (c != 0) ? c->pen.stroke_r : 0U;
  ink.g = (c != 0) ? c->pen.stroke_g : 0U;
  ink.b = (c != 0) ? c->pen.stroke_b : 0U;
  ink.a = (c != 0) ? c->pen.stroke_a : 255U;
  return ink;
}

lk_rgba c_pen_text_rgba(const lk_ccanvas *c) {
  lk_rgba ink;
  ink.r = (c != 0) ? c->pen.text_r : 0U;
  ink.g = (c != 0) ? c->pen.text_g : 0U;
  ink.b = (c != 0) ? c->pen.text_b : 0U;
  ink.a = (c != 0) ? c->pen.text_a : 255U;
  return ink;
}

lk_rgba c_pen_text_stroke_rgba(const lk_ccanvas *c) {
  lk_rgba ink;
  ink.r = (c != 0) ? c->pen.text_r : 0U;
  ink.g = (c != 0) ? c->pen.text_g : 0U;
  ink.b = (c != 0) ? c->pen.text_b : 0U;
  ink.a = (c != 0) ? c->pen.text_a : 255U;
  return ink;
}

uint16_t c_pen_fill_colour(const lk_ccanvas *c) {
  return gfx_rgb565_from_rgba(c_pen_fill_rgba(c));
}

uint16_t c_pen_stroke_colour(const lk_ccanvas *c) {
  return gfx_rgb565_from_rgba(c_pen_stroke_rgba(c));
}

/* ---- The state stack --------------------------------------------------- */

int c_pen_set_text_shadow(lk_ccanvas *c, lk_text_shadow s) {
  if (s.reserved != 0U || s.colour > 2U ||
      (s.enable != 0U && s.enable != 1U)) {
    return 0;
  }
  if (c != 0) {
    c->shadow = s;
  }
  return 1;
}

lk_text_shadow c_pen_text_shadow(const lk_ccanvas *c) {
  lk_text_shadow off;
  off.enable = 0U; off.colour = 0U; off.opacity = 0U; off.reserved = 0U;
  off.angle_bam16 = 0U; off.distance_q8 = 0; off.blur_q8 = 0U; off.grow_q8 = 0;
  return (c != 0) ? c->shadow : off;
}

int c_state_push(lk_ccanvas *c) {
  lk_cstate *scope;
  if (c == 0)
    return 0;
  if (c->state_depth >= LK_COLOR_STATE_MAX) {
    /* REFUSED: nothing written, no pixel moved. The caller counts and names
     * it (src/ops_exec.c GFX_OP_PUSH). Truncating onto the innermost scope
     * would make pop restore state that push never saved. */
    return 0;
  }
  scope = &c->state[c->state_depth];
  /* WHOLE STRUCT, not field by field: the snapshot therefore covers every
   * lk_pen field that exists or ever will - fill enable + its 8-bit colour,
   * stroke enable + its 8-bit colour + weight, and the pen's ALPHA (input to
   * pen_alpha, op 80). That is why neither pen_alpha nor pen_rgb888's colour
   * needed a separate lk_cstate field: a second copy of a field is how a
   * snapshot falls out of step with the state it claims to save.
   * tests/test_pen_alpha.c and tests/test_pen_rgb888.c prove the restore by
   * frame hash. */
  scope->pen = c->pen;
  scope->shadow = c->shadow;
  scope->blend = c->blend;
  /* The matrix is state like the pen, so it is saved here. A scope that
   * skipped it would make push/pop silently unable to restore a transform —
   * the omission would be invisible in every frame that does not nest a
   * transform inside a scope, which is most of them. */
  scope->xform = c->xform;
  scope->clip_depth = c->clip_depth;
  if (c->clip_depth > 0) {
    scope->clip_top = c->clip[c->clip_depth - 1];
  } else {
    scope->clip_top.x = 0;
    scope->clip_top.y = 0;
    scope->clip_top.w = 0;
    scope->clip_top.h = 0;
  }
  c->state_depth++;
  return 1;
}

int c_state_pop(lk_ccanvas *c) {
  const lk_cstate *scope;
  if (c == 0)
    return 0;
  if (c->state_depth <= 0)
    return 0;
  c->state_depth--;
  scope = &c->state[c->state_depth];
  /* The whole pen comes back, alpha included - the mirror of the assignment at
   * c_state_push above (gyrfalcon_color.h lk_pen / lk_cstate). */
  c->pen = scope->pen;
  c->shadow = scope->shadow;
  /* The saved mode came from c_blend_mode, so it is already one this build
   * composites: restoring it is a plain assignment, not a second gate that
   * could disagree with lk_blend_mode_supported. */
  c->blend = scope->blend;
  c->xform = scope->xform;
  if (c->clip_depth > scope->clip_depth) {
    /* The usual case: clips pushed inside the scope are unwound one level at a
     * time, so every level the scope did not touch is left exactly as it was. */
    while (c->clip_depth > scope->clip_depth) {
      c_clip_pop(c);
    }
  } else if (c->clip_depth < scope->clip_depth) {
    /* Defence for the DIRECT canvas API: a caller may c_clip_pop below what a
     * scope saved (the wire's clip_reset cannot — src/ops_exec.c floors it at
     * the innermost scope's depth). Re-seat the saved depth and its rect
     * verbatim: c_clip_push would INTERSECT with the current top, which is not
     * the rect push saved. One rect is all a scope stores, so levels further
     * down that a caller unwound and then re-pushed cannot be re-created here;
     * that is why the wire never lets a reset get there. */
    if (scope->clip_depth > 0) {
      c->clip[scope->clip_depth - 1] = scope->clip_top;
    }
    c->clip_depth = scope->clip_depth;
  }
  return 1;
}
