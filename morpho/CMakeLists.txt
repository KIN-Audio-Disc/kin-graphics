cmake_minimum_required(VERSION 3.24)

# ── Version ──────────────────────────────────────────────────────────────
# Read from include/morpho/morpho_version.h, never restated here: the header is
# authoritative and the build system cannot disagree with it.
# docs/VERSIONING.md.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/morpho/morpho_version.h" MORPHO_VERSION_H)
foreach(_part MAJOR MINOR PATCH)
  string(REGEX MATCH "#define MORPHO_VERSION_${_part} +([0-9]+)" _m "${MORPHO_VERSION_H}")
  set(MORPHO_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
project(morpho VERSION ${MORPHO_VERSION_MAJOR}.${MORPHO_VERSION_MINOR}.${MORPHO_VERSION_PATCH} LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Options ──────────────────────────────────────────────────────────────
# Switchable so a cross configure never links a host-only binary; default ON.
# The convention (and why) lives in ONE place: docs/TEST_SUITES.md.
option(MORPHO_BUILD_TESTS "Build CTest suite" ON)
option(MORPHO_SANITIZE "Enable ASan + UBSan on host builds" OFF)

# Effects are integer-only by charter (docs/MORPHO_ARCHITECTURE.md): no float,
# no libm, no heap. -ffreestanding/-fno-builtin keep a host libc call or a
# compiler-generated float helper from sneaking in, and the same flags the
# gyrfalcon library builds with mean morpho's arithmetic is compiled under the
# same rules as the primitives it feeds.
add_compile_options(-Wall -Wextra -Werror -ffreestanding -fno-builtin -Werror=float-conversion)

if(MORPHO_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                      -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# ── Library ──────────────────────────────────────────────────────────────
add_library(morpho src/mg_cd_effect.c)

# Split include dirs: the build tree keeps the source path (tests and any
# add_subdirectory consumer), the exported package gets a prefix-relative path
# so an installed tree is relocatable. Docs/PACKAGING.md. The headers include
# each other by bare name inside include/morpho/, so a consumer spells
# #include <morpho/morpho.h>.
target_include_directories(morpho PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)

# ── gyrfalcon dependency ─────────────────────────────────────────────────
# morpho is a driver over gyrfalcon primitives, so gyrfalcon is a hard,
# public dependency (its headers are in morpho's public header). Two paths,
# one cache variable:
#
#   default  — the sibling checkout: add_subdirectory(MORPHO_GYRFALCON_DIR),
#              nothing installed, the exact tree next door gets built.
#   empty    — -DMORPHO_GYRFALCON_DIR= makes it find_package(gyrfalcon),
#              i.e. an installed prefix (docs/PACKAGING.md).
#
# EXCLUDE_FROM_ALL is deliberately NOT used: it would keep the dependency's
# own test executables out of ALL while still registering their CTest entries,
# so `ctest --test-dir build/host-debug` would report seven "Not Run" failures.
# The honest choice is to build them and let them run: morpho's suite then
# starts with the seven gyrfalcon gates it depends on (README: "the vendored
# dependency proves itself first"), and a red one is a real signal about the
# pin, not noise. A caller that wants the dependency's gates out of morpho's
# count sets -DGYRFALCON_BUILD_TESTS=OFF (docs/TEST_SUITES.md): the option
# removes them from registration and from ALL, which is the honest knob
# EXCLUDE_FROM_ALL is not. The cost of the default is that a vendored build
# also compiles gyrfalcon's hosted tooling (golden runner, kin-emu, bench) and
# registers its install rules, so `cmake --install` from a vendored configure
# installs both packages
# into the prefix — which is what a relocatable morpho package needs anyway,
# since its Config.cmake find_dependency(gyrfalcon) has to resolve. A
# `-DMORPHO_GYRFALCON_DIR=` configure (installed prefix) has none of this.
#
# The link is split by generator expression so the build tree names the target
# while the installed export names the imported one, resolved by the package
# config's find_dependency(gyrfalcon) below.
set(MORPHO_GYRFALCON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../gyrfalcon" CACHE PATH
    "gyrfalcon checkout to build as a dependency; empty => find_package(gyrfalcon)")
if(MORPHO_GYRFALCON_DIR)
  if(NOT EXISTS "${MORPHO_GYRFALCON_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
      "MORPHO_GYRFALCON_DIR='${MORPHO_GYRFALCON_DIR}' has no CMakeLists.txt. "
      "Point it at a gyrfalcon checkout, or configure with "
      "-DMORPHO_GYRFALCON_DIR= to use an installed gyrfalcon package.")
  endif()
  # A consumer may already have descended into gyrfalcon itself (leafos does,
  # for the same checkout). Do not add it twice: a second add_subdirectory
  # would try to create `gyrfalcon_wasm`/`gyrfalcon` a second time, which is a
  # hard configure error. Both names are checked because a wasm configure
  # creates the OBJECT target instead of the archive.
  if(NOT TARGET gyrfalcon AND NOT TARGET gyrfalcon_wasm)
    add_subdirectory("${MORPHO_GYRFALCON_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/gyrfalcon")
  endif()
  target_link_libraries(morpho PUBLIC
    $<BUILD_INTERFACE:gyrfalcon>
    $<INSTALL_INTERFACE:gyrfalcon::gyrfalcon>)
else()
  find_package(gyrfalcon REQUIRED)
  target_link_libraries(morpho PUBLIC gyrfalcon::gyrfalcon)
endif()

if(MORPHO_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# ── Install / CMake package ──────────────────────────────────────────────
# find_package(morpho) + morpho::morpho. Only the static archive and the
# public headers under include/morpho/ ship; tests/ and cmake/ never do.
#
# morpho has an external dependency, so — unlike gyrfalcon and nautilus, whose
# export file IS the package config — its config is a wrapper that resolves
# gyrfalcon first and then includes the generated targets file.
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS morpho
  EXPORT morphoTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(DIRECTORY include/morpho DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT morphoTargets
  FILE morphoTargets.cmake
  NAMESPACE morpho::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/morpho)

configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/morphoConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/morphoConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/morpho)

# Version comes from include/morpho/morpho_version.h via project(VERSION)
# above; no literal is restated here. docs/VERSIONING.md.
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/morphoConfigVersion.cmake"
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)

install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/morphoConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/morphoConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/morpho)
