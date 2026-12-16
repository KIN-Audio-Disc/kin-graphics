/* clip.c — the clip stack: intersect-on-push, drop-one-on-pop. A stored rect
 * is the intersection of `r`, the canvas box and the innermost rect. */
#include "gyrfalcon_color.h"

/* Clip stack: the pushed rect is the intersection of `r`, the canvas box and
 * the innermost rect (or the canvas box alone at depth 0).
 *
 * CAPACITY RULE (v7 audit): the old body overwrote clip[LK_COLOR_CLIP_MAX - 1]
 * while letting `clip_depth` exceed the array, so the clip test indexed past
 * the stored rects. A push at capacity is now REFUSED (returns 0, no depth
 * change) and the executor names it; a successful push always stores at a
 * valid index. */
int c_clip_push(lk_ccanvas *c, lk_rect r) {
  int64_t bx = 0, by = 0, bw, bh;
  int64_t x0, y0, x1, y1;
  lk_rect out;
  if (c == 0)
    return 1;
  if (c->clip_depth >= LK_COLOR_CLIP_MAX) {
    /* Named capacity refusal: never index clip[clip_depth], never ratchet
     * the depth past the array. The executor counts and names the refusal. */
    return 0;
  }
  bw = c->w;
  bh = c->h;
  if (c->clip_depth > 0) {
    const lk_rect *t = &c->clip[c->clip_depth - 1];
    bx = t->x;
    by = t->y;
    bw = t->w;
    bh = t->h;
  }
  /* Intersect in 64 bits: `r.x + r.w` is signed-overflow UB for a pushed rect
   * near INT_MAX/INT_MIN (and `long` is 32-bit on the ILP32 target, so it is
   * no widening). The result is bounded by the previous level / the canvas
   * box, which is already inside `int`, so the stored rect is exact and the
   * shipped intersection (including "empty collapses to zero width") is
   * unchanged for every representable rect. */
  x0 = (int64_t)r.x > bx ? (int64_t)r.x : bx;
  y0 = (int64_t)r.y > by ? (int64_t)r.y : by;
  x1 = (int64_t)r.x + (int64_t)r.w < bx + bw ? (int64_t)r.x + (int64_t)r.w
                                             : bx + bw;
  y1 = (int64_t)r.y + (int64_t)r.h < by + bh ? (int64_t)r.y + (int64_t)r.h
                                             : by + bh;
  if (x1 < x0)
    x1 = x0;
  if (y1 < y0)
    y1 = y0;
  out.x = (int)x0;
  out.y = (int)y0;
  out.w = (int)(x1 - x0);
  out.h = (int)(y1 - y0);
  if (c->clip_depth < LK_COLOR_CLIP_MAX) {
    c->clip[c->clip_depth] = out;
  }
  /* Depth counts every balanced push, even past capacity (see the note
   * above): pushing past the stack size keeps the deepest stored rect and
   * is restored exactly by the matching pop. */
  c->clip_depth++;
  return 1;
}

void c_clip_pop(lk_ccanvas *c) {
  if (c == 0)
    return;
  if (c->clip_depth > 0)
    c->clip_depth--;
}
