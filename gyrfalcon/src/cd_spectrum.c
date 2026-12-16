/* cd_spectrum.c — the CD face's integer colour physics: shared tables + helpers.
 * The pixel loop lives in cd_plate.c; this file is everything it reads (the
 * BAM16 sincos walk, the reciprocal LUT, the jitter hash, the Bruton
 * transcription). The CD_* physics constants sit in gyrfalcon_internal.h
 * because the loop consuming them is the other translation unit.
 *
 * Per-pixel Stam flow, all fixed-point: UNIT tangent T = (-dy, dx)/r_px in Q14
 * (r_px by exact incremental walk; 1/r_px by reciprocal LUT — no sqrt, no
 * division, the true Stam projection, so bands read as fans like the retired
 * shader). T is rotated by phase_bam and projected on the key-light halfway
 * vector H (lk_bam_sincos, Q16): u = T.H in Q14. Per order m the grating
 * equation lambda = |u|*CD_PITCH_NM/m (real pitch, integer nm) feeds Bruton
 * (0 outside 380..780nm, so orders appear/disappear like real bands),
 * weighted by a per-order tent envelope (the Gaussian stand-in: 1 multiply,
 * no division). The coat reuses both projections (the radial one is rot90 of
 * the tangent: free): axes stay decoupled (track stretched 4x), falloff is
 * linear, Fresnel keeps the real (1-n)^5 form over a radial-dome n, and the
 * +/-0.15 tangential skew is a fixed bias of H, not a live knob.
 *
 * The three per-frame reciprocals (tangent, dome, groove) hoist the only
 * divisions out of the loop. Q formats: BAM16 angles, Q14 vectors, Q8 gains,
 * Q12 dome depth. No binary FP anywhere in this path (D2). */
#include "gyrfalcon_color.h"

#include "gyrfalcon_internal.h"

/* BAM16 sincos walks the single shared table gfx_bam_sin_q15 (defined in
 * bam.c, declared in gyrfalcon.h), so no call site can drift. Indexing
 * contract: idx = (ang>>8)&0xFF, cos = sin(idx+64). */
void lk_bam_sincos(int ang_bam, int32_t *sin_q16, int32_t *cos_q16) {
  int norm = ((ang_bam % LK_TURN) + LK_TURN) % LK_TURN;
  int idx = (norm >> 8) & 0xFF;
  if (sin_q16 != 0)
    *sin_q16 = (int32_t)gfx_bam_sin_q15[idx] * 2;
  if (cos_q16 != 0)
    *cos_q16 = (int32_t)gfx_bam_sin_q15[(idx + 64) & 0xFF] * 2;
}

/* Negative-control hook (parity teeth, tests only): when set, the Bruton
 * input shifts 1nm, moving every band edge. Default 0; the wasm build
 * never sets it, so reference-vs-wasm parity compares hook-off frames.
 * The state and its setter live here, in the same TU as cd_bruton, the only
 * reader: split across files the hook would silently become a no-op. */
static int cd_perturb = 0;

void c_cd_perturb_set(int on) { cd_perturb = on != 0 ? 1 : 0; }

/* Reciprocal LUT (Q24): cd_rcp_q24[i] = round(2^24/i) for i = 1..128
 * (index 0 is never read: the centre pixel takes the hub branch). The
 * unit tangent needs 1/r_px per pixel; a divider is the one unit the
 * fixed-function target punishes most, so the reciprocal is a committed
 * table in the same style as gfx_bam_sin_q15 (declare once, walk
 * everywhere). T = (-dy, dx)/r_px in Q14: ((-dy)*rcp[r_px])>>10. */
const uint32_t cd_rcp_q24[129] = {
    0u, 16777216u, 8388608u, 5592405u,
    4194304u, 3355443u, 2796203u, 2396745u,
    2097152u, 1864135u, 1677722u, 1525201u,
    1398101u, 1290555u, 1198373u, 1118481u,
    1048576u, 986895u, 932068u, 883011u,
    838861u, 798915u, 762601u, 729444u,
    699051u, 671089u, 645278u, 621378u,
    599186u, 578525u, 559241u, 541201u,
    524288u, 508400u, 493448u, 479349u,
    466034u, 453438u, 441506u, 430185u,
    419430u, 409200u, 399458u, 390168u,
    381300u, 372827u, 364722u, 356962u,
    349525u, 342392u, 335544u, 328965u,
    322639u, 316551u, 310689u, 305040u,
    299593u, 294337u, 289262u, 284360u,
    279620u, 275036u, 270600u, 266305u,
    262144u, 258111u, 254200u, 250406u,
    246724u, 243148u, 239675u, 236299u,
    233017u, 229825u, 226719u, 223696u,
    220753u, 217886u, 215093u, 212370u,
    209715u, 207126u, 204600u, 202135u,
    199729u, 197379u, 195084u, 192842u,
    190650u, 188508u, 186414u, 184365u,
    182361u, 180400u, 178481u, 176602u,
    174763u, 172961u, 171196u, 169467u,
    167772u, 166111u, 164483u, 162886u,
    161319u, 159783u, 158276u, 156796u,
    155345u, 153919u, 152520u, 151146u,
    149797u, 148471u, 147169u, 145889u,
    144631u, 143395u, 142180u, 140985u,
    139810u, 138655u, 137518u, 136400u,
    135300u, 134218u, 133153u, 132104u,
    131072u,
};

/* Integer 2D hash (wrapping unsigned multiply + xorshift): the committed
 * track jitter + sparkle source. One definition; the old shader's
 * per-feature hash12 Rationales collapse into this single function. */
uint32_t cd_hash2(uint32_t x, uint32_t y, uint32_t s) {
  uint32_t h = x * 374761393u + y * 668265263u + s * 974634211u;
  h = (h ^ (h >> 13)) * 1274126177u;
  h ^= h >> 16;
  return h;
}

/* Dan Bruton wavelength-to-RGB, transcribed to integer (0..255 channels
 * with the Q8 edge falloff folded in). Falls to 0 outside 380..780nm. */
void cd_bruton(uint32_t w, uint32_t *r, uint32_t *g, uint32_t *b) {
  uint32_t cr = 0, cg = 0, cb = 0, f = 256;
  if (cd_perturb != 0)
    w += 1;
  if (w < 380u || w >= 780u) {
    *r = 0;
    *g = 0;
    *b = 0;
    return;
  }
  if (w < 440u) {
    cr = (440u - w) * 255u / 60u;
    cb = 255u;
  } else if (w < 490u) {
    cg = (w - 440u) * 255u / 50u;
    cb = 255u;
  } else if (w < 510u) {
    cg = 255u;
    cb = (510u - w) * 255u / 20u;
  } else if (w < 580u) {
    cr = (w - 510u) * 255u / 70u;
    cg = 255u;
  } else if (w < 645u) {
    cr = 255u;
    cg = (645u - w) * 255u / 65u;
  } else {
    cr = 255u;
  }
  if (w < 420u)
    f = 77u + 179u * (w - 380u) / 40u;
  else if (w > 700u)
    f = 77u + 179u * (780u - w) / 80u;
  *r = (cr * f) >> 8;
  *g = (cg * f) >> 8;
  *b = (cb * f) >> 8;
}
