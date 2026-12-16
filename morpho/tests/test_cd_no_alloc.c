/*
 * test_cd_no_alloc — the runtime half of the "no heap in the effect path"
 * claim.
 *
 * docs/MORPHO_ARCHITECTURE.md and AGENTS.md §2 say the effect path is
 * allocation-free: the driver owns a fixed state struct, the primitive owns a
 * caller-supplied canvas, and nothing in between calls an allocator. A grep can
 * check the source text; this executes it. mg_alloc_hook.c interposes a
 * counting allocator and this test asserts:
 *
 *   1. the hook is LIVE — a deliberate malloc(16) inside the gated window is
 *      counted exactly once. Without it a broken hook would make the zero count
 *      below vacuous;
 *   2. a full driver script — init, config, all four presets, the lock-step
 *      math, thousands of ticks, draws at several radii, the no-op radii, the
 *      parked path — allocates ZERO times.
 *
 * Nothing is printed inside the gated window: printf itself allocates, and a
 * false positive that has to be explained away is worse than no gate.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "morpho/morpho.h"

#include "mg_alloc_hook.h"

/* Static canvases: the buffers are the caller's, as the effect contract says.
 * They are set up before the gated window so the gate measures the driver. */
static uint8_t g_work[LK_COLOR_WORK_BYTES];
static uint8_t g_fb[LK_COLOR_FB_BYTES];

#define TICKS 4000

int main(void)
{
	lk_ccanvas c;
	mg_cd_state s, parked;
	size_t allocs, probe_allocs;
	int32_t steps[4];
	uint64_t hashes[4];
	int i;

	printf("test_cd_no_alloc (morpho %s):\n", MORPHO_VERSION_STRING);

	if (!mg_alloc_hook_available()) {
		printf("MORPHO_ALLOC_GATE_SKIPPED: %s\n",
		       mg_alloc_hook_mechanism());
		return 77; /* CTest SKIP_RETURN_CODE */
	}
	mg_alloc_hook_install();
	printf("  allocator hook: %s\n", mg_alloc_hook_mechanism());

	/* ── Positive control: the hook must see a deliberate allocation ── */
	mg_alloc_hook_enable(1);
	mg_alloc_hook_reset();
	{
		void *probe = malloc(16);
		/* The sink is volatile so an optimising build cannot delete the
		 * unused malloc/free pair and turn this into a false failure. */
		static void *volatile sink;

		sink = probe;
		if (sink)
			((volatile unsigned char *)sink)[0] = 0xA5;
		free(probe);
	}
	probe_allocs = mg_alloc_hook_allocs();
	mg_alloc_hook_enable(0);
	if (probe_allocs != 1) {
		printf("  FAILED: malloc(16) inside the gated window counted %zu "
		       "allocation(s), expected 1 — the hook is not intercepting, "
		       "so a zero count below would prove nothing\n",
		       probe_allocs);
		return 1;
	}
	printf("  positive control: malloc(16) counted %zu allocation\n",
	       probe_allocs);

	/* ── Gated run: a whole driver script ───────────────────────────── */
	c_init(&c, g_work, g_fb, LK_COLOR_W, LK_COLOR_H);
	mg_cd_init(&s);
	mg_cd_init(&parked);

	mg_alloc_hook_enable(1);
	mg_alloc_hook_reset();

	/* The lock math, including the refusal and clamp edges. */
	steps[0] = mg_cd_lock_step(3600, 60, 0);
	steps[1] = mg_cd_lock_step(3600, 60, 13107);
	steps[2] = mg_cd_lock_step(3600, 60, -26214);
	steps[3] = mg_cd_lock_step(0, 60, 999999);

	/* Every preset armed, ticked and drawn. */
	for (int id = 0; id < MG_CD_PRESET_COUNT; id++) {
		const mg_cd_motion *m = mg_cd_preset(id);

		mg_cd_preset_apply(&s, m, MG_CD_GAIN_DEFAULT, MG_CD_FLAGS_DEFAULT,
		                   MG_CD_SEED_DEFAULT);
		for (i = 0; i < 64; i++)
			mg_cd_tick(&s);
		mg_cd_draw(&s, &c, 120, 120, 119);
		/* Geometry the library must not assume, plus the no-op radii. */
		mg_cd_draw(&s, &c, 120, 120, 60);
		mg_cd_draw(&s, &c, 60, 60, 8);
		mg_cd_draw(&s, &c, 120, 120, 7);
		mg_cd_draw(&s, &c, 120, 120, 129);
		hashes[id] = gfx_hash_frame(g_work, LK_COLOR_WORK_BYTES);
	}

	/* The long spin: thousands of ticks plus draws, and the parked path. */
	mg_cd_config(&s, 1, 1820, 8192, 128, 0x1B, 7);
	for (i = 0; i < TICKS; i++) {
		mg_cd_tick(&s);
		if ((i & 63) == 0)
			mg_cd_draw(&s, &c, 120, 120, 108);
	}
	mg_cd_config(&parked, 0, 0, 0, 0, 0, 0);
	mg_cd_draw(&parked, &c, 120, 120, 119);
	mg_cd_draw(&s, &c, 120, 120, 16);

	allocs = mg_alloc_hook_allocs();
	mg_alloc_hook_enable(0);

	if (allocs != 0) {
		printf("  FAILED: a %d-tick driver script allocated %zu time(s) "
		       "(%zu byte(s) still live) — the effect path must be "
		       "heap-free\n",
		       TICKS, allocs, mg_alloc_hook_bytes_live());
		return 1;
	}
	printf("  %d ticks, %d presets, 6 draw geometries: %zu allocation(s)\n",
	       TICKS, MG_CD_PRESET_COUNT, allocs);

	/* Shape, asserted outside the gated window: the script ran on a live
	 * driver, not on an inert one. */
	assert(steps[0] == 65536);
	assert(steps[1] == 65667);
	assert(steps[2] == 64487);
	assert(steps[3] == 0);
	assert(s.phase_bam != 0u);
	assert(mg_cd_enabled(&s) == 1);
	assert(mg_cd_enabled(&parked) == 0);
	assert(hashes[MG_CD_HOVER] != 0u);
	/* HOVER (whole-turn step) and SHOWCASE (parked) must not be the same
	 * frame as a spinning preset: the script really exercised the face. */
	assert(hashes[MG_CD_DRIFT] != hashes[MG_CD_SHOWCASE]);

	printf("MORPHO_ALLOC_GATE_OK mechanism=\"%s\" cd_allocs=0\n",
	       mg_alloc_hook_mechanism());
	printf("  All passed.\n");
	return 0;
}
