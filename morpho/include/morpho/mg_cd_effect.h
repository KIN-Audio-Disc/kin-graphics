/* mg_cd_effect.h — the CD face driver: an effect that emits gyrfalcon's
 * c_cd_disc, and nothing else.
 *
 * The driver owns per-frame state only — the per-tick phase advance, the
 * preset motion tuples, and the k-capture phase lock that turns a tuple into a
 * step. Every per-pixel decision (Stam diffraction projection, Bruton bands,
 * per-order tent envelope, radial-dome Fresnel coat, groove hash, zone fill)
 * lives in gyrfalcon's `c_cd_disc`, reached through its public declaration.
 * This header holds no second declaration of the pixel path, so the
 * "one contract, several implementations" defect cannot re-enter here.
 *
 * Integer only, no heap, no mutable globals, no RNG, no clock: the tick index
 * is the only clock, so (config, tick count) is the frame and the same
 * (config, tick count) draws the same bytes on every host.
 *
 * Fixed-point contract (mirrors gyrfalcon_color.h's c_cd_disc and
 * docs/CD_EFFECT.md): phase/step are BAM16 (65536 = one turn; draw masks phase
 * to 16 bits), light_bam is a BAM16 azimuth (0 = +x, 16384 = +y y-down), gain
 * is u8 with 128 = 1.0, flags packs maxOrder[1:0] (1..3, 0 decodes as 1),
 * wear[3:2] (0..3), groove[4], lod[6:5], seed is the per-disc wear seed.
 *
 * Geometry is NOT state. `mg_cd_draw` takes the face centre and radius as
 * arguments, so the same effect runs on any panel (gyrfalcon's own gates draw
 * the face at r = 60/108/128) and the library never carries a 120,120,119 that
 * belongs to one consumer's panel. The radius window c_cd_disc documents
 * (8..128, else no-op) is passed through un-clamped — the primitive is the
 * authority on what it can draw, and morpho does not restate that rule in
 * code where it could drift.
 */
#ifndef MORPHO_MG_CD_EFFECT_H
#define MORPHO_MG_CD_EFFECT_H

#include <stdint.h>

#include "gyrfalcon_color.h" /* lk_ccanvas, c_cd_disc, and gyrfalcon.h */

/* Phase-lock capture window: +/-3% around whole-rev multiples (the k=1 hover
 * capture: 3600 RPM lands exactly one rev/tick on the 60 Hz eye). */
#define MG_CD_LOCK_PCT 3
/* Detune throw: 0.25 rev/tick at full deflection, cubic response
 * (detune_q16 is clamped to +/-65536 before the cube). */
#define MG_CD_DETUNE_Q16 16384
/* RPM ceiling: rpm * 65536 must stay inside int32 (28800 * 65536 =
 * 1887436800 < 2^31). A larger rpm is clamped, never wrapped. */
#define MG_CD_RPM_MAX 28800

/* Preset defaults: the shipped CD face (gain 1.0, order3|wear1|groove|LOD0,
 * release-42 wear, +45 degree key light). mg_cd_preset_apply takes gain/flags/
 * seed from the caller, so these are the values the presets are specified
 * with, not a hidden default the driver applies. */
#define MG_CD_GAIN_DEFAULT 128
#define MG_CD_FLAGS_DEFAULT 0x17
#define MG_CD_SEED_DEFAULT 42
/* Key-light azimuth the presets arm: BAM16 8192 = 45 degrees (+x towards the
 * y-down screen's +y). REVERSE/DRIFT/HOVER all carry it. */
#define MG_CD_LIGHT_DEFAULT 8192

/* The radius window c_cd_disc documents ("Radii below 8 or above 128
 * no-op"), restated here as documentation only: mg_cd_draw passes `r`
 * through untouched, so a value outside this window draws nothing exactly as
 * the primitive itself would. */
#define MG_CD_R_MIN 8
#define MG_CD_R_MAX 128

/* Preset ids (coherent motion tuples; knobs stay coupled by construction). */
#define MG_CD_HOVER 0
#define MG_CD_DRIFT 1
#define MG_CD_REVERSE 2
#define MG_CD_SHOWCASE 3
#define MG_CD_PRESET_COUNT 4

/* Coherent motion tuple: the four axes the phase-lock ratio couples (cruise
 * RPM, eye rate, detune Q16 in [-65536, 65536]). */
typedef struct {
  int rpm;
  int eye_hz;
  int32_t detune_q16;
} mg_cd_motion;

/* The four one-click states, spelled out so a host can read a tuple without
 * going through mg_cd_preset (their values are part of the contract: see
 * docs/CD_EFFECT.md's preset table). */
extern const mg_cd_motion MG_CD_PRESET_HOVER;
extern const mg_cd_motion MG_CD_PRESET_DRIFT;
extern const mg_cd_motion MG_CD_PRESET_REVERSE;
extern const mg_cd_motion MG_CD_PRESET_SHOWCASE;

/* The driver's whole state: no canvas, no geometry, no core, no pointers, so
 * a host can place it in its own arena, copy it, or run several in one
 * process (they cannot interfere — there is no file-scope state).
 *
 * phase_bam is unsigned on purpose: the advance is a modulo-2^16 quantity
 * ("BAM16 wraps by construction"), and unsigned addition makes that wrap
 * defined behaviour rather than a signed-overflow UB that a sanitizer would
 * rightly flag on a long-running host. Only the low 16 bits ever reach the
 * primitive (draw masks), which is exactly what the signed accumulation it
 * replaces produced on every two's-complement host. */
typedef struct {
  uint32_t phase_bam;  /* accumulated rotation, BAM16 in the low 16 bits */
  int32_t step_bam;    /* per-tick advance, BAM16 units (may be negative) */
  uint16_t light_bam;  /* key-light azimuth, BAM16 */
  uint8_t enable;      /* 1 = tick advances and draw emits; 0 = parked */
  uint8_t gain;        /* u8, 128 = 1.0 */
  uint8_t flags;       /* c_cd_disc flags word (order/wear/groove/lod) */
  uint8_t seed;        /* per-disc wear seed */
} mg_cd_state;

/* Zero the driver: disabled, step 0, phase 0, light 0, gain 0, flags 0,
 * seed 0. A zeroed state is a legal "nothing drawn" state, and it is the only
 * initialisation the driver needs (no allocation, no globals). NULL is a
 * no-op. */
void mg_cd_init(mg_cd_state *s);

/* The preset tuple for an id (MG_CD_HOVER..MG_CD_SHOWCASE), or NULL for an
 * unknown id. A host asks for the tuple BY ID: the phase lock that turns a
 * tuple into a per-tick step lives here, so a host that recomputed the step
 * would be a second implementation of the lock. */
const mg_cd_motion *mg_cd_preset(int id);

/* Phase-lock step: the per-tick BAM16 advance for (rpm, eye_hz, detune).
 *
 * Snaps to k whole turns when the raw advance is within +/-3% of one
 * (k >= 1 only: a slow crawl has no whole multiple to capture, so it passes
 * its raw advance through), then adds the cubic detune term, clamped to
 * +/-0.25 rev/tick at full deflection. Returns 0 for rpm <= 0 or eye_hz <= 0
 * (a dead rig or a zero eye rate steps nothing — never a wrap).
 *
 * Bit-exact: the integer expression chain is pinned by committed goldens
 * downstream (mg_cd_lock_step(3600, 60, 0) == 65536 is the hover capture).
 * Do not "simplify" the shifts or the order of operations. */
int32_t mg_cd_lock_step(int rpm, int eye_hz, int32_t detune_q16);

/* Fill the driver's fields (state only, never rendering). Clamps:
 * enable to 0/1, light_bam to >= 0 then masks to 16 bits, gain to 0..255,
 * flags/seed masked to 8 bits. phase_bam is left alone, so a re-config keeps
 * the disc where it is. NULL is a no-op. */
void mg_cd_config(mg_cd_state *s, int enable, int32_t step_bam, int light_bam,
                  int gain, int flags, int seed);

/* Arm a preset: rpm <= 0 (SHOWCASE) parks the face — disabled, step 0, light
 * 0, no op emitted on draw — while a running tuple sets step =
 * mg_cd_lock_step(...) and the key light to MG_CD_LIGHT_DEFAULT. gain, flags
 * and seed are the caller's (a preset is motion, not look: the wear seed and
 * LOD are per-disc decisions). NULL state or NULL tuple is a no-op. */
void mg_cd_preset_apply(mg_cd_state *s, const mg_cd_motion *m, int gain,
                        int flags, int seed);

/* Advance one tick: phase_bam += step_bam while enabled. The 32-bit wrap is
 * defined (unsigned) and the draw masks to 16 bits, so a running disc can
 * never overflow or stall. */
void mg_cd_tick(mg_cd_state *s);

/* Emit the frame: while enabled, exactly one c_cd_disc call with the state's
 * phase (masked to 16 bits), light, gain, flags and seed, at the given face
 * centre and radius. Nothing else — no pixel loop, no second primitive, no
 * quantise (the frame writer is the host's). Disabled state, NULL state or
 * NULL canvas emits nothing. `r` outside c_cd_disc's documented 8..128 window
 * is passed through: the primitive no-ops, and the call still counts as one
 * draw call, exactly as a direct c_cd_disc call would. */
void mg_cd_draw(const mg_cd_state *s, lk_ccanvas *cv, int cx, int cy, int r);

/* 1 while the driver would emit on draw, else 0 (NULL is 0). A host uses this
 * to skip its own wash/layer work for a parked or never-armed face without
 * duplicating the enable rule. */
int mg_cd_enabled(const mg_cd_state *s);

#endif /* MORPHO_MG_CD_EFFECT_H */
