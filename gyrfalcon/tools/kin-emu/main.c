/* main.c — kin-emu, the gyrfalcon frame dumper (native). Renders one committed
 * colour scene and prints it as ANSI half-blocks or writes an RGB222 PNG so a
 * human can look at the rasteriser output. The C test runner never writes
 * files; only this tool does, and only where the caller asks.
 *
 * Colour only: the 1-bit mono path this tool used to drive is retired. */
#include <stdio.h>
#include <string.h>

#include "dump.h"
#include "gyrfalcon_color.h"
#include "scenes_color.h"

static uint8_t g_cwork[LK_COLOR_WORK_BYTES];
static uint8_t g_cfb[LK_COLOR_FB_BYTES];

static void usage(void) {
  printf("usage: kin-emu --scene NAME [--ansi] [--out FILE.png]\n");
  printf("       kin-emu --list\n\ncolour scenes (240x240 RGB222, ch*85 PNG):\n");
  for (int i = 0; i < scene_color_total; i++)
    printf("  %s\n", scene_color_names[i]);
}

int main(int argc, char **argv) {
  const char *scene = "home";
  const char *out = NULL;
  int ansi = 0;
  int want_list = 0;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
      scene = argv[++i];
    } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
      out = argv[++i];
    } else if (strcmp(argv[i], "--ansi") == 0) {
      ansi = 1;
    } else if (strcmp(argv[i], "--list") == 0) {
      want_list = 1;
    } else {
      fprintf(stderr, "kin-emu: unknown argument '%s'\n", argv[i]);
      usage();
      return 2;
    }
  }

  if (want_list || argc == 1) {
    usage();
    return 0;
  }

  int rc = 0;
  int cidx = scene_color_index(scene);
  gfx_stats stats;
  uint64_t h;
  if (cidx < 0) {
    fprintf(stderr, "kin-emu: unknown scene '%s'\n", scene);
    usage();
    return 2;
  }
  scene_color_render(cidx, g_cwork, g_cfb, &stats);
  h = gfx_hash_frame(g_cfb, LK_COLOR_FB_BYTES);
  if (out != NULL) {
    if (dump_png_color(out, g_cfb, LK_COLOR_W, LK_COLOR_H, LK_COLOR_STRIDE) !=
        0) {
      fprintf(stderr, "kin-emu: failed to write %s\n", out);
      rc = 1;
    } else {
      printf("wrote %s (%dx%d RGB222) frame=0x%016llx\n", out, LK_COLOR_W,
             LK_COLOR_H, (unsigned long long)h);
    }
  }
  if (ansi || out == NULL)
    dump_ansi_color(g_cfb, LK_COLOR_W, LK_COLOR_H, LK_COLOR_STRIDE);
  return rc;
}
