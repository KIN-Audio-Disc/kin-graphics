# wasm32-toolchain.cmake — raw clang --target=wasm32 -nostdlib (no emscripten).
#
# No malloc in the core => a fixed-memory module with no allocator; emscripten
# links libc + allocator + JS glue, which is the wrong direction. This file only
# defines how to configure; the module link and its entry points belong to the
# consuming platform build, which consumes gyrfalcon's objects.
#
# Usage — gyrfalcon root:
#   cmake -S . -B build/wasm -DCMAKE_TOOLCHAIN_FILE=cmake/wasm32-toolchain.cmake \
#         -DGYRFALCON_WASM=ON \
#         -DCMAKE_C_COMPILER=/opt/homebrew/bin/wasm32-clang
# Usage — a platform root that pulls gyrfalcon in via add_subdirectory
# (read-only), same flags plus its own -D..._WASM=ON knobs.
#
# Compiler override (proven 2026-10-09, log: docs/archive/evidence-2026-10-09/):
# the default below stays raw `clang`, but Apple clang 17 answers `No available
# targets are compatible with triple "wasm32"`, so the wasm build MUST pass
# -DCMAKE_C_COMPILER=/opt/homebrew/bin/wasm32-clang (the emscripten-bundled
# clang 24, Target: wasm32). Flags are unchanged.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR wasm32)

if(NOT CMAKE_C_COMPILER)
  set(CMAKE_C_COMPILER clang)
endif()
set(CMAKE_C_COMPILER_TARGET wasm32)

# -nostdlib means the try-compile link would fail; build a static library only.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_C_FLAGS_INIT "-nostdlib -ffreestanding -fno-builtin -fvisibility=hidden -mbulk-memory")
