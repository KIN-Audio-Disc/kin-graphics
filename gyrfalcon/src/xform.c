/* xform.c — the transform stage: 16.16 integer vertex mapping and its state.
 *
 * THE ONE PLACE A COORDINATE IS MAPPED. gyrfalcon.h states the matrix layout,
 * the rounding rule (nearest integer, ties toward +infinity, ONE rounding after
 * the whole dot product) and the saturation to the 16-bit vertex domain; this
 * file is the only implementation of it. Nothing below rounds anything twice,
 * because two roundings of the same point disagree by a pixel and a pixel is
 * the entire class of bug a transform invites.
 *
 * WHERE THE MAPPING BITES, and where it deliberately does not. The matrix moves
 * the VERTICES of the primitives that are DEFINED by vertices — line, triangle,
 * polygon (78), curve (79) — and, for ring/arc, the centre when the map is a
 * pure translation (the radius and the BAM16 angles are invariant under one,
 * so that case is exact and it is the case a HUD that slides a gauge uses).
 * Wire v8 adds ONE extent-like exception: `text` is a glyph-run, so its aligned
 * anchor and every glyph origin are Q16 POINTS and are moved by
 * lk_xform_map_q16, while the run's one BAM16 angle and one Q8 em carry a
 * similarity's rotation and uniform scale. Shear, mirror, non-uniform and
 * singular maps are named refusals (src/ops_exec.c xform_refusal), because
 * Sepia cannot represent them exactly. Every other primitive defined by an
 * axis-aligned EXTENT (fill_rect, round_rect, circle, ellipse, blit, cd_disc)
 * and every stroked extent that would have to become an ellipse (ring/arc under
 * a scale or a rotation) is REFUSED BY NAME while a non-identity matrix is in
 * force. It is never drawn untransformed: a picture that looks right while the
 * matrix is a lie is the failure mode this split exists to prevent.
 * Inverse-mapping an extent is a different rasteriser and is not this op.
 *
 * The matrix is canvas STATE exactly like the pen (src/pstate.c) and the blend
 * mode: it survives any number of draws, it is not a draw (no pixel, no
 * gfx_ops), c_init starts it at the identity, and lk_cstate snapshots it so a
 * push/pop scope restores it by construction rather than by memory.
 *
 * Integer only: no float, no heap, no RNG, no clock.
 */
#include "gyrfalcon_color.h"

const lk_xform lk_xform_identity = {LK_XFORM_ONE, 0, 0, LK_XFORM_ONE, 0, 0};

int lk_xform_is_identity(const lk_xform *m) {
  if (m == 0)
    return 0;
  return (m->a == (int32_t)LK_XFORM_ONE && m->b == 0 && m->c == 0 &&
          m->d == (int32_t)LK_XFORM_ONE && m->e == 0 && m->f == 0)
             ? 1
             : 0;
}

int lk_xform_is_translation(const lk_xform *m) {
  if (m == 0)
    return 0;
  return (m->a == (int32_t)LK_XFORM_ONE && m->b == 0 && m->c == 0 &&
          m->d == (int32_t)LK_XFORM_ONE)
             ? 1
             : 0;
}

/* |v| as a magnitude, so the determinant test below multiplies unsigned values:
 * |a|, |b|, |c|, |d| <= 2^31 and a product of two of them <= 2^62, which fits
 * uint64_t with room to spare. Writing the test this way is what keeps
 * |a| = |b| = |c| = |d| = 2^31 (four INT32_MIN entries) from overflowing a
 * signed subtraction — the one input where `a*d - b*c` in int64 is UB. */
static uint64_t xform_mag(int32_t v) {
  return (v < 0) ? (uint64_t)(-(int64_t)v) : (uint64_t)v;
}

int lk_xform_is_singular(const lk_xform *m) {
  uint64_t ad, bc;
  int ad_neg, bc_neg;
  if (m == 0)
    return 0;
  ad = xform_mag(m->a) * xform_mag(m->d);
  bc = xform_mag(m->b) * xform_mag(m->c);
  if (ad != bc) {
    return 0; /* |a*d| != |b*c|: the products of the two rows cannot cancel */
  }
  if (ad == 0U) {
    return 1; /* both products are zero, so the determinant is zero */
  }
  ad_neg = (m->a < 0) != (m->d < 0);
  bc_neg = (m->b < 0) != (m->c < 0);
  /* Equal magnitudes: det = ad - bc is zero exactly when the signs agree. */
  return (ad_neg == bc_neg) ? 1 : 0;
}

/* The sign of det = a*d - b*c, computed from magnitudes so that four
 * INT32_MIN entries cannot overflow a signed product. -1, 0, +1. */
static int xform_det_sign(const lk_xform *m) {
  uint64_t ad = xform_mag(m->a) * xform_mag(m->d);
  uint64_t bc = xform_mag(m->b) * xform_mag(m->c);
  int ad_neg = (m->a < 0) != (m->d < 0);
  int bc_neg = (m->b < 0) != (m->c < 0);
  if (ad_neg != bc_neg) {
    return ad_neg ? -1 : 1; /* unlike signs: the subtractions ADD magnitudes */
  }
  if (ad == bc) {
    return 0;
  }
  if (ad_neg) {
    return (bc > ad) ? 1 : -1;
  }
  return (ad > bc) ? 1 : -1;
}

/* 1 iff the two COLUMN vectors (a,b) and (c,d) are perpendicular. Their dot
 * product is a*c + b*d; again the products are unsigned magnitudes and only
 * their signs are compared, so no intermediate can overflow. */
static int xform_columns_perpendicular(const lk_xform *m) {
  uint64_t ac = xform_mag(m->a) * xform_mag(m->c);
  uint64_t bd = xform_mag(m->b) * xform_mag(m->d);
  int ac_neg = (m->a < 0) != (m->c < 0);
  int bd_neg = (m->b < 0) != (m->d < 0);
  if (ac_neg != bd_neg) {
    return ac == bd; /* opposite signs: the magnitudes must cancel */
  }
  return ac == 0U && bd == 0U; /* like signs: only 0 + 0 is zero */
}

/* y == -x without ever evaluating -x (INT32_MIN would overflow). */
static int xform_negated_equal(int32_t x, int32_t y) {
  if (x == 0 && y == 0) {
    return 1;
  }
  return (x < 0) != (y < 0) && xform_mag(x) == xform_mag(y);
}

/* ---- The similarity sub-domain (wire v8 `text`) ------------------------ */

lk_xform_similarity_kind lk_xform_similarity(const lk_xform *m) {
  if (m == 0) {
    return LK_XFORM_SIMILARITY_NULL;
  }
  /* The exact orientation-preserving case, which includes the identity and
   * every pure translation. Equality on the four entries is deliberate: a
   * near-similarity is still a shear, and Sepia's one angle/em cannot absorb
   * the residue by pretending it is exact. */
  if (m->a == m->d && xform_negated_equal(m->b, m->c) &&
      !lk_xform_is_singular(m)) {
    return LK_XFORM_SIMILARITY_OK;
  }
  /* Every other failure gets its own NAME. A negative determinant is a
   * mirror; a positive-determinant map with non-perpendicular columns has a
   * shear; perpendicular columns with unequal lengths have a non-uniform
   * scale. Singular is first because it is the case the other tests would
   * otherwise misname. */
  {
    int det = xform_det_sign(m);
    if (det == 0) {
      return LK_XFORM_SIMILARITY_SINGULAR;
    }
    if (det < 0) {
      return LK_XFORM_SIMILARITY_MIRROR;
    }
    if (!xform_columns_perpendicular(m)) {
      return LK_XFORM_SIMILARITY_SHEAR;
    }
    return LK_XFORM_SIMILARITY_NON_UNIFORM;
  }
}

int lk_xform_is_similarity(const lk_xform *m) {
  return lk_xform_similarity(m) == LK_XFORM_SIMILARITY_OK ? 1 : 0;
}

/* Integer square root, rounded to NEAREST. The standard restoring shift
 * walk is exact on uint64 (r + bit never overflows here) and leaves `v` as
 * the remainder, so v > r means the true root is nearer to r+1 than to r. */
static uint32_t xform_isqrt_round(uint64_t v) {
  uint64_t r = 0U;
  uint64_t bit = (uint64_t)1 << 62;
  while (bit > v) {
    bit >>= 2;
  }
  while (bit != 0U) {
    if (v >= r + bit) {
      v -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  if (v > r) {
    r++;
  }
  return (uint32_t)r;
}

uint32_t lk_xform_scale_q16(const lk_xform *m) {
  uint64_t len2;
  if (!lk_xform_is_similarity(m)) {
    return 0U;
  }
  /* |a| = |b| = 2^31 gives 2^63 exactly, which fits uint64 but not int64. */
  len2 = xform_mag(m->a) * xform_mag(m->a) +
         xform_mag(m->b) * xform_mag(m->b);
  return xform_isqrt_round(len2);
}

uint16_t lk_xform_angle_bam16(const lk_xform *m) {
  int i, best_i = 0;
  int64_t best = 0;
  if (!lk_xform_is_similarity(m)) {
    return 0U;
  }
  /* The committed sine table is the ONLY trigonometry in this engine. Its
   * Q1.15 entries are doubled by lk_bam_sincos, so a candidate direction is
   * (2*sin[i], 2*sin[i+64]) in Q16. Maximising a*cos + b*sin is maximising
   * the cosine of the angle difference times the matrix scale (positive for
   * every similarity): the nearest table entry. Walking i upward and only
   * replacing on a STRICT improvement makes a tie deterministic — the lower
   * BAM16 wins. The table's one-LSB length wobble is far smaller than the
   * spacing of adjacent entries, so it cannot pick a non-neighbour. */
  for (i = 0; i < 256; ++i) {
    int64_t sin_q16 = (int64_t)gfx_bam_sin_q15[i] * 2;
    int64_t cos_q16 = (int64_t)gfx_bam_sin_q15[(i + 64) & 0xFF] * 2;
    int64_t dot = (int64_t)m->a * cos_q16 + (int64_t)m->b * sin_q16;
    if (dot > best) {
      best = dot;
      best_i = i;
    }
  }
  return (uint16_t)((best_i << 8) & 0xFFFF);
}

void lk_xform_map_q16(const lk_xform *m, int64_t x_q16, int64_t y_q16,
                      int64_t *out_x_q16, int64_t *out_y_q16) {
  int64_t x = x_q16, y = y_q16;
  int64_t nx, ny;
  if (m == 0) {
    if (out_x_q16 != 0) *out_x_q16 = x;
    if (out_y_q16 != 0) *out_y_q16 = y;
    return;
  }
  /* Both dot products read the ORIGINAL inputs, and each is divided ONCE by
   * the 16.16 scale. e/f are already Q16 pixel offsets, so they are added
   * after the shift rather than multiplied by LK_XFORM_ONE. The shift is the
   * same integer arithmetic shift on every supported target (host and
   * wasm32); nothing is rounded back to an int16 vertex here. */
  nx = ((m->a * x + m->c * y) >> 16) + (int64_t)m->e;
  ny = ((m->b * x + m->d * y) >> 16) + (int64_t)m->f;
  if (out_x_q16 != 0) *out_x_q16 = nx;
  if (out_y_q16 != 0) *out_y_q16 = ny;
}

/* floor(v / LK_XFORM_ONE) for a negative or positive v, without relying on the
 * implementation-defined right shift of a negative value: C's `/` truncates
 * toward zero, so one case is adjusted (the same discipline as prims_tri.c's
 * tri_floor_div). This IS the rounding rule's second half — "nearest, ties
 * toward +infinity" applied to (num + LK_XFORM_HALF). */
static int64_t xform_floor_one(int64_t v) {
  int64_t q = v / LK_XFORM_ONE;
  if (v % LK_XFORM_ONE < 0) {
    q--;
  }
  return q;
}

/* The one rounding, and the one saturation. |num| <= (2^31 * 32768) * 2 + 2^31
 * < 2^48 for any coordinate the vertex verbs can carry, so the addition of
 * LK_XFORM_HALF cannot overflow int64. */
static int32_t xform_round_sat(int64_t num) {
  int64_t v = xform_floor_one(num + LK_XFORM_HALF);
  if (v > 32767) {
    return 32767;
  }
  if (v < -32768) {
    return -32768;
  }
  return (int32_t)v;
}

int lk_xform_map_x(const lk_xform *m, int x, int y) {
  if (m == 0) {
    return x;
  }
  return (int)xform_round_sat((int64_t)m->a * (int64_t)x +
                              (int64_t)m->c * (int64_t)y + (int64_t)m->e);
}

int lk_xform_map_y(const lk_xform *m, int x, int y) {
  if (m == 0) {
    return y;
  }
  return (int)xform_round_sat((int64_t)m->b * (int64_t)x +
                              (int64_t)m->d * (int64_t)y + (int64_t)m->f);
}

/* ---- The canvas's matrix: state, not a draw ---------------------------- */

const lk_xform *c_xform(const lk_ccanvas *c) {
  /* A NULL canvas reads as the identity so the op executor's validation-only
   * walk maps nothing: it has no matrix to read and, by the NULL-canvas
   * contract, no pixel to move either way. */
  return (c != 0) ? &c->xform : &lk_xform_identity;
}

void c_xform_set(lk_ccanvas *c, const lk_xform *m) {
  if (c == 0 || m == 0) {
    return;
  }
  /* Verbatim: the matrix is not validated here. A matrix with a projective
   * third row cannot arrive through this API (lk_xform has no third row), and a
   * singular one is legal state whose draws are refused by name at the op
   * boundary — refusing it here would be a second, disagreeing gate. */
  c->xform = *m;
}

void c_xform_reset(lk_ccanvas *c) {
  if (c == 0) {
    return;
  }
  c->xform = lk_xform_identity;
}
