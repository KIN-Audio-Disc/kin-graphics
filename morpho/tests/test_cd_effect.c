/* test_cd_effect.c — the CD face effect's contract gate.
 *
 * Every claim in include/morpho/mg_cd_effect.h that an outside caller can
 * observe, in the order the header makes it:
 *
 *  1. the umbrella header and version macros agree (docs/VERSIONING.md: one
 *     source, and the string matches the numbers);
 *  2. the three lock-step values pinned by the shipped pin manifest — HOVER
 *     65536, DRIFT 65667, REVERSE 64487 — are bit-exact, plus the refusal
 *     cases (rpm <= 0, eye_hz <= 0, the 28800 rpm ceiling) and the slow-crawl
 *     pass-through;
 *  3. the +/-3% capture window: an exhaustive sweep brackets the threshold and
 *     proves the accept/reject predicate matches `diff*100 <= 3*locked` for
 *     every rpm in the window, with the nearest representable pair on either
 *     side called out;
 *  4. the cubic detune: +/-65536 clamps, the pinned DRIFT/REVERSE throws, and
 *     detune is ignored outside capture;
 *  5. the preset tuples, ids, and NULL for an unknown id;
 *  6. mg_cd_init and mg_cd_config's clamps (gain 0..255, light >= 0 then masked
 *     to 16 bits, flags/seed masked to 8 bits, enable to 0/1);
 *  7. mg_cd_preset_apply: a running tuple arms step + key light, SHOWCASE parks
 *     the face (disabled, emits nothing), NULL is a no-op;
 *  8. mg_cd_tick: advance only while enabled, phase masked to 16 bits by the
 *     draw, and a defined 32-bit wrap (never a signed overflow);
 *  9. mg_cd_draw is EXACTLY one c_cd_disc call: same work buffer, same touched
 *     count, gfx_ops == 1, at any centre/radius, with the documented no-op
 *     radii behaving as the primitive itself does;
 * 10. determinism and state isolation: the whole-turn identity (the hover
 *     theorem), and two states in one process that do not interfere.
 *
 * And the point of all of it: this is a driver, so "the driver adds nothing" is
 * measured — every draw case is compared against a direct c_cd_disc call with
 * the arguments the driver claims to pass, not against a remembered hash.
 *
 * Hosted test code (stdio allowed here and nowhere in src/). Integer only, no
 * heap, no RNG, no clock: a failure is a property failure.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "morpho/morpho.h"

/* Two canvas buffer pairs, so a draw can be compared against a reference call
 * without re-using (and so without accidentally resetting) the other one. */
static uint8_t g_work_a[LK_COLOR_WORK_BYTES];
static uint8_t g_fb_a[LK_COLOR_FB_BYTES];
static uint8_t g_work_b[LK_COLOR_WORK_BYTES];
static uint8_t g_fb_b[LK_COLOR_FB_BYTES];

/* Face geometry used by most cases. It is a TEST constant, not a library one:
 * morpho has no face geometry, which section 9 also exercises at other radii. */
#define CX 120
#define CY 120
#define R 119

static void fresh(lk_ccanvas *c, uint8_t *work, uint8_t *fb) {
  for (int i = 0; i < LK_COLOR_WORK_BYTES; i++)
    work[i] = 0;
  for (int i = 0; i < LK_COLOR_FB_BYTES; i++)
    fb[i] = 0;
  c_init(c, work, fb, LK_COLOR_W, LK_COLOR_H);
}

static void fresh_a(lk_ccanvas *c) { fresh(c, g_work_a, g_fb_a); }
static void fresh_b(lk_ccanvas *c) { fresh(c, g_work_b, g_fb_b); }

static uint64_t hash_a(void) {
  return gfx_hash_frame(g_work_a, LK_COLOR_WORK_BYTES);
}

static uint64_t hash_b(void) {
  return gfx_hash_frame(g_work_b, LK_COLOR_WORK_BYTES);
}

/* Hash of an all-zero work buffer: the "nothing was drawn" reference. */
static uint64_t hash_blank(void) {
  static uint8_t blank[LK_COLOR_WORK_BYTES];

  return gfx_hash_frame(blank, LK_COLOR_WORK_BYTES);
}

/* Reference arm: the primitive called directly with the arguments the driver
 * claims to pass. A driver that clamps, rounds or reorders anything shows up
 * as a hash/touched mismatch here. */
static uint64_t ref_draw(int cx, int cy, int r, int phase_bam, int light_bam,
                         int gain, int flags, int seed, int *touched) {
  lk_ccanvas c;

  fresh_b(&c);
  c_cd_disc(&c, cx, cy, r, phase_bam, light_bam, gain, flags, seed);
  *touched = c.touched_pixels;
  return hash_b();
}

int main(void) {
  lk_ccanvas c;

  printf("test_cd_effect (morpho %s):\n", MORPHO_VERSION_STRING);

  /* ── 1. Umbrella header + version single source ─────────────────────── */
  {
    assert(MORPHO_VERSION_MAJOR == 0);
    assert(MORPHO_VERSION_MINOR == 1);
    assert(MORPHO_VERSION_PATCH == 0);
    assert(strcmp(MORPHO_VERSION_STRING, "0.1.0") == 0);
    printf("  1. umbrella + version: %d.%d.%d\n", MORPHO_VERSION_MAJOR,
           MORPHO_VERSION_MINOR, MORPHO_VERSION_PATCH);
  }

  /* ── 2. Pinned lock-step values ─────────────────────────────────────── */
  {
    /* "HOVER captures k=1", DRIFT and REVERSE carry the pinned throws. These
     * three numbers are published in the shipped pin manifest: they are
     * contract, and a re-derivation that differs is a wrong port. */
    assert(mg_cd_lock_step(3600, 60, 0) == 65536);
    assert(mg_cd_lock_step(3600, 60, 13107) == 65667);
    assert(mg_cd_lock_step(3600, 60, -26214) == 64487);

    /* A dead rig and a zero/negative eye rate step nothing (0, never a wrap
     * of the negative division). */
    assert(mg_cd_lock_step(0, 60, 0) == 0);
    assert(mg_cd_lock_step(-3600, 60, 0) == 0);
    assert(mg_cd_lock_step(3600, 0, 0) == 0);
    assert(mg_cd_lock_step(3600, -60, 0) == 0);

    /* A slow crawl has no whole multiple to capture: the raw advance passes
     * through untouched, detune or not. */
    assert(mg_cd_lock_step(100, 60, 0) == 1820);
    assert(mg_cd_lock_step(100, 60, 13107) == 1820);
    assert(mg_cd_lock_step(100, 60, -26214) == 1820);

    /* k = 2 captures too: 7200 rpm is exactly two revs per tick. */
    assert(mg_cd_lock_step(7200, 60, 0) == 131072);

    /* The rpm ceiling is a clamp, never a wrap: rpm*65536 stays inside int32
     * (28800*65536 < 2^31), and anything above it steps identically. */
    assert(mg_cd_lock_step(28800, 60, 0) == 524288);
    assert(mg_cd_lock_step(40000, 60, 0) == 524288);
    assert(mg_cd_lock_step(2000000, 60, 0) == 524288);
    printf("  2. lock step: hover 65536, drift 65667, reverse 64487\n");
  }

  /* ── 3. The +/-3% capture window, inclusive ─────────────────────────── */
  {
    int captured = 0, raw = 0;

    /* Exhaustive bracket: for every rpm in a window around the k=1 capture,
     * recompute the contract independently and require the driver to agree.
     * The predicate is stated exactly as the header does
     * (`diff*100 <= MG_CD_LOCK_PCT*locked_step`), so an off-by-one in the
     * comparison — or a `<` where the contract says `<=` — fails here. */
    for (int rpm = 3000; rpm <= 4500; rpm++) {
      int32_t rev = (int32_t)(((int32_t)rpm * 65536) / (60 * 60));
      int32_t k = (rev + 32768) >> 16;
      int32_t locked, diff, expect;

      assert(k >= 1);
      locked = k * 65536;
      diff = rev - locked;
      if (diff < 0)
        diff = -diff;
      if (diff * 100 <= MG_CD_LOCK_PCT * locked) {
        expect = locked;
        captured++;
      } else {
        expect = rev;
        raw++;
      }
      assert(mg_cd_lock_step(rpm, 60, 0) == expect);
    }
    /* The sweep ran over a live boundary, not one side of it. */
    assert(captured > 0);
    assert(raw > 0);

    /* The nearest representable pair on either side of the threshold at k=1.
     * The boundary sits at 3% of 65536 = 1966.08, and a diff is an integer, so
     * exact equality is unreachable for k < 25 (whose cutoff, 49152, exceeds
     * the 32768 maximum a rounded k can leave). What is observable is the last
     * accept and the first reject, 8 integer-percent-units apart:
     *   rpm 3708 -> rev 67502, diff 1966: 196600 <= 196608  => captured
     *   rpm 3709 -> rev 67520, diff 1984: 198400 >  196608  => raw */
    assert((int32_t)(((int32_t)3708 * 65536) / 3600) == 67502);
    assert((int32_t)(((int32_t)3709 * 65536) / 3600) == 67520);
    assert(1966 * 100 <= MG_CD_LOCK_PCT * 65536);
    assert(1984 * 100 > MG_CD_LOCK_PCT * 65536);
    assert(mg_cd_lock_step(3708, 60, 0) == 65536); /* inside: snapped */
    assert(mg_cd_lock_step(3709, 60, 0) == 67520); /* outside: raw */
    printf("  3. capture window: %d captured / %d raw over rpm 3000..4500\n",
           captured, raw);
  }

  /* ── 4. Cubic detune, clamped ──────────────────────────────────────── */
  {
    /* detune_q16 is clamped to +/-65536 before the cube, so an absurd throw
     * lands on the full-deflection step (+/-0.25 rev/tick = +/-16384 BAM16). */
    assert(mg_cd_lock_step(3600, 60, 65536) == 81920);
    assert(mg_cd_lock_step(3600, 60, -65536) == 49152);
    assert(mg_cd_lock_step(3600, 60, 999999) == 81920);
    assert(mg_cd_lock_step(3600, 60, -999999) == 49152);
    /* Cubic, not linear: half deflection is one eighth of the throw. */
    assert(mg_cd_lock_step(3600, 60, 32768) == 65536 + 2048);
    assert(mg_cd_lock_step(3600, 60, -32768) == 65536 - 2048);
    printf("  4. detune: +/-65536 -> 81920/49152, clamp holds\n");
  }

  /* ── 5. Preset tuples ──────────────────────────────────────────────── */
  {
    const mg_cd_motion *m;

    assert(MG_CD_PRESET_COUNT == 4);
    assert(MG_CD_HOVER == 0 && MG_CD_DRIFT == 1 && MG_CD_REVERSE == 2 &&
           MG_CD_SHOWCASE == 3);

    m = mg_cd_preset(MG_CD_HOVER);
    assert(m == &MG_CD_PRESET_HOVER);
    assert(m->rpm == 3600 && m->eye_hz == 60 && m->detune_q16 == 0);
    m = mg_cd_preset(MG_CD_DRIFT);
    assert(m->rpm == 3600 && m->eye_hz == 60 && m->detune_q16 == 13107);
    m = mg_cd_preset(MG_CD_REVERSE);
    assert(m->rpm == 3600 && m->eye_hz == 60 && m->detune_q16 == -26214);
    m = mg_cd_preset(MG_CD_SHOWCASE);
    assert(m->rpm == 0 && m->eye_hz == 60 && m->detune_q16 == 0);

    /* An unknown id is NULL, never a silent fallback to HOVER. */
    assert(mg_cd_preset(-1) == 0);
    assert(mg_cd_preset(4) == 0);
    assert(mg_cd_preset(0x7FFF) == 0);
    printf("  5. presets: 4 tuples, unknown id -> NULL\n");
  }

  /* ── 6. init + config clamps ───────────────────────────────────────── */
  {
    mg_cd_state s;

    mg_cd_init(&s);
    assert(s.phase_bam == 0 && s.step_bam == 0 && s.light_bam == 0);
    assert(s.enable == 0 && s.gain == 0 && s.flags == 0 && s.seed == 0);
    assert(mg_cd_enabled(&s) == 0);

    mg_cd_config(&s, 1, 1820, 8192, 128, MG_CD_FLAGS_DEFAULT,
                 MG_CD_SEED_DEFAULT);
    assert(s.enable == 1 && mg_cd_enabled(&s) == 1);
    assert(s.step_bam == 1820 && s.light_bam == 8192 && s.gain == 128);
    assert(s.flags == 0x17 && s.seed == 42);

    /* gain is clamped to 0..255, not masked or truncated. */
    mg_cd_config(&s, 1, 0, 0, 300, 0, 0);
    assert(s.gain == 255);
    mg_cd_config(&s, 1, 0, 0, -5, 0, 0);
    assert(s.gain == 0);

    /* light_bam is clamped to >= 0 first, then masked to 16 bits. */
    mg_cd_config(&s, 1, 0, -1, 0, 0, 0);
    assert(s.light_bam == 0);
    mg_cd_config(&s, 1, 0, 70000, 0, 0, 0);
    assert(s.light_bam == (uint16_t)(70000 & 0xFFFF)); /* 4464 */

    /* flags and seed are masked to 8 bits (a 9-bit flags write is truncated,
     * never rejected: c_cd_disc's own rule). */
    mg_cd_config(&s, 1, 0, 0, 0, 0x1FF, 300);
    assert(s.flags == 0xFF);
    assert(s.seed == 44);
    mg_cd_config(&s, 1, 0, 0, 0, 0, -1);
    assert(s.seed == 255);

    /* enable is a boolean, and a negative step_bam passes through (a reversing
     * disc is a legal step, not a config error). */
    mg_cd_config(&s, 7, -26214, 0, 0, 0, 0);
    assert(s.enable == 1 && s.step_bam == -26214);
    mg_cd_config(&s, 0, 0, 0, 0, 0, 0);
    assert(s.enable == 0 && mg_cd_enabled(&s) == 0);

    /* Re-config keeps the disc where it is: phase is state, config is look. */
    s.phase_bam = 12345;
    mg_cd_config(&s, 1, 99, 1, 2, 3, 4);
    assert(s.phase_bam == 12345);

    /* NULL state is a no-op everywhere, never a crash. */
    mg_cd_init(0);
    mg_cd_config(0, 1, 1, 1, 1, 1, 1);
    mg_cd_tick(0);
    mg_cd_preset_apply(0, &MG_CD_PRESET_HOVER, 128, 0x17, 42);
    assert(mg_cd_enabled(0) == 0);
    printf("  6. init/config clamps: gain 0..255, light 0..65535, "
           "flags/seed 8 bits\n");
  }

  /* ── 7. preset_apply ───────────────────────────────────────────────── */
  {
    mg_cd_state s;

    mg_cd_init(&s);
    mg_cd_preset_apply(&s, &MG_CD_PRESET_HOVER, MG_CD_GAIN_DEFAULT,
                       MG_CD_FLAGS_DEFAULT, MG_CD_SEED_DEFAULT);
    assert(s.enable == 1);
    assert(s.step_bam == 65536);
    assert(s.light_bam == MG_CD_LIGHT_DEFAULT);
    assert(s.light_bam == 8192);
    assert(s.gain == 128 && s.flags == 0x17 && s.seed == 42);

    mg_cd_preset_apply(&s, &MG_CD_PRESET_DRIFT, 128, 0x17, 42);
    assert(s.enable == 1 && s.step_bam == 65667);
    mg_cd_preset_apply(&s, &MG_CD_PRESET_REVERSE, 128, 0x17, 42);
    assert(s.enable == 1 && s.step_bam == 64487);

    /* The gain/flags/seed a caller passes are the caller's: a preset is
     * motion, not look. */
    mg_cd_preset_apply(&s, &MG_CD_PRESET_DRIFT, 77, 0x1B, 9);
    assert(s.gain == 77 && s.flags == 0x1B && s.seed == 9);

    /* SHOWCASE parks the face: disabled, step 0, light 0, phase untouched, and
     * draw emits nothing at all — not even an op. */
    s.phase_bam = 4321;
    mg_cd_preset_apply(&s, &MG_CD_PRESET_SHOWCASE, 128, 0x17, 42);
    assert(s.enable == 0 && mg_cd_enabled(&s) == 0);
    assert(s.step_bam == 0 && s.light_bam == 0);
    assert(s.phase_bam == 4321);
    assert(s.gain == 128 && s.flags == 0x17 && s.seed == 42);

    fresh_a(&c);
    mg_cd_draw(&s, &c, CX, CY, R);
    assert(c.touched_pixels == 0);
    assert(c.gfx_ops == 0);
    assert(hash_a() == hash_blank());

    /* NULL tuple is a no-op (never a park, never a HOVER fallback). */
    mg_cd_init(&s);
    mg_cd_config(&s, 1, 1820, 8192, 128, 0x17, 42);
    mg_cd_preset_apply(&s, 0, 128, 0x17, 42);
    assert(s.enable == 1 && s.step_bam == 1820);
    printf("  7. preset_apply: HOVER/DRIFT/REVERSE arm, SHOWCASE parks\n");
  }

  /* ── 8. tick: advance, mask, defined wrap ──────────────────────────── */
  {
    mg_cd_state s;
    int i;

    /* Disabled: no advance. */
    mg_cd_init(&s);
    mg_cd_config(&s, 0, 1820, 8192, 128, 0x17, 42);
    mg_cd_tick(&s);
    assert(s.phase_bam == 0);

    /* Enabled: exactly one step per tick, and the draw sees the low 16 bits.
     * 36 ticks of 1820 is 65520, just short of a turn; the 37th crosses it and
     * the masked phase is 67340 mod 65536 = 1804. */
    mg_cd_config(&s, 1, 1820, 8192, 128, 0x17, 42);
    for (i = 0; i < 36; i++)
      mg_cd_tick(&s);
    assert(s.phase_bam == 65520u);
    mg_cd_tick(&s);
    assert(s.phase_bam == 67340u);
    assert((s.phase_bam & 0xFFFFu) == 1804u);

    /* Many ticks: the masked phase is (n*step) mod 65536 by construction. */
    mg_cd_init(&s);
    mg_cd_config(&s, 1, 1820, 8192, 128, 0x17, 42);
    for (i = 0; i < 10000; i++)
      mg_cd_tick(&s);
    assert((s.phase_bam & 0xFFFFu) == ((uint32_t)(10000u * 1820u) & 0xFFFFu));

    /* A negative (backward) step is the two's-complement advance. */
    mg_cd_init(&s);
    mg_cd_config(&s, 1, -26214, 8192, 128, 0x17, 42);
    mg_cd_tick(&s);
    assert((s.phase_bam & 0xFFFFu) == ((uint32_t)-26214 & 0xFFFFu));

    /* The 32-bit accumulator wraps as defined unsigned arithmetic, so a host
     * left running for days cannot hit signed-overflow UB. Four 2^30 steps
     * land exactly on 0. */
    mg_cd_init(&s);
    mg_cd_config(&s, 1, 0x40000000, 8192, 128, 0x17, 42);
    for (i = 0; i < 4; i++)
      mg_cd_tick(&s);
    assert(s.phase_bam == 0u);
    printf("  8. tick: 10000 advances mask to 16 bits, 2^32 wrap defined\n");
  }

  /* ── 9. draw == exactly one c_cd_disc ──────────────────────────────── */
  {
    mg_cd_state s;
    uint64_t got, ref;
    int ref_touched;

    mg_cd_init(&s);
    mg_cd_config(&s, 1, 1820, 8192, 128, 0x17, 42);
    mg_cd_tick(&s);
    mg_cd_tick(&s);

    /* The face, at the panel-ish geometry the consumer uses. */
    fresh_a(&c);
    mg_cd_draw(&s, &c, CX, CY, R);
    got = hash_a();
    ref = ref_draw(CX, CY, R, (int)(s.phase_bam & 0xFFFFu), 8192, 128, 0x17, 42,
                   &ref_touched);
    assert(got == ref);
    assert(c.touched_pixels == ref_touched);
    assert(c.touched_pixels > 40000); /* a real face, not a speck */
    assert(c.gfx_ops == 1);           /* one call, not a primitive per zone */

    /* The phase the primitive receives is phase & 0xFFFF, so a state that has
     * accumulated a whole extra turn draws identically. */
    {
      mg_cd_state t;

      mg_cd_init(&t);
      mg_cd_config(&t, 1, 12345, 8192, 128, 0x17, 42);
      t.phase_bam = 65536u + 12345u; /* one turn + the same residue */
      fresh_a(&c);
      mg_cd_draw(&t, &c, CX, CY, R);
      got = hash_a();
      ref = ref_draw(CX, CY, R, 12345, 8192, 128, 0x17, 42, &ref_touched);
      assert(got == ref);
    }

    /* Geometry is a draw argument, not state: any radius and centre the
     * primitive accepts must come out identical to the direct call. */
    {
      static const struct {
        int cx, cy, r;
      } geo[] = { { 120, 120, 60 },  { 120, 120, 108 }, { 120, 120, 128 },
                  { 60, 60, 40 },    { 0, 0, 8 },       { 180, 180, 16 } };

      for (unsigned i = 0; i < sizeof geo / sizeof geo[0]; i++) {
        fresh_a(&c);
        mg_cd_draw(&s, &c, geo[i].cx, geo[i].cy, geo[i].r);
        got = hash_a();
        ref = ref_draw(geo[i].cx, geo[i].cy, geo[i].r,
                       (int)(s.phase_bam & 0xFFFFu), 8192, 128, 0x17, 42,
                       &ref_touched);
        assert(got == ref);
        assert(c.touched_pixels == ref_touched);
      }
    }

    /* Radii outside the primitive's documented 8..128 window. This is
     * c_cd_disc's rule ("Radii below 8 or above 128 no-op"), and morpho passes
     * `r` through untouched — so the measurement is: nothing plotted, one draw
     * call still counted, work buffer untouched. */
    {
      static const int bad[] = { 7, 0, -5, 129, 1000 };

      for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fresh_a(&c);
        mg_cd_draw(&s, &c, CX, CY, bad[i]);
        got = hash_a();
        ref = ref_draw(CX, CY, bad[i], (int)(s.phase_bam & 0xFFFFu), 8192, 128,
                       0x17, 42, &ref_touched);
        assert(ref_touched == 0); /* the primitive's own no-op */
        assert(c.touched_pixels == 0);
        assert(c.gfx_ops == 1);   /* a no-op draw is still one op */
        assert(got == ref);
      }
      /* ...and the work buffer really was untouched: hash of zeros. */
      assert(hash_a() == hash_blank());
    }

    /* The clamped config values are the ones the primitive receives: gain 300
     * becomes 255 in the draw, seed -1 becomes 255, light wraps to 16 bits. */
    {
      mg_cd_state t;

      mg_cd_init(&t);
      mg_cd_config(&t, 1, 0, 70000, 300, 0x1FF, -1);
      fresh_a(&c);
      mg_cd_draw(&t, &c, CX, CY, R);
      got = hash_a();
      ref = ref_draw(CX, CY, R, 0, 4464, 255, 0xFF, 255, &ref_touched);
      assert(got == ref);
      assert(c.touched_pixels == ref_touched);
    }

    /* Disabled and NULL inputs emit nothing and count no op. */
    {
      mg_cd_state t;

      mg_cd_init(&t);
      fresh_a(&c);
      mg_cd_draw(&t, &c, CX, CY, R);
      assert(c.touched_pixels == 0 && c.gfx_ops == 0);
      mg_cd_draw(0, &c, CX, CY, R);
      assert(c.gfx_ops == 0);
      mg_cd_config(&t, 1, 0, 8192, 128, 0x17, 42);
      mg_cd_draw(&t, 0, CX, CY, R); /* NULL canvas: no crash, no op */
      assert(c.gfx_ops == 0);
    }

    /* Determinism: the same (config, tick count) twice is byte-identical. */
    {
      uint64_t h1, h2;

      fresh_a(&c);
      mg_cd_draw(&s, &c, CX, CY, R);
      h1 = hash_a();
      fresh_a(&c);
      mg_cd_draw(&s, &c, CX, CY, R);
      h2 = hash_a();
      assert(h1 == h2);
    }
    printf("  9. draw: one c_cd_disc at 6 geometries, no-op radii pass "
           "through\n");
  }

  /* ── 10. Whole-turn identity + state isolation ─────────────────────── */
  {
    mg_cd_state a, b;
    uint64_t ha, hb;
    int ref_touched;

    /* The hover theorem: a step of exactly one turn is the identity rotation,
     * so a phase-locked k=1 capture renders byte-identical to a parked disc.
     * This is the property that makes HOVER "freeze" and not merely "spin
     * fast". */
    mg_cd_init(&a);
    mg_cd_config(&a, 1, 65536, 8192, 128, 0x17, 42);
    mg_cd_init(&b);
    mg_cd_config(&b, 1, 0, 8192, 128, 0x17, 42);
    for (int i = 0; i < 10; i++) {
      mg_cd_tick(&a);
      mg_cd_tick(&b);
    }
    assert((a.phase_bam & 0xFFFFu) == 0u);
    fresh_a(&c);
    mg_cd_draw(&a, &c, CX, CY, R);
    ha = hash_a();
    ref_draw(CX, CY, R, 0, 8192, 128, 0x17, 42, &ref_touched);
    hb = hash_b();
    assert(ha == hb);
    assert(ha != 0u);

    /* Two states in one process: a running DRIFT and a parked face, ticked in
     * lockstep. Neither touches the other's state, and each draws what it
     * would have drawn alone. */
    mg_cd_init(&a);
    mg_cd_preset_apply(&a, &MG_CD_PRESET_DRIFT, 128, 0x17, 42);
    mg_cd_init(&b);
    mg_cd_config(&b, 1, 0, 8192, 128, 0x17, 42);
    for (int i = 0; i < 20; i++) {
      mg_cd_tick(&a);
      mg_cd_tick(&b);
    }
    assert(a.phase_bam == (uint32_t)(20u * 65667u));
    assert(b.phase_bam == 0u);

    fresh_a(&c);
    mg_cd_draw(&a, &c, CX, CY, R);
    ha = hash_a();
    ref_draw(CX, CY, R, (int)(a.phase_bam & 0xFFFFu), 8192, 128, 0x17, 42,
             &ref_touched);
    assert(ha == hash_b());
    fresh_a(&c);
    mg_cd_draw(&b, &c, CX, CY, R);
    hb = hash_a();
    ref_draw(CX, CY, R, 0, 8192, 128, 0x17, 42, &ref_touched);
    assert(hb == hash_b());
    assert(ha != hb); /* a moving face and a parked one are not the same frame */

    /* Re-initialising one state leaves the other alone. */
    mg_cd_init(&a);
    assert(a.phase_bam == 0u && a.enable == 0);
    assert(b.enable == 1 && b.light_bam == 8192 && b.seed == 42);
    printf(" 10. whole-turn identity holds; two states do not interfere\n");
  }

  printf("  All passed.\n");
  return 0;
}
