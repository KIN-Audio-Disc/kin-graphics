/* prims_curve.c — cubic curve tessellation (op `curve`, wire opcode 79).
 *
 * A TESSELLATOR, NOT A RASTERISER. This file produces a vertex list and hands
 * it to c_polygon, which already owns the coverage rule, the non-zero winding,
 * the clipping and the paint dispatch (src/prims_poly.c). A curve that filled
 * its own pixels would be a second fill path and a second set of pixels to
 * disagree with the panel about, so the whole of this file is geometry:
 * control points in, sub-chord vertices out.
 *
 * DETERMINISM IS THE REQUIREMENT, and the integer domain is how it is met.
 * The same (kind, points, count, tol, closed) must produce the SAME vertex
 * sequence on every run and every machine, so:
 *
 *   - no floating point, no libm, no square root and no division that rounds
 *     anywhere in the geometry: the flatness predicate compares products, and
 *     a Catmull-Rom tangent, a B-spline basis and a de Casteljau half are all
 *     EXACT in the domain below;
 *   - the only rounding is the final vertex to the pixel lattice, and it is
 *     round-half-away-from-zero — stated once, in curve_px, and never a
 *     platform `round()` (which is libm and may differ);
 *   - no state, no allocation, no clock, no RNG: the vertex list is a pure
 *     function of the arguments, so a frame is still a pure function of its
 *     ops (gyrfalcon/README.md, kin-engines/AGENTS.md section 2).
 *
 * THE DOMAIN. Coordinates are carried in Q6 (units of 1/6 px) because every
 * kind's cubic control points are exactly representable there:
 *
 *     bezier       P               -> 6P
 *     catmull-rom  P + (a - b)/6   -> 6P + (a - b)        (and the mirror)
 *     bspline      (a + 4b + c)/6  -> a + 4b + c          (and the other three)
 *
 * So the /6 in the site's lab registry formulas (the semantics mirrored here;
 * see gyrfalcon_color.h's curve block) is an exact integer, and a
 * Catmull-Rom anchor is an exact vertex rather than an approximation of one.
 *
 * The Q6 domain is then E scaled by 2^C_CURVE_MAX_DEPTH, so a de Casteljau
 * half is exact at every level: a coordinate at depth d is a multiple of
 * 2^(D-d) (depth 0 starts at a multiple of 2^D and halving a multiple of
 * 2^(D-d) gives a multiple of 2^(D-d-1)), therefore (a + b) is even and
 * (a + b) / 2 loses nothing. That in turn makes the shift back to Q6 for the
 * flatness test a division with no remainder, so the predicate sees the exact
 * curve rather than a rounded copy of it. Nothing accumulates: 8 levels of
 * subdivision introduce zero error, and only the last rounding to a pixel is
 * approximate.
 *
 * THE FLATNESS PREDICATE is stated and justified in gyrfalcon_color.h: the
 * metric is the distance from each inner control point to the CHORD SEGMENT
 * (not the chord's line), the curve lies in the control hull, distance to a
 * convex set is convex, so the curve is never further from the emitted edge
 * than the largest control-point distance. Integer-computable: the point-to-
 * segment test is dot/cross comparisons against |u|^2, never a square root.
 *
 * BOUNDS, AND THE BOUND IS A THEOREM RATHER THAN AN ASPIRATION. Every refusal
 * is returned with a reason string; the executor counts and names it. The
 * output cap is the polygon's vertex ceiling (the wire count's whole u8 domain),
 * and a curve that would exceed it is refused WHOLE — never truncated to the
 * first n vertices, because a truncated curve is a shape the caller never
 * described. The depth ceiling (8 halves) REFUSES the same way: a sub-curve
 * that is still outside the tolerance at the ceiling would be drawn coarser
 * than `tol`, so it is refused rather than emitted. That is what makes the
 * stated bound unconditional — every vertex list this file returns satisfies
 * it — while a tolerance the lattice cannot meet still terminates.
 * C_CURVE_MAX_COORD keeps every product inside 64 bits (the header states the
 * headroom).
 *
 * Integer only: no floating point, no heap, no RNG, no clock.
 */
#include "gyrfalcon_color.h"

/* Q6, then scaled by 2^C_CURVE_MAX_DEPTH: the exact-domain constant. 6 * 256 =
 * 1536, so one pixel is 1536 units and a level-8 half is 0.5 unit. */
#define CURVE_Q6 6
/* One pixel in CURVE_SCALE units, and the exact/unscaled step: a multiplication
 * rather than a shift because a coordinate may be negative and a left shift of
 * a negative value is undefined in C. */
#define CURVE_STEP ((int32_t)1 << C_CURVE_MAX_DEPTH)
#define CURVE_SCALE (CURVE_Q6 * CURVE_STEP)

/* The accumulator for one tessellation. `overflow` is the cap refusal: it is
 * raised by the FIRST vertex that does not fit, and from then on nothing more
 * is emitted, so the result is "refused whole" rather than a short list. */
typedef struct {
  int16_t *xy; /* caller's buffer: interleaved i16 x, y (the polygon record) */
  int cap;     /* effective cap, already clamped to C_CURVE_MAX_VERTICES */
  int count;   /* vertices written */
  int overflow;    /* the cap refused the emission: refuse WHOLE */
  int unconverged; /* depth ceiling reached while still not flat: refuse WHOLE */
} curve_out;

/* Round a CURVE_SCALE-unit coordinate to the nearest pixel centre, halves
 * away from zero. This is the ONLY rounding in the file and it is symmetric
 * about the origin, so a shape and its mirror image cannot disagree about a
 * vertex (a truncating form would make them differ by one pixel on the
 * negative side). */
static int curve_px(int32_t v) {
  const int64_t s = CURVE_SCALE;
  int64_t w = (v >= 0) ? (int64_t)v : -(int64_t)v;
  int64_t q = (w + s / 2) / s;
  return (v >= 0) ? (int)q : -(int)q;
}

/* Append one vertex. Consecutive duplicates are dropped (a rounding collapse
 * between a sub-curve's end and the next one's start is not two vertices), and
 * a vertex that does not fit the cap raises the whole-emission refusal. The
 * int16 cast is exact by construction: every point of the curve lies inside the
 * control hull, and every control point was bounded by C_CURVE_MAX_COORD. */
static void curve_put(curve_out *o, int32_t xs, int32_t ys) {
  int x;
  int y;

  if (o->overflow != 0 || o->unconverged != 0) {
    return;
  }
  x = curve_px(xs);
  y = curve_px(ys);
  if (o->count > 0 && o->xy[2 * (o->count - 1)] == (int16_t)x &&
      o->xy[2 * (o->count - 1) + 1] == (int16_t)y) {
    return;
  }
  if (o->count >= o->cap) {
    o->overflow = 1;
    return;
  }
  o->xy[2 * o->count] = (int16_t)x;
  o->xy[2 * o->count + 1] = (int16_t)y;
  o->count++;
}

/* Shift a coordinate from the current subdivision level back to Q6. EXACT: at
 * depth d a coordinate is a multiple of 2^(C_CURVE_MAX_DEPTH - d) (the file
 * header proves it), so this division has no remainder and needs no rounding
 * rule. */
static int32_t curve_q6_of(int32_t v, int depth) {
  int32_t div = (int32_t)1 << (C_CURVE_MAX_DEPTH - depth);
  return v / div;
}

/* THE FLATNESS PREDICATE. `sp` is one sub-curve's control points in
 * CURVE_SCALE units; `tol6` is the tolerance in Q6 units (6 * pixels). Returns
 * 1 when both inner control points are within `tol6` of the chord SEGMENT.
 *
 * The three cases are the standard point-to-SEGMENT decomposition, and the
 * reason it is the segment and not the line is in the header: a cubic whose
 * controls sit on the chord's line but outside the chord can still loop out and
 * back, and a line metric would call it flat.
 *
 * Overflow: |Q6 coordinate| <= 8192 for every control point the domain admits
 * (6 * C_CURVE_MAX_COORD for a point, plus at most 2 * C_CURVE_MAX_COORD for a
 * Catmull-Rom tangent term), so a coordinate difference is < 2^14, a product
 * < 2^28, |cross| < 2^29 and cross^2 < 2^58 — inside int64 with 32x headroom,
 * which is exactly what C_CURVE_MAX_COORD is chosen for. */
static int curve_is_flat(const int32_t *sp, int depth, int64_t tol6) {
  const int64_t tol2 = tol6 * tol6;
  const int64_t ax = (int64_t)curve_q6_of(sp[0], depth);
  const int64_t ay = (int64_t)curve_q6_of(sp[1], depth);
  const int64_t bx = (int64_t)curve_q6_of(sp[6], depth);
  const int64_t by = (int64_t)curve_q6_of(sp[7], depth);
  const int64_t ux = bx - ax;
  const int64_t uy = by - ay;
  const int64_t u2 = ux * ux + uy * uy;
  int k;

  /* P1 at sp[2..3] and P2 at sp[4..5]: the only two points not already on the
   * chord, so they are the only two the hull-convexity argument needs. */
  for (k = 2; k <= 4; k += 2) {
    const int64_t px = (int64_t)curve_q6_of(sp[k], depth);
    const int64_t py = (int64_t)curve_q6_of(sp[k + 1], depth);
    const int64_t qx = px - ax;
    const int64_t qy = py - ay;

    if (u2 == 0) {
      /* A closed cubic whose endpoints coincide has no chord direction, so the
       * segment is a POINT. Distance to it is |q|; anything but a coincident
       * control point is not flat, and the recursion then subdivides until the
       * loop has a chord to measure against (or the depth cap stops it). */
      if (qx * qx + qy * qy > tol2) {
        return 0;
      }
      continue;
    }
    if (ux * qx + uy * qy <= 0) {
      /* The foot of the perpendicular is before P0: the nearest point is P0. */
      if (qx * qx + qy * qy > tol2) {
        return 0;
      }
    } else if (ux * qx + uy * qy >= u2) {
      /* ... and after P3: the nearest point is P3. */
      const int64_t rx = px - bx;
      const int64_t ry = py - by;
      if (rx * rx + ry * ry > tol2) {
        return 0;
      }
    } else {
      /* Between them: |cross| / |u| <= tol, squared to stay integer. */
      const int64_t cr = ux * qy - uy * qx;
      if (cr * cr > tol2 * u2) {
        return 0;
      }
    }
  }
  return 1;
}

/* The exact midpoint. Both arguments are multiples of 2^(D-depth) and
 * depth < D here (the caller checks the depth cap first), so the sum is even
 * and this division loses nothing — the exactness argument in the file header
 * lives or dies on that single fact. */
static int32_t curve_mid(int32_t a, int32_t b) {
  return (int32_t)(((int64_t)a + (int64_t)b) / 2);
}

/* Adaptive subdivision, in parameter order, so the emitted list is the
 * sub-chord polyline walked from t = 0 to t = 1. `sp` is
 * {x0,y0,x1,y1,x2,y2,x3,y3}. */
static void curve_walk(curve_out *o, const int32_t *sp, int depth,
                       int64_t tol6) {
  int32_t l[8];
  int32_t r[8];
  int32_t ab[2];
  int32_t bc[2];
  int32_t cd[2];
  int32_t abc[2];
  int32_t bcd[2];
  int32_t abcd[2];

  if (o->overflow != 0 || o->unconverged != 0) {
    return;
  }
  if (curve_is_flat(sp, depth, tol6) != 0) {
    /* Flat enough: the sub-curve IS its chord, so the only vertex it
     * contributes is its end point — its start was the previous sub-curve's
     * end, or the segment's own first vertex. */
    curve_put(o, sp[6], sp[7]);
    return;
  }
  if (depth >= C_CURVE_MAX_DEPTH) {
    /* THE CEILING REFUSES; IT DOES NOT TRUNCATE. A sub-curve that is still
     * farther from its chord than the tolerance after C_CURVE_MAX_DEPTH halves
     * is one whose flattening would violate the stated bound, so the emission
     * is refused WHOLE (0 vertices, a named reason) instead of being drawn
     * coarse. That is what makes the row's `tol` a promise rather than an
     * aspiration: every vertex list this file returns satisfies it. The
     * caller's remedy is a looser tolerance, which is a decision the caller
     * can see and make — a silently coarse polyline is not. */
    o->unconverged = 1;
    return;
  }

  /* de Casteljau at t = 1/2. */
  ab[0] = curve_mid(sp[0], sp[2]);
  ab[1] = curve_mid(sp[1], sp[3]);
  bc[0] = curve_mid(sp[2], sp[4]);
  bc[1] = curve_mid(sp[3], sp[5]);
  cd[0] = curve_mid(sp[4], sp[6]);
  cd[1] = curve_mid(sp[5], sp[7]);
  abc[0] = curve_mid(ab[0], bc[0]);
  abc[1] = curve_mid(ab[1], bc[1]);
  bcd[0] = curve_mid(bc[0], cd[0]);
  bcd[1] = curve_mid(bc[1], cd[1]);
  abcd[0] = curve_mid(abc[0], bcd[0]);
  abcd[1] = curve_mid(abc[1], bcd[1]);

  l[0] = sp[0];
  l[1] = sp[1];
  l[2] = ab[0];
  l[3] = ab[1];
  l[4] = abc[0];
  l[5] = abc[1];
  l[6] = abcd[0];
  l[7] = abcd[1];
  r[0] = abcd[0];
  r[1] = abcd[1];
  r[2] = bcd[0];
  r[3] = bcd[1];
  r[4] = cd[0];
  r[5] = cd[1];
  r[6] = sp[6];
  r[7] = sp[7];

  curve_walk(o, l, depth + 1, tol6);
  curve_walk(o, r, depth + 1, tol6);
}

/* One cubic segment: `q6` is {x0,y0,...,x3,y3} in Q6, scaled up to CURVE_SCALE
 * units and walked. `first` emits the chain's very first vertex (the previous
 * segment's end is already in the list for every later segment). */
static void curve_segment(curve_out *o, const int32_t *q6, int64_t tol6,
                          int first) {
  int32_t sp[8];
  int k;

  for (k = 0; k < 8; ++k) {
    sp[k] = q6[k] * CURVE_STEP;
  }
  if (first != 0) {
    curve_put(o, sp[0], sp[1]);
  }
  curve_walk(o, sp, 0, tol6);
}

/* Anchor access for the two interpolating/approximating kinds: CLOSED wraps
 * indices (a loop's seam keeps its curvature), OPEN clamps by repeating the
 * end point — the site registry's own two forms. */
static int curve_at(int i, int n, int closed) {
  if (closed != 0) {
    int m = i % n;
    return (m < 0) ? (m + n) : m;
  }
  if (i < 0) {
    return 0;
  }
  if (i >= n) {
    return n - 1;
  }
  return i;
}

static void curve_bezier_chain(curve_out *o, const int16_t *pts, int count,
                               int64_t tol6) {
  int segments = (count - 1) / 3;
  int s;

  for (s = 0; s < segments; ++s) {
    int32_t q6[8];
    int k;
    for (k = 0; k < 4; ++k) {
      q6[2 * k] = CURVE_Q6 * (int32_t)pts[2 * (3 * s + k)];
      q6[2 * k + 1] = CURVE_Q6 * (int32_t)pts[2 * (3 * s + k) + 1];
    }
    curve_segment(o, q6, tol6, s == 0);
    if (o->overflow != 0) {
      return;
    }
  }
}

static void curve_catmull_rom(curve_out *o, const int16_t *pts, int count,
                              int64_t tol6, int closed) {
  int segments = (closed != 0) ? count : (count - 1);
  int s;

  for (s = 0; s < segments; ++s) {
    int im = curve_at(s - 1, count, closed);
    int i0 = curve_at(s, count, closed);
    int i1 = curve_at(s + 1, count, closed);
    int ip = curve_at(s + 2, count, closed);
    int32_t q6[8];
    int k;

    for (k = 0; k < 2; ++k) {
      int32_t p0 = (int32_t)pts[2 * i0 + k];
      int32_t p1 = (int32_t)pts[2 * i1 + k];
      int32_t pm = (int32_t)pts[2 * im + k];
      int32_t pp = (int32_t)pts[2 * ip + k];
      /* p0 + (p1 - pm)/6 and p1 - (pp - p0)/6, exactly, in Q6. */
      q6[2 * 0 + k] = CURVE_Q6 * p0;
      q6[2 * 1 + k] = CURVE_Q6 * p0 + (p1 - pm);
      q6[2 * 2 + k] = CURVE_Q6 * p1 - (pp - p0);
      q6[2 * 3 + k] = CURVE_Q6 * p1;
    }
    curve_segment(o, q6, tol6, s == 0);
    if (o->overflow != 0) {
      return;
    }
  }
}

static void curve_bspline(curve_out *o, const int16_t *pts, int count,
                          int64_t tol6, int closed) {
  int segments = (closed != 0) ? count : (count - 1);
  int s;

  for (s = 0; s < segments; ++s) {
    /* OPEN pads with a repeated first and last point, exactly as the registry
     * does, which is why the band index starts at -1 for the open form. */
    int base = (closed != 0) ? s : (s - 1);
    int i0 = curve_at(base, count, closed);
    int i1 = curve_at(base + 1, count, closed);
    int i2 = curve_at(base + 2, count, closed);
    int i3 = curve_at(base + 3, count, closed);
    int32_t q6[8];
    int k;

    for (k = 0; k < 2; ++k) {
      int32_t b0 = (int32_t)pts[2 * i0 + k];
      int32_t b1 = (int32_t)pts[2 * i1 + k];
      int32_t b2 = (int32_t)pts[2 * i2 + k];
      int32_t b3 = (int32_t)pts[2 * i3 + k];
      /* (b0 + 4b1 + b2)/6, 2(2b1 + b2)/6 = (4b1 + 2b2)/6,
       * 2(b1 + 2b2)/6 = (2b1 + 4b2)/6, (b1 + 4b2 + b3)/6 — the uniform cubic
       * basis converted to Bezier form, exactly, in Q6. */
      q6[2 * 0 + k] = b0 + 4 * b1 + b2;
      q6[2 * 1 + k] = 4 * b1 + 2 * b2;
      q6[2 * 2 + k] = 2 * b1 + 4 * b2;
      q6[2 * 3 + k] = b1 + 4 * b2 + b3;
    }
    curve_segment(o, q6, tol6, s == 0);
    if (o->overflow != 0) {
      return;
    }
  }
}

static c_curve_result curve_none(const char *reason) {
  c_curve_result r;
  r.vertices = 0;
  r.reason = reason;
  return r;
}

c_curve_result c_curve_tessellate(int kind, const int16_t *pts, int count,
                                  int tol, int closed, int16_t *out,
                                  int cap) {
  curve_out o;
  c_curve_result r;
  int64_t tol6;
  int i;

  /* The refusals, in a fixed order so the reason a caller sees is a function
   * of the arguments and not of which check happened to run first. Each one
   * draws nothing and each one is NAMED here, so the executor can count it
   * instead of reporting a draw that moved no pixel. */
  if (kind != C_CURVE_BEZIER && kind != C_CURVE_CATMULL_ROM &&
      kind != C_CURVE_BSPLINE) {
    return curve_none("curve kind is not in the bounded enum (0 cubic bezier, "
                      "1 catmull-rom, 2 bspline)");
  }
  if (closed != C_CURVE_OPEN && closed != C_CURVE_CLOSED) {
    return curve_none("closed is not 0 or 1: it is a two-value enum");
  }
  if (kind == C_CURVE_BEZIER && closed != C_CURVE_OPEN) {
    /* A control-point chain's ends are explicit control points and the fill
     * closes last to first anyway, so `closed` has nothing to mean here.
     * Refusing it beats silently ignoring a field the wire carries. */
    return curve_none("a control-point bezier chain is open by construction: "
                      "closed must be 0 (the fill closes it)");
  }
  if (tol <= 0) {
    return curve_none("a flatness tolerance of 0 is unattainable on the "
                      "integer lattice; refused rather than clamped to 1");
  }
  if (pts == NULL || out == NULL) {
    return curve_none("a curve needs a point list and an output buffer");
  }
  if (count > C_CURVE_MAX_POINTS) {
    return curve_none("curve point count is past C_CURVE_MAX_POINTS (255, the "
                      "wire count's whole domain)");
  }
  if (kind == C_CURVE_BEZIER) {
    if (count < 4) {
      return curve_none("a cubic bezier chain needs at least 4 control points "
                        "(1 start + 3 per segment)");
    }
    if ((count - 1) % 3 != 0) {
      return curve_none("a cubic bezier chain needs 1 + 3k control points: "
                        "count - 1 must be a multiple of 3");
    }
  } else if (count < 2) {
    return curve_none("catmull-rom and bspline need at least 2 points: fewer "
                      "yield no segment");
  }
  for (i = 0; i < count; ++i) {
    int x = (int)pts[2 * i];
    int y = (int)pts[2 * i + 1];
    if (x < -C_CURVE_MAX_COORD || x > C_CURVE_MAX_COORD ||
        y < -C_CURVE_MAX_COORD || y > C_CURVE_MAX_COORD) {
      return curve_none("a curve control point is outside "
                        "+/-C_CURVE_MAX_COORD; refused whole");
    }
  }

  o.xy = out;
  o.cap = (cap < C_CURVE_MAX_VERTICES) ? cap : C_CURVE_MAX_VERTICES;
  o.count = 0;
  o.overflow = 0;
  o.unconverged = 0;
  if (o.cap < 3) {
    /* The polygons' own floor: fewer than three vertices has no interior, so a
     * caller asking for a smaller cap is asking for a list no verb can fill. */
    return curve_none("the output cap is below the 3 vertices a fill needs");
  }

  tol6 = (int64_t)CURVE_Q6 * (int64_t)tol;
  if (kind == C_CURVE_BEZIER) {
    curve_bezier_chain(&o, pts, count, tol6);
  } else if (kind == C_CURVE_CATMULL_ROM) {
    curve_catmull_rom(&o, pts, count, tol6, closed);
  } else {
    curve_bspline(&o, pts, count, tol6, closed);
  }

  if (o.overflow != 0) {
    /* Refused WHOLE. The first vertex that did not fit raised it, and no
     * partial list is ever returned: a truncated curve is a shape the caller
     * never described, and the cap is the polygon's own ceiling rather than a
     * budget to spend. */
    return curve_none("the flattening needs more vertices than the polygon "
                      "takes (C_POLY_MAX_VERTICES, the u8 count's whole "
                      "domain); refused whole, never truncated");
  }
  if (o.unconverged != 0) {
    return curve_none("the flattening did not reach the flatness tolerance "
                      "within C_CURVE_MAX_DEPTH (12) levels; refused whole "
                      "rather than drawn coarser than tol");
  }
  if (o.count < 3) {
    /* A point, a segment, or a curve whose points are all coincident: no
     * interior, so nothing to fill. The vertex count is still REPORTED (1 or 2,
     * not 0) because "this curve flattened to a chord" and "this curve was
     * never a curve" are different facts and a caller may want the former; the
     * reason says which of the two is why nothing is filled. */
    r.vertices = o.count;
    r.reason = "the flattened curve has fewer than 3 distinct vertices: no "
               "interior to fill";
    return r;
  }
  r.vertices = o.count;
  r.reason = NULL;
  return r;
}

c_curve_result c_curve(lk_ccanvas *c, int kind, const int16_t *pts, int count,
                       int tol, int closed, lk_cpaint p) {
  /* One fixed stack buffer, exactly as big as the polygon's ceiling: the wire
   * count is a u8, so no vertex list this engine can be asked to fill is
   * longer. Nothing is allocated and nothing is kept between calls. */
  int16_t out[2 * C_CURVE_MAX_VERTICES];
  c_curve_result r =
      c_curve_tessellate(kind, pts, count, tol, closed, out,
                         (int)C_CURVE_MAX_VERTICES);

  if (r.vertices >= 3) {
    /* THE CONSUMER. The fill rule, the winding, the clip and the dirty span
     * bookkeeping are c_polygon's, unchanged; this verb contributes vertices
     * and stops. c_polygon(NULL, ...) draws nothing and is the caller's
     * business, not a second gate here. */
    c_polygon(c, out, r.vertices, p);
  }
  return r;
}
