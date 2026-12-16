# sepia — the MSDF font runtime (and, separately, the host font baker).
#
# One CMake root => one compile_commands.json. The runtime is freestanding:
# integer-only, no heap, no float, no libm and no consumer knowledge. A
# consumer (leafOS) compiles these same two TUs into its own core; nothing here
# links back to it. The host baker is a Python tool with its own gate.
cmake_minimum_required(VERSION 3.24)

# The version authority is the header, never a literal here (docs/VERSIONING.md).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/sepia/sepia_version.h" SEPIA_VERSION_H)
foreach(_part MAJOR MINOR PATCH)
  string(REGEX MATCH "#define SEPIA_VERSION_${_part} +([0-9]+)" _m "${SEPIA_VERSION_H}")
  set(SEPIA_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
project(sepia VERSION ${SEPIA_VERSION_MAJOR}.${SEPIA_VERSION_MINOR}.${SEPIA_VERSION_PATCH}
        LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Werror -ffreestanding -fno-builtin
                    -Werror=float-conversion)

option(SEPIA_SANITIZE "Enable ASan + UBSan on host builds" OFF)
if(SEPIA_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                      -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(sepia STATIC
  src/sepia_atlas.c
  src/sepia_raster.c)
target_include_directories(sepia PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)

# The convention and why the default is ON live in docs/TEST_SUITES.md.
option(SEPIA_BUILD_TESTS "Build CTest suite" ON)
if(SEPIA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
