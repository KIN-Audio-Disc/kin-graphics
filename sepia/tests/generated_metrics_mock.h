/* generated_metrics_mock.h — the shape fontbake emits, in miniature.
 *
 * It carries data only when the canonical ABI or the legacy NO_TYPES opt-out
 * has already declared the typedefs. Including it after <sepia/sepia.h>
 * must therefore compile with no duplicate type definitions.
 */
#ifndef SEPIA_TEST_GENERATED_METRICS_H
#define SEPIA_TEST_GENERATED_METRICS_H

#include <stdint.h>

#if !defined(SEPIA_METRICS_NO_TYPES) && !defined(SEPIA_METRICS_ABI_H)
#error "include <sepia/sepia_metrics.h> first, or define SEPIA_METRICS_NO_TYPES"
#endif

static const sepia_glyph_t sepia_mock_glyphs[2] = {
    {0x0041u, 500, 0, -250, 0, 0, 8, 8, 1u, 1u, 0u},
    {0x0042u, 500, 0, -250, 8, 0, 8, 8, 7u, 1u, 0u}};
static const sepia_kern_t sepia_mock_kerns[1] = {{0x0041u, 0x0042u, -12}};
static const sepia_font_t sepia_mock_face = {
    sepia_mock_glyphs, sepia_mock_kerns, 2u, 1u, 1000, 958, -242, 0,
    1024, 32, {0, 0, 0}};

#endif /* SEPIA_TEST_GENERATED_METRICS_H */
