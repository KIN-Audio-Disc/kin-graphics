/* morpho_version.h — the single source of truth for morpho's version.
 *
 * CMakeLists.txt reads these three numbers and passes them to
 * project(... VERSION ...), so the build system cannot disagree with this
 * header. See docs/VERSIONING.md for the bump rules.
 *
 * Keep this header freestanding: it declares only macros, so a -nostdlib
 * translation unit can include it (same rule as gyrfalcon_version.h).
 */
#ifndef MORPHO_VERSION_H
#define MORPHO_VERSION_H

#define MORPHO_VERSION_MAJOR 0
#define MORPHO_VERSION_MINOR 1
#define MORPHO_VERSION_PATCH 0

/* String form, for logs and debug records. Keep in sync with the numbers
 * above (a test asserts the two agree; see tests/test_cd_effect.c). */
#define MORPHO_VERSION_STRING "0.1.0"

#endif /* MORPHO_VERSION_H */
