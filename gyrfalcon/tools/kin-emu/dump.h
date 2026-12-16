/* dump.h — dependency-free PNG (24-bit truecolour) and ANSI half-block writers
 * so a 240x240 colour frame is lookable with no browser and no third-party
 * code. Native tool only. */
#ifndef GYRFALCON_KIN_EMU_DUMP_H
#define GYRFALCON_KIN_EMU_DUMP_H

#include <stddef.h>
#include <stdint.h>

/* Write a 24-bit truecolour PNG from an RGB222 framebuffer (one byte per
 * pixel, low 6 bits `rrggbb`): each 2-bit channel maps back with ch*85
 * (0/85/170/255). Bayer ordered dither lives in the frame itself (the
 * quantise stage) — the dump never dithers. Returns 0 on success. */
int dump_png_color(const char *path, const uint8_t *fb, int w, int h,
                   int stride);

/* Print an RGB222 frame to stdout using U+2580 (upper half block) + 24-bit
 * colour, channels expanded with ch*85. */
void dump_ansi_color(const uint8_t *fb, int w, int h, int stride);

#endif /* GYRFALCON_KIN_EMU_DUMP_H */
