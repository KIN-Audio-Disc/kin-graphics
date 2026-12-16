# Morpho — effects that expand to gyrfalcon primitive ops

Morpho is the **effects tier** named in `docs/OS_MODEL.md` §2. An effect here is
not a rasteriser and not a wire op: it is a small deterministic driver that holds
per-frame state, does the arithmetic that turns a tick index and a configuration
into arguments, and then emits **existing gyrfalcon primitives**.

The genus is the iridescent morpho butterfly — structural colour, which is what
the CD's diffraction *is*: no pigment, only geometry and light. The effect that
opened the tier is exactly that surface.

```
morpho/
  include/morpho/   public headers (umbrella, version, mg_cd_effect)
  src/              implementations (C11, integer only, no heap)
  tests/            CTest suite (contract gate + allocation gate)
  cmake/            package-config template
  docs/             tier contract (MORPHO_ARCHITECTURE.md) + effect contracts
```

## Members

| Effect | Emits | Status |
|---|---|---|
| CD face driver (`mg_cd_effect.h`) | one `c_cd_disc` per frame | implemented, 2 tests (`morpho-cd-effect-contract`, `morpho-cd-no-alloc`) |

## The contract, in one table

| Concern | Owner |
|---|---|
| Per-frame state, preset tuples, phase lock, tick advance | **morpho** (this repo, this library) |
| Per-pixel maths: Stam projection, Bruton bands, tent envelope, dome Fresnel, groove hash, zone fill | **gyrfalcon** `c_cd_disc` (`gyrfalcon/src/cd_plate.c`) |
| BAM16 sine/cosine | **gyrfalcon** `lk_bam_sincos` (`gyrfalcon/src/cd_spectrum.c`) |
| Frame writer / quantise / dirty lines | **gyrfalcon** (`c_quantize_*`) and the host |
| Panel size, face geometry, layer order, wash, blend | **the consumer** — never morpho |

Full reasoning in [`docs/MORPHO_ARCHITECTURE.md`](docs/MORPHO_ARCHITECTURE.md);
the CD face's own parameter contract is [`docs/CD_EFFECT.md`](docs/CD_EFFECT.md).

## Non-negotiables

- **Integer only.** No `float`/`double`, no libm, in `src/` or `include/`. The
  build passes `-ffreestanding -fno-builtin -Werror=float-conversion`, the same
  discipline gyrfalcon builds under, so a compiler-generated float helper or a
  host libc call cannot slip in unnoticed.
- **No heap, no mutable globals, no RNG, no wall clock.** State is a struct the
  caller owns (`mg_cd_state`) and may place in its arena or copy. Two states in
  one process cannot interfere, because there is no file-scope state at all.
  `morpho-cd-no-alloc` proves the zero-allocation half with a counting allocator.
- **Deterministic in the tick index.** `(config, tick count)` is the frame:
  the same numbers draw the same bytes on every host, twice in a row.
- **Never a second pixel implementation.** An effect that needs pixels asks
  gyrfalcon for a primitive; if no primitive exists, the primitive is gyrfalcon's
  to add, not morpho's to copy into a driver.
- **No panel knowledge.** Geometry is a call argument (or the consumer's), never
  a compiled-in 240×240 or a 120,120,119.

## Build and test

```sh
cd morpho
cmake --preset host-debug            # Debug + ASan/UBSan
cmake --build build/host-debug -j 8
ctest --test-dir build/host-debug
```

`host-release` is the same tree without sanitizers. Asserts stay live in *both*:
`tests/CMakeLists.txt` compiles the suite with `-UNDEBUG`, because a Release
build that compiles every `assert()` away is a green run that measured nothing.

The suite starts with the **gyrfalcon** gates in a vendored build (see below),
not a hand-picked subset: the dependency proves itself on the same sources
before the effect built on it reports pass.

## Dependency: gyrfalcon

morpho is a driver over gyrfalcon primitives and its public header includes
`gyrfalcon_color.h`, so gyrfalcon is a public dependency. One cache variable
selects how it is found:

```sh
# 1. VENDORED (the default): the sibling checkout next door
cmake --preset host-debug              # MORPHO_GYRFALCON_DIR=../gyrfalcon
cmake --preset host-debug -DMORPHO_GYRFALCON_DIR=/path/to/gyrfalcon

# 2. INSTALLED PACKAGE: empty value => find_package(gyrfalcon)
cmake -S . -B build/pkg -G Ninja -DMORPHO_GYRFALCON_DIR= \
      -DCMAKE_PREFIX_PATH=/opt/kin
```

A vendored configure calls `add_subdirectory(MORPHO_GYRFALCON_DIR)`, which means
gyrfalcon's own test executables build and its gates join this project's CTest
run, and that `cmake --install` from this tree installs **both** packages into
the prefix. Neither is a side effect to hide: a relocatable `morpho` package
needs an installed `gyrfalcon` for its `morphoConfig.cmake` to resolve. A
`-DMORPHO_GYRFALCON_DIR=` configure has none of it, and is how you consume the
library you did not vendor.

`MORPHO_GYRFALCON_DIR` pointing at a directory with no `CMakeLists.txt`, or an
empty value with no `gyrfalcon` package on the prefix path, is a **configure
error** — the library never guesses a source tree by accident.

## Install / `find_package`

```sh
cd ../gyrfalcon && cmake --preset host-release && cmake --build build/host-release
cmake --install build/host-release --prefix /opt/kin
cd ../morpho  && cmake --preset host-release && cmake --build build/host-release
cmake --install build/host-release --prefix /opt/kin
```

```cmake
find_package(morpho 0.1 REQUIRED)     # resolves gyrfalcon via find_dependency
target_link_libraries(app PRIVATE morpho::morpho)
```

```c
#include <morpho/morpho.h>            /* or <morpho/mg_cd_effect.h> */
```

Installed layout (`GNUInstallDirs`, relocatable — no absolute source paths):

```
<prefix>/include/morpho/morpho.h
<prefix>/include/morpho/morpho_version.h
<prefix>/include/morpho/mg_cd_effect.h
<prefix>/lib/libmorpho.a
<prefix>/lib/cmake/morpho/morphoConfig.cmake
<prefix>/lib/cmake/morpho/morphoConfigVersion.cmake
<prefix>/lib/cmake/morpho/morphoTargets.cmake
```

Unlike gyrfalcon and nautilus, whose export file *is* the package config, morpho
ships a wrapper config: it must `find_dependency(gyrfalcon)` first or
`morpho::morpho` would carry an unresolved imported target.

## Version

`include/morpho/morpho_version.h` is the single source; `CMakeLists.txt` reads it
into `project(VERSION ...)` and the test suite asserts the string matches the
numbers. Current: **0.1.0**. Rules: `docs/VERSIONING.md` (a changed `step_bam`
for a pinned preset, a changed lock-step result, or a changed draw argument order
is at least a minor bump — consumers pin this against committed goldens).
