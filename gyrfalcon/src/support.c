/* support.c — clang emits mem* calls for aggregate init / struct copies even
 * under -ffreestanding, and the wasm32 link (S3) uses -nostdlib, so the module
 * must provide them itself. Native builds use libc and need nothing here.
 *
 * DEFERRAL NOTE (SMOKE VERIFIED 2026-10-09, log under
 * docs/archive/evidence-2026-10-09/): the `__wasm__` block below is dead on
 * every native build and has no native coverage — it cannot even be
 * compile-checked natively by mistake, because forcing `__wasm__` in a
 * test-only TU would redefine libc symbols (memcpy/...) and collide at
 * link time, and wiring a compile-only smoke target would touch
 * CMakeLists.txt (outside this change's contract). Coverage for this block
 * belongs to the wasm configuration: configure with
 * cmake/wasm32-toolchain.cmake (GYRFALCON_WASM=ON) and link the module — that
 * build fails without these symbols. VERIFIED: configured with the committed
 * toolchain file and linked a -nostdlib wasm module calling the colour API —
 * the link FAILS
 * without this TU (undefined memcpy/memmove/memset/memcmp) and SUCCEEDS
 * with it (all four defined in-module; smoke entry points exported).
 * Compiler note: Apple clang 17 answers `No available targets are
 * compatible with triple "wasm32"`, so the smoke used the only
 * wasm-capable clang on the machine (the emscripten-bundled clang 24
 * `wasm32-clang`) with the toolchain file's flags unchanged. Do not delete
 * this block as "dead code" on native-only evidence. */
#if defined(__wasm__)

#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n) {
  unsigned char *d = (unsigned char *)dst;
  const unsigned char *s = (const unsigned char *)src;
  for (size_t i = 0; i < n; i++)
    d[i] = s[i];
  return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
  unsigned char *d = (unsigned char *)dst;
  const unsigned char *s = (const unsigned char *)src;
  if (d < s) {
    for (size_t i = 0; i < n; i++)
      d[i] = s[i];
  } else {
    for (size_t i = n; i > 0; i--)
      d[i - 1] = s[i - 1];
  }
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  unsigned char *d = (unsigned char *)dst;
  for (size_t i = 0; i < n; i++)
    d[i] = (unsigned char)c;
  return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = (const unsigned char *)a;
  const unsigned char *y = (const unsigned char *)b;
  for (size_t i = 0; i < n; i++) {
    if (x[i] != y[i])
      return x[i] < y[i] ? -1 : 1;
  }
  return 0;
}

#endif /* __wasm__ */
