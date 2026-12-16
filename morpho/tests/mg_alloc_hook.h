/**
 * @file mg_alloc_hook.h
 * @brief Counting allocator for morpho's "no heap in the effect path" gate.
 *
 * docs/MORPHO_ARCHITECTURE.md and AGENTS.md §2 claim the effect path is
 * allocation-free. A grep can check the source text; this turns the heap half
 * into a gate. mg_alloc_hook.c counts every malloc/calloc/realloc/free the
 * process makes, and test_cd_no_alloc.c asserts the count is zero across a full
 * driver script (init, config, preset_apply, tick, draw).
 *
 * One mechanism: strong malloc/calloc/realloc/free definitions in the test
 * binary, forwarding to the real allocator (malloc zones on Apple, __libc_* on
 * glibc). The library is linked STATICALLY, so its calls resolve to these
 * definitions at link time. mg_alloc_hook_mechanism() reports which one is live
 * and the test prints it, because a broken hook would make a zero count prove
 * nothing.
 *
 * Adapted from nautilus/tests/nt_alloc_hook.h — a separate copy on purpose: a
 * test helper is not part of any engine's public surface, so morpho does not
 * link nautilus (or gyrfalcon's tests) to borrow one.
 *
 * The counter is a plain global: the test is single-threaded by design.
 */

#ifndef MORPHO_TEST_MG_ALLOC_HOOK_H
#define MORPHO_TEST_MG_ALLOC_HOOK_H

#include <stddef.h>

/* Which mechanism is compiled in, for the transcript. */
const char *mg_alloc_hook_mechanism(void);

/* 1 = the mechanism is available on this platform/libc; 0 = the test must
 * SKIP loudly rather than pass vacuously. */
int mg_alloc_hook_available(void);

/* Install the hook (idempotent). */
void mg_alloc_hook_install(void);

/* Counting gate: allocations are only counted while enabled, so the test can
 * ignore the harness's own noise. */
void mg_alloc_hook_enable(int on);
int mg_alloc_hook_enabled(void);

/* Reset the counters (and the byte accounting). */
void mg_alloc_hook_reset(void);

/* Counts accumulated while enabled. */
size_t mg_alloc_hook_allocs(void); /* malloc + calloc + realloc calls */
size_t mg_alloc_hook_frees(void);
size_t mg_alloc_hook_live(void);       /* allocs - frees */
size_t mg_alloc_hook_bytes_live(void); /* net bytes still held */

#endif /* MORPHO_TEST_MG_ALLOC_HOOK_H */
