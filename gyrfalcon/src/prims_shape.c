/* prims_shape.c — the ONE native p5 shape composite (wire v6).
 *
 * Fill and stroke coverage are formed in one bounded per-row walk. Each cell
 * gets one code: 0 absent, 1 fill ink, 2 stroke ink. Where the stroke band
 * reaches a filled cell the code is 2, never both: that is the generalised
 * c_rect_outline four-bar ownership and the text band's clear-before-blit
 * pattern, reduced to one byte per cell. `shape_composite` then runs ONE
 * c_op_begin and ONE c_plot per accepted cell, selecting the style's paint at
 * that point. No dual pass, no accumulated coverage and no second c_op_begin
 * for the stroke.
 *
 * Geometry is the existing verb's lattice, never a second rule: rect radius
 * uses c_round_rect's disc predicate, ellipse uses c_ellipse's scaled one and
 * triangle/polygon/curve use prims_tri.c's top-left rule with non-zero
 * winding. The paint-only verbs stay untouched as the reference fill.
 */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

#define SHAPE_ROW_MAX C_RECT_MAX_SIDE
/* The stroke band is a bounded Chebyshev dilation-to-outside (a `weight`-pixel inward band) of the filled set. A weight
 * above this is a named refusal in the executor; it never truncates to fit. */
#define SHAPE_STROKE_MAX ((int)GFX_DOMAIN_STYLE_STROKE_WEIGHT_MAX)

typedef int (*shape_inside)(const void *ctx, int x, int y);

typedef struct {
  int x, y, w, h, r;
} rect_ctx;

typedef struct {
  int cx, cy, rx, ry;
} ellipse_ctx;

typedef struct {
  const int16_t *xy;
  int count;
} poly_ctx;

static int64_t shape_floor_div(int64_t n, int64_t d) {
  int64_t q = n / d;
  int64_t rem = n % d;
  if (rem != 0 && ((rem > 0) != (d > 0))) {
    q--;
  }
  return q;
}

static int rect_inside(const void *opaque, int x, int y) {
  const rect_ctx *s = (const rect_ctx *)opaque;
  int64_t dx, dy, rr;
  if (x < s->x || x >= s->x + s->w || y < s->y || y >= s->y + s->h) {
    return 0;
  }
  if (s->r <= 0) {
    return 1;
  }
  rr = (int64_t)s->r * (int64_t)s->r;
  /* The same four corner arcs c_round_rect uses; a plain corner needs no
   * predicate. The radius is clamped by the caller. */
  if (x < s->x + s->r && y < s->y + s->r) {
    dx = (int64_t)x - (s->x + s->r);
    dy = (int64_t)y - (s->y + s->r);
  } else if (x >= s->x + s->w - s->r && y < s->y + s->r) {
    dx = (int64_t)x - (s->x + s->w - s->r - 1);
    dy = (int64_t)y - (s->y + s->r);
  } else if (x < s->x + s->r && y >= s->y + s->h - s->r) {
    dx = (int64_t)x - (s->x + s->r);
    dy = (int64_t)y - (s->y + s->h - s->r - 1);
  } else if (x >= s->x + s->w - s->r && y >= s->y + s->h - s->r) {
    dx = (int64_t)x - (s->x + s->w - s->r - 1);
    dy = (int64_t)y - (s->y + s->h - s->r - 1);
  } else {
    return 1;
  }
  return dx * dx + dy * dy <= rr;
}

/* The absorbed circle's r=0 lattice unit: one centre pixel, not nothing. */
static int single_inside(const void *opaque, int x, int y) {
  const ellipse_ctx *s = (const ellipse_ctx *)opaque;
  return x == s->cx && y == s->cy;
}

static int ellipse_inside(const void *opaque, int x, int y) {
  const ellipse_ctx *s = (const ellipse_ctx *)opaque;
  int64_t dx = (int64_t)x - s->cx;
  int64_t dy = (int64_t)y - s->cy;
  int64_t rx = s->rx;
  int64_t ry = s->ry;
  if (rx <= 0 || ry <= 0) {
    return 0;
  }
  return dx * dx * ry * ry + dy * dy * rx * rx <= rx * rx * ry * ry;
}

/* prims_poly.c's scanline rule restated as a point test: a down crossing at
 * position p is active for x >= p with sign -1, an up crossing for x >= p with
 * sign +1. Non-zero winding after all crossings at or before x is inside. */
static int poly_inside(const void *opaque, int x, int y) {
  const poly_ctx *s = (const poly_ctx *)opaque;
  int wind = 0;
  int i;
  for (i = 0; i < s->count; ++i) {
    int j = (i + 1 == s->count) ? 0 : i + 1;
    int64_t ax = s->xy[2 * i];
    int64_t ay = s->xy[2 * i + 1];
    int64_t dx = (int64_t)s->xy[2 * j] - ax;
    int64_t dy = (int64_t)s->xy[2 * j + 1] - ay;
    int64_t pos;
    if (dy == 0) {
      continue;
    }
    if (dy > 0) {
      if (y < ay || y >= ay + dy) {
        continue;
      }
    } else if (y < ay + dy || y >= ay) {
      continue;
    }
    pos = ax + shape_floor_div(dx * ((int64_t)y - ay), dy) + 1;
    if ((int64_t)x >= pos) {
      wind += (dy < 0) ? 1 : -1;
    }
  }
  return wind != 0;
}

/* One cell's coverage code. The stroke test is the bounded neighbourhood of
 * the filled set; BEVEL drops a corner cell when both its axis neighbours are
 * already outside, MITER/ROUND keep it. Stroke wins the overlap by assignment
 * here, so no later pass can add a second composite to the same pixel. */
static uint8_t shape_cell(shape_inside inside, const void *ctx, int x, int y,
                          int fill_on, int stroke_on, int weight, int join) {
  int dx, dy, r;
  if (!inside(ctx, x, y)) {
    return 0U;
  }
  if (!stroke_on || weight <= 0 || weight > SHAPE_STROKE_MAX) {
    return fill_on ? 1U : 0U;
  }
  r = weight;
  for (dy = -r; dy <= r; ++dy) {
    for (dx = -r; dx <= r; ++dx) {
      if (inside(ctx, x + dx, y + dy)) {
        continue;
      }
      if (join == LK_JOIN_BEVEL && dx != 0 && dy != 0 &&
          !inside(ctx, x + dx, y) && !inside(ctx, x, y + dy)) {
        continue;
      }
      return 2U;
    }
  }
  return fill_on ? 1U : 0U;
}

/* One row of composites. The caller owns the single c_op_begin for the op;
 * this helper deliberately does not call it, so a multi-row shape cannot
 * inflate the cost record by one op per row. */
static void shape_row(lk_ccanvas *c, int x, int y, int w,
                      const uint8_t *cov, lk_shape_style st) {
  int xx;
  for (xx = 0; xx < w; ++xx) {
    uint8_t k = cov[(size_t)xx];
    lk_rgba ink;
    if (k == 0U) {
      continue;
    }
    ink = (k == 2U) ? c_paint_at(st.stroke, x + xx, y)
                    : c_paint_at(st.fill, x + xx, y);
    c_plot(c, x + xx, y, ink);
  }
}

/* One bounded row pass over the geometry's bbox, clipped to the canvas in the
 * same 64-bit intersection every primitive uses. The row buffer is one row,
 * never a whole canvas and never an allocation. */
static void shape_walk(lk_ccanvas *c, int64_t x0, int64_t y0, int64_t x1,
                       int64_t y1, shape_inside inside, const void *ctx,
                       lk_shape_style st) {
  uint8_t cov[SHAPE_ROW_MAX];
  int64_t xa, xb, ya, yb;
  int64_t yy, xx;
  int fill_on = st.fill_on && st.fill.kind != LK_CTEXEL;
  int stroke_on = st.stroke_on && st.stroke.kind != LK_CTEXEL &&
                  st.weight > 0 && st.weight <= SHAPE_STROKE_MAX;

  if (c == 0 || x1 <= x0 || y1 <= y0 || (!fill_on && !stroke_on)) {
    return;
  }
  xa = x0 < 0 ? 0 : x0;
  ya = y0 < 0 ? 0 : y0;
  xb = x1 > (int64_t)c->w ? (int64_t)c->w : x1;
  yb = y1 > (int64_t)c->h ? (int64_t)c->h : y1;
  if (xa >= xb || ya >= yb || xb - xa > SHAPE_ROW_MAX) {
    return;
  }
  c_op_begin(c);
  for (yy = ya; yy < yb; ++yy) {
    for (xx = xa; xx < xb; ++xx) {
      cov[(size_t)(xx - xa)] = shape_cell(inside, ctx, (int)xx, (int)yy,
                                          fill_on, stroke_on,
                                          st.weight, st.join);
    }
    shape_row(c, (int)xa, (int)yy, (int)(xb - xa), cov, st);
  }
}

/* Native thick line. ONE bounded walk over the segment's expanded box, one
 * distance-to-segment coverage cell from prims_line.c, one c_op_begin and one
 * c_plot per accepted pixel. The cap comes from the one style record; a join
 * has no meaning for a single segment. No parallel Bresenham run, no
 * band-then-face composite, no cap-specific second loop. Endpoints outside
 * the canvas are clipped by the ordinary c_plot gate, never refused here:
 * oversized geometry is a drawing-author responsibility (ops.json `line`). */
void c_shape_line(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                  lk_shape_style st) {
  int64_t xa, xb, ya, yb, xx, yy;
  if (c == 0 || !st.stroke_on || st.stroke.kind == LK_CTEXEL ||
      st.weight < 1 || st.weight > SHAPE_STROKE_MAX) {
    return;
  }
  xa = (x0 < x1 ? x0 : x1) - (int64_t)st.weight - 1;
  xb = (x0 > x1 ? x0 : x1) + (int64_t)st.weight + 1;
  ya = (y0 < y1 ? y0 : y1) - (int64_t)st.weight - 1;
  yb = (y0 > y1 ? y0 : y1) + (int64_t)st.weight + 1;
  if (xa < 0) xa = 0;
  if (ya < 0) ya = 0;
  if (xb > (int64_t)c->w) xb = (int64_t)c->w;
  if (yb > (int64_t)c->h) yb = (int64_t)c->h;
  if (xa >= xb || ya >= yb) {
    return;
  }
  c_op_begin(c);
  for (yy = ya; yy < yb; ++yy) {
    for (xx = xa; xx < xb; ++xx) {
      uint8_t cov = gfx_segment_coverage((int)xx, (int)yy, x0, y0, x1, y1,
                                         st.weight, st.cap);
      if (cov != 0U) {
        c_plot(c, (int)xx, (int)yy, c_paint_at(st.stroke, (int)xx, (int)yy));
      }
    }
  }
}

void c_shape_rect(lk_ccanvas *c, int x, int y, int w, int h, int radius,
                  lk_shape_style st) {
  rect_ctx ctx;
  int side;
  if (w <= 0 || h <= 0 || w > C_RECT_MAX_SIDE || h > C_RECT_MAX_SIDE) {
    return;
  }
  side = (w < h) ? w : h;
  ctx.x = x;
  ctx.y = y;
  ctx.w = w;
  ctx.h = h;
  ctx.r = radius;
  if (ctx.r > side / 2) {
    ctx.r = side / 2;
  }
  if (ctx.r < 0) {
    ctx.r = 0;
  }
  shape_walk(c, x, y, (int64_t)x + w, (int64_t)y + h, rect_inside, &ctx, st);
}

void c_shape_ellipse(lk_ccanvas *c, int cx, int cy, int rx, int ry,
                     lk_shape_style st) {
  ellipse_ctx ctx;
  if (rx == 0 && ry == 0) {
    ctx.cx = cx;
    ctx.cy = cy;
    ctx.rx = 0;
    ctx.ry = 0;
    shape_walk(c, cx, cy, (int64_t)cx + 1, (int64_t)cy + 1,
               single_inside, &ctx, st);
    return;
  }
  if (rx <= 0 || ry <= 0) {
    return;
  }
  ctx.cx = cx;
  ctx.cy = cy;
  ctx.rx = rx;
  ctx.ry = ry;
  shape_walk(c, (int64_t)cx - rx, (int64_t)cy - ry,
             (int64_t)cx + rx + 1, (int64_t)cy + ry + 1, ellipse_inside,
             &ctx, st);
}

void c_shape_triangle(lk_ccanvas *c, int x0, int y0, int x1, int y1,
                      int x2, int y2, lk_shape_style st) {
  int16_t xy[6];
  xy[0] = (int16_t)x0; xy[1] = (int16_t)y0;
  xy[2] = (int16_t)x1; xy[3] = (int16_t)y1;
  xy[4] = (int16_t)x2; xy[5] = (int16_t)y2;
  c_shape_polygon(c, xy, 3, st);
}

void c_shape_polygon(lk_ccanvas *c, const int16_t *xy, int count,
                     lk_shape_style st) {
  poly_ctx ctx;
  int64_t xmin, xmax, ymin, ymax;
  int i;
  if (xy == 0 || count < 3 || count > C_POLY_MAX_VERTICES) {
    return;
  }
  xmin = xmax = xy[0];
  ymin = ymax = xy[1];
  for (i = 1; i < count; ++i) {
    int64_t x = xy[2 * i];
    int64_t y = xy[2 * i + 1];
    if (x < xmin) xmin = x;
    if (x > xmax) xmax = x;
    if (y < ymin) ymin = y;
    if (y > ymax) ymax = y;
  }
  if (xmax - xmin >= C_RECT_MAX_SIDE || ymax - ymin >= C_RECT_MAX_SIDE) {
    return;
  }
  ctx.xy = xy;
  ctx.count = count;
  shape_walk(c, xmin, ymin, xmax + 1, ymax + 1, poly_inside, &ctx, st);
}

c_curve_result c_shape_curve(lk_ccanvas *c, int kind, const int16_t *pts,
                             int count, int tol, int closed,
                             lk_shape_style st) {
  int16_t xy[2 * C_CURVE_MAX_VERTICES];
  c_curve_result result = c_curve_tessellate(kind, pts, count, tol, closed,
                                             xy, C_CURVE_MAX_VERTICES);
  if (result.vertices < 3) {
    return result;
  }
  c_shape_polygon(c, xy, result.vertices, st);
  return result;
}

void c_shape_point(lk_ccanvas *c, int x, int y, lk_shape_style st) {
  lk_rgba ink;
  ellipse_ctx ctx;
  if (c == 0) {
    return;
  }
  if (st.weight == 1) {
    /* c_point itself calls c_op_begin: exactly one op, one composite. */
    ink = c_paint_at(st.stroke, x, y);
    c_point(c, x, y, ink);
    return;
  }
  ctx.cx = x;
  ctx.cy = y;
  ctx.rx = st.weight;
  ctx.ry = st.weight;
  {
    lk_shape_style band;
    /* Copy fields, never the aggregate: on the native SysV ABI an 88-byte
     * struct assignment lowers to memcpy@GLIBC_*, which is an external
     * dependency and fails library-purity. Only the band geometry changes;
     * both paints and cap/join must survive byte-for-byte. The wasm helper
     * set in support.c stays the only mem* definition in the archive. */
    band.fill = st.fill;
    band.stroke = st.stroke;
    band.cap = st.cap;
    band.join = st.join;
    band.weight = 1; /* the ellipse's one-pixel inward stroke band */
    band.fill_on = 0; /* a point is stroke-only at every weight */
    band.stroke_on = 1;
    shape_walk(c, (int64_t)x - st.weight, (int64_t)y - st.weight,
               (int64_t)x + st.weight + 1, (int64_t)y + st.weight + 1,
               ellipse_inside, &ctx, band);
  }
}
