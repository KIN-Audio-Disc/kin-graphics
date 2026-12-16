/* sepia_version.h — the single version authority for the Sepia runtime.
 *
 * CMake reads the three numeric macros and passes them to project(... VERSION
 * ...); the string is a derived log view. The first implementation version is
 * 0.1.0: new public API, no consumer had linked a Sepia runtime before this
 * release, and no previously shipped byte output exists to break.
 */
#ifndef SEPIA_VERSION_H
#define SEPIA_VERSION_H

#define SEPIA_VERSION_MAJOR 0
#define SEPIA_VERSION_MINOR 1
#define SEPIA_VERSION_PATCH 0

#define SEPIA_VERSION_STRING "0.1.0"

#endif /* SEPIA_VERSION_H */
