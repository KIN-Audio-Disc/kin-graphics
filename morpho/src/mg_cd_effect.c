/* mg_cd_effect.c — the CD face driver (a morpho effect over c_cd_disc).
 *
 * Per-frame work only: the phase-lock step (integer k-capture), the preset
 * motion tuples, the per-tick phase advance, and the single op emission. The
 * pixel path (Stam projection, Bruton bands, tent envelope, dome Fresnel,
 * groove hash) lives in gyrfalcon's c_cd_disc and is called here by its public
 * name — this file holds no pixel loop, so the software reference and any
 * future fixed-function backend stay one implementation.
 *
 * Ported from leafos src/vfx/cd_effect.c (the consumer's local vfx tier) and
 * generalised: the state is caller-owned (no lk_core), the face geometry is a
 * draw argument (no panel constants), and the prefixes are mg_. The lock-step
 * integer chain is bit-exact with the original — it is pinned by committed
 * goldens downstream, so the shifts and the operation order stay verbatim.
 *
 * Integer only, no heap, no globals, no time source (AGENTS.md §2): the tick
 * index is the only clock, so (config, tick count) is the frame.
 */
#include "morpho/mg_cd_effect.h"

/* Coherent presets: cruise RPM, eye rate, detune. HOVER is the k=1 capture
 * (3600 = 60*60*1: exactly one rev/tick on the 60 Hz eye, so the displayed
 * disc freezes). DRIFT adds +0.2 detune (slow forward creep); REVERSE -0.4
 * (backward time-lapse); SHOWCASE parks the face (strobe off, op not emitted —
 * the idle turntable needs no pixels). */
const mg_cd_motion MG_CD_PRESET_HOVER = { 3600, 60, 0 };
const mg_cd_motion MG_CD_PRESET_DRIFT = { 3600, 60, 13107 };
const mg_cd_motion MG_CD_PRESET_REVERSE = { 3600, 60, -26214 };
const mg_cd_motion MG_CD_PRESET_SHOWCASE = { 0, 60, 0 };

const mg_cd_motion *mg_cd_preset(int id) {
  switch (id) {
  case MG_CD_HOVER:
    return &MG_CD_PRESET_HOVER;
  case MG_CD_DRIFT:
    return &MG_CD_PRESET_DRIFT;
  case MG_CD_REVERSE:
    return &MG_CD_PRESET_REVERSE;
  case MG_CD_SHOWCASE:
    return &MG_CD_PRESET_SHOWCASE;
  default:
    return 0;
  }
}

int32_t mg_cd_lock_step(int rpm, int eye_hz, int32_t detune_q16) {
  int32_t rev_q16, k, locked_step, diff;
  int64_t d, d3;
  if (eye_hz <= 0 || rpm <= 0)
    return 0;
  /* Revs per eye-tick in Q16: rpm/(60*eye_hz) turns. rpm <= 28800 keeps
   * rpm*65536 inside int32 (28800*65536 = 1887436800 < 2^31). */
  if (rpm > MG_CD_RPM_MAX)
    rpm = MG_CD_RPM_MAX;
  rev_q16 = (int32_t)(((int32_t)rpm * 65536) / (60 * eye_hz));
  k = (rev_q16 + 32768) >> 16;
  if (k >= 1) {
    locked_step = k * 65536;
    diff = rev_q16 - locked_step;
    if (diff < 0)
      diff = -diff;
    /* Capture: within +/-3% of the multiple (integer percent, no FP). */
    if (diff * 100 <= MG_CD_LOCK_PCT * locked_step) {
      /* Cubic detune: dense steps near hover, wild at the ends. */
      if (detune_q16 < -65536)
        detune_q16 = -65536;
      if (detune_q16 > 65536)
        detune_q16 = 65536;
      d = (int64_t)detune_q16;
      d3 = (((d * d) >> 16) * d) >> 16;
      locked_step += (int32_t)((d3 * MG_CD_DETUNE_Q16) >> 16);
      return locked_step;
    }
  }
  return rev_q16;
}

void mg_cd_init(mg_cd_state *s) {
  if (s == 0)
    return;
  s->phase_bam = 0u;
  s->step_bam = 0;
  s->light_bam = 0u;
  s->enable = 0u;
  s->gain = 0u;
  s->flags = 0u;
  s->seed = 0u;
}

void mg_cd_config(mg_cd_state *s, int enable, int32_t step_bam, int light_bam,
                  int gain, int flags, int seed) {
  if (s == 0)
    return;
  s->enable = enable != 0 ? (uint8_t)1 : (uint8_t)0;
  s->step_bam = step_bam;
  if (light_bam < 0)
    light_bam = 0;
  s->light_bam = (uint16_t)((uint32_t)light_bam & 0xFFFFu);
  if (gain < 0)
    gain = 0;
  if (gain > 255)
    gain = 255;
  s->gain = (uint8_t)gain;
  s->flags = (uint8_t)((uint32_t)flags & 0xFFu);
  s->seed = (uint8_t)((uint32_t)seed & 0xFFu);
}

void mg_cd_preset_apply(mg_cd_state *s, const mg_cd_motion *m, int gain,
                        int flags, int seed) {
  int32_t step;
  if (s == 0 || m == 0)
    return;
  if (m->rpm <= 0) {
    /* SHOWCASE: strobe off, face parked (draw emits nothing). */
    mg_cd_config(s, 0, 0, 0, gain, flags, seed);
    return;
  }
  step = mg_cd_lock_step(m->rpm, m->eye_hz, m->detune_q16);
  mg_cd_config(s, 1, step, MG_CD_LIGHT_DEFAULT, gain, flags, seed);
}

void mg_cd_tick(mg_cd_state *s) {
  if (s == 0)
    return;
  if (s->enable == 0)
    return;
  /* BAM16 wraps by construction: unsigned addition is modulo 2^32, which is
   * defined behaviour, and the draw masks to 16 bits. */
  s->phase_bam += (uint32_t)s->step_bam;
}

void mg_cd_draw(const mg_cd_state *s, lk_ccanvas *cv, int cx, int cy, int r) {
  if (s == 0 || cv == 0)
    return;
  if (s->enable == 0)
    return;
  c_cd_disc(cv, cx, cy, r, (int)(s->phase_bam & 0xFFFFu), (int)s->light_bam,
            (int)s->gain, (int)s->flags, (int)s->seed);
}

int mg_cd_enabled(const mg_cd_state *s) {
  if (s == 0)
    return 0;
  return s->enable != 0 ? 1 : 0;
}
