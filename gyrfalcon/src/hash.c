/* hash.c — FNV-1a 64 over the packed framebuffer in memory order (D5).
 * FNV-1a processes one byte at a time, so the digest is byte-order-
 * independent: identical byte streams hash identically on every host. */
#include "gyrfalcon.h"

uint64_t gfx_hash_frame(const uint8_t *fb, size_t nbytes) {
  uint64_t h = 14695981039346656037ULL;
  for (size_t i = 0; i < nbytes; i++) {
    h ^= (uint64_t)fb[i];
    h *= 1099511628211ULL;
  }
  return h;
}
