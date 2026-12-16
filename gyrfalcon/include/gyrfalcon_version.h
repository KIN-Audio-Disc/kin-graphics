/* gyrfalcon_version.h — the single source of truth for the library version.
 *
 * CMakeLists.txt reads these three numbers and passes them to
 * project(... VERSION ...), so the build system cannot disagree with this
 * header. See docs/VERSIONING.md for the bump rules: a change that moves a
 * committed golden hash is at minimum a minor bump.
 *
 * Keep this header freestanding: severity must be usable from a -nostdlib
 * wasm32 translation unit, so it declares only macros.
 */
#ifndef GYRFALCON_VERSION_H
#define GYRFALCON_VERSION_H

#define GYRFALCON_VERSION_MAJOR 0
#define GYRFALCON_VERSION_MINOR 13
#define GYRFALCON_VERSION_PATCH 0

/* String form, for logs and debug records. Keep in sync with the numbers
 * above; the Arachnid debug engine reports it verbatim. */
#define GYRFALCON_VERSION_STRING "0.13.0"

#endif /* GYRFALCON_VERSION_H */
