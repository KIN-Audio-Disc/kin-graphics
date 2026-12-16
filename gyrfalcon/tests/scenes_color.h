/* scenes_color.h — the colour golden-scene registry (KIN_SPEC O14).
 *
 * A scene is a pure function of the panel geometry: no RNG, no clock, no file
 * input, so its RGB222 hash is stable across runs and hosts (determinism
 * rules, AGENTS.md §2). Both the golden runner (tests/test_color.c) and the
 * frame dumper (tools/kin-emu) drive the same registry.
 *
 * Colour-only by construction: the retired 1-bit scenes and their 128x128
 * header are gone.
 */
#ifndef GYRFALCON_SCENES_COLOR_H
#define GYRFALCON_SCENES_COLOR_H

#include "gyrfalcon_color.h"

/* Registry, index-aligned: names[i] renders through scene_color_fns[i]. */
extern const char *const scene_color_names[];
extern const int scene_color_total;

/* Zero `work` + `fb`, init a canvas on them, draw scene `idx`, quantise, and
 * fill `stats` (may be NULL). Out-of-range `idx` renders an empty frame. */
void scene_color_render(int idx, uint8_t *work, uint8_t *fb, gfx_stats *stats);

/* Same render, also copying the final canvas record (clip stack cleared, so
 * only the dirty bitmap/rect, gfx_ops and touched_pixels are meaningful) into
 * `out` when it is non-NULL. The golden runner uses it to prove the public
 * c_dirty_lines/c_dirty_rect accessors agree with the printed cost record. */
void scene_color_render_state(int idx, uint8_t *work, uint8_t *fb,
                              gfx_stats *stats, lk_ccanvas *out);

/* Index of a scene by name, or -1. */
int scene_color_index(const char *name);

/* Frozen wire `dither` flag the registry passes for scene `idx` (0 for an
 * out-of-range index). It is inert; exported so the packer tests can call
 * c_quantize_to with the same flag and compare against the committed frame. */
int scene_color_dither_at(int idx);

/* The canonical de-welded render: zero `work`, init a canvas with NO packed
 * framebuffer (fb == NULL), draw scene `idx`, and copy the canvas record to
 * `out` when it is non-NULL. No frame writer runs — the caller packs with
 * c_quantize_to. Proves a canvas needs no permanent packed buffer to render. */
void scene_color_draw_nofb(int idx, uint8_t *work, lk_ccanvas *out);

#endif /* GYRFALCON_SCENES_COLOR_H */
