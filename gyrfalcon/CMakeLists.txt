# gyrfalcon — the freestanding colour rasteriser for the V1 round panel.
#
# Gyrfalcon draws the LS012B7DD06 (240x240, RGB 2-2-2, 6-bit parallel bus):
# RGB888 working buffer, composited in integer, quantised once per frame to
# RGB222/RGB565 with one blue-noise tile policy. Hosted tooling (tests,
# kin-emu) never ships; the
# wasm32 configuration builds objects only.
#
# One CMake root => one compile_commands.json. The native build needs only
# cmake + clang; the wasm32 build is a separate configuration using
# cmake/wasm32-toolchain.cmake.
cmake_minimum_required(VERSION 3.20)

# Prefer clang when present (on macOS `cc` already is clang). A toolchain file
# sets CMAKE_C_COMPILER before this point, so the wasm path is untouched.
if(NOT DEFINED CMAKE_C_COMPILER)
  find_program(GYRFALCON_CLANG clang)
  if(GYRFALCON_CLANG)
    set(CMAKE_C_COMPILER "${GYRFALCON_CLANG}" CACHE FILEPATH "C compiler" FORCE)
  endif()
endif()

# Version: read from the header, never restated here. docs/VERSIONING.md.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon_version.h" GYRFALCON_VERSION_H)
foreach(_part MAJOR MINOR PATCH)
  string(REGEX MATCH "#define GYRFALCON_VERSION_${_part} +([0-9]+)" _m "${GYRFALCON_VERSION_H}")
  set(GYRFALCON_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
project(gyrfalcon VERSION ${GYRFALCON_VERSION_MAJOR}.${GYRFALCON_VERSION_MINOR}.${GYRFALCON_VERSION_PATCH} LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(GYRFALCON_WASM "Select the wasm32 target (configure with the committed toolchain file)" OFF)

# Freestanding, no float (guarded by -Werror=float-conversion), warnings are
# errors.
add_compile_options(-Wall -Wextra -Werror -ffreestanding -fno-builtin -Werror=float-conversion)

# Host sanitizers (never under the wasm toolchain, which has no runtime).
option(GYRFALCON_SANITIZE "Enable ASan + UBSan on host builds" OFF)
if(GYRFALCON_SANITIZE AND NOT GYRFALCON_WASM)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                      -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# Switchable so a cross configure never links a host-only binary; default ON.
# The convention (and why) lives in ONE place: docs/TEST_SUITES.md.
option(GYRFALCON_BUILD_TESTS "Build host test, bench and preview targets" ON)

# The colour engine and nothing else. `support.c` supplies mem*/ for the
# -nostdlib wasm link; `bam.c` is the shared BAM16 sine table; `csupport.c` is
# the clip test + frame-cost fabric. `ops_wire.c`/`ops_exec.c` are the KDP v2 op
# stream (ops-out); `ops/generated/ops_emit.c` is its generated emitter half.
set(GYRFALCON_SOURCES
  src/bam.c
  src/cblit.c
  src/ccanvas.c
  src/cd_plate.c
  src/cd_spectrum.c
  src/cpaint.c
  src/csupport.c
  src/clip.c
  src/ctext.c
  src/font_6x8.c
  src/hash.c
  src/image_draw.c
  src/ops_exec.c
  src/ops_wire.c
  src/pstate.c
  src/prims_disc.c
  src/prims_ellipse.c
  src/prims_curve.c
  src/prims_line.c
  src/prims_gradient.c
  src/prims_poly.c
  src/prims_rect.c
  src/prims_ring.c
  src/prims_round_rect.c
  src/prims_shape.c
  src/prims_tri.c
  src/res_msdf.c
  src/text_msdf.c
  src/rgb222.c
  src/res_store.c
  src/sprite.c
  src/support.c
  src/xform.c
  ops/generated/ops_emit.c
  # Sepia's MSDF runtime is compiled into this same archive from this lane:
  # the native text verb needs its Q8/Q16 sampler and its 14 B/12 B ABIs.
  # No third-party dependency, heap, float or host replay is introduced.
  ../sepia/src/sepia_atlas.c
  ../sepia/src/sepia_raster.c
)

if(GYRFALCON_WASM)
  # OBJECT, not STATIC: this toolchain's llvm-ar cannot index wasm objects, so
  # a static archive here is an empty table of contents. The final --no-entry
  # module link consumes objects directly. No hosted executable builds under
  # this configuration — the toolchain sets global -nostdlib with no sysroot.
  add_library(gyrfalcon_wasm OBJECT ${GYRFALCON_SOURCES})
  target_include_directories(gyrfalcon_wasm PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/ops/generated"
    "${CMAKE_CURRENT_SOURCE_DIR}/../sepia/include")
  message(STATUS "GYRFALCON_WASM=ON — configure with -DCMAKE_TOOLCHAIN_FILE=cmake/wasm32-toolchain.cmake")
else()
  add_library(gyrfalcon STATIC ${GYRFALCON_SOURCES})
  # Split include dirs: the build tree keeps the source path (tests, kin-emu and
  # any add_subdirectory consumer), the exported package gets a relative prefix
  # path so an installed tree is relocatable. docs/PACKAGING.md.
  # `ops/generated` is part of the public surface because gyrfalcon_ops.h
  # includes the generated wire constants and emit declarations from it.
  target_include_directories(gyrfalcon PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/ops/generated>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../sepia/include>
    $<INSTALL_INTERFACE:include>
  )

  if(GYRFALCON_BUILD_TESTS)
    # Golden-frame runner (raw RGB222 FNV-1a + two-buffer determinism + gates).
    add_executable(gyrfalcon-color-tests tests/test_color.c tests/scenes_color.c)
    target_include_directories(gyrfalcon-color-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(gyrfalcon-color-tests PRIVATE gyrfalcon)

    # PNG / ANSI dumper so a frame is lookable.
    add_executable(kin-emu tools/kin-emu/main.c tools/kin-emu/dump.c tests/scenes_color.c)
    target_include_directories(kin-emu PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/kin-emu"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(kin-emu PRIVATE gyrfalcon)

    # Non-gating hot-path benchmark: prints the measured table, never asserts and
    # is deliberately NOT registered with CTest (wall-clock is not a gate).
    add_executable(gyrfalcon-bench tools/bench/main.c tests/scenes_color.c)
    target_include_directories(gyrfalcon-bench PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(gyrfalcon-bench PRIVATE gyrfalcon)

    enable_testing()
    add_test(NAME colour-goldens COMMAND gyrfalcon-color-tests)

    # ── Per-property gates ────────────────────────────────────────────────────
    # `colour-goldens` is one entry that renders every scene and pins the hashes;
    # a red run there says "a byte moved", not which documented property broke.
    # Each entry below is one claim from README.md / docs/DISPLAY.md /
    # docs/GYRFALCON_*.md, with its assertions quoting the claim. Separate
    # executables, so a failure names the property (CTest reports the NAME).
    function(gyrfalcon_gate gate_target gate_source gate_name)
      add_executable(${gate_target} tests/${gate_source})
      target_include_directories(${gate_target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests")
      target_link_libraries(${gate_target} PRIVATE gyrfalcon)
      add_test(NAME ${gate_name} COMMAND ${gate_target})
    endfunction()

    # DISPLAY.md §8.1 radius/coverage numbers, ring/disc relation, rim clipping,
    # gap-freeness, arc sweep geometry, and the work-buffer aperture invariant.
    gyrfalcon_gate(gyrfalcon-geometry-tests test_geometry.c geometry-conventions)
    # The one per-op seam between the decoder and a pixel backend: an explicit
    # backend is called and can delegate; the default entries stay reference.
    gyrfalcon_gate(gyrfalcon-backend-tests test_backend.c backend-seam)
    # Composite-then-quantise (DISPLAY.md §1/§8.1, GYRFALCON_MERGE.md §3), the
    # single-writer rule, source-over arithmetic, c_clear, the paint vocabulary
    # and the gradient/pattern formulas.
    gyrfalcon_gate(gyrfalcon-compositing-tests test_compositing.c
                   compositing-and-packings)
    # c_blit's 1/2/4-bpp MSB-first decoder (4-bpp was untested per
    # GYRFALCON_COLOUR_REFACTOR.md §1.2) and c_text against font_6x8 bit-for-bit.
    gyrfalcon_gate(gyrfalcon-blit-text-tests test_blit_text.c blit-and-text)
    # include/gyrfalcon.h's shared surface: lk_bam_sincos, the BAM16 table, the
    # FNV-1a hasher, the gfxi_* seams and c_cd_disc's clamp/decode contract.
    gyrfalcon_gate(gyrfalcon-seams-tests test_seams.c shared-surface-seams)
    # c_triangle's top-left rule (a tiled quad has no seam and no double
    # composite, either winding order), the degenerate cases, and
    # c_round_rect's true-corner claim (the corner is the c_disc predicate, so
    # it clips a pixel a plain rect draws and the r = 0 fold matches c_rect).
    gyrfalcon_gate(gyrfalcon-prims-tests test_prims.c prim-coverage)
    # The pen and the bounded state stack: fill state changes a following draw,
    # stroke state changes what ring/arc paint, push/modify/pop restores the
    # frame byte-for-byte, an unbalanced push is unwound and counted, a ninth
    # push is refused without moving a pixel, a stroking op with no stroke
    # draws nothing and is counted, ring-with-stroke is byte-identical to
    # c_ring called directly, and the same op sequence hashes the same twice.
    # Claims: ops/ops.json push/pop/fill/no_fill/stroke/no_stroke/ring/arc,
    # gyrfalcon_color.h "The pen" / c_state_push, gyrfalcon.h GFX_STATE_MAX.
    gyrfalcon_gate(gyrfalcon-state-tests test_state.c state-pen-and-stack)
    # The ellipse (wire opcode 77) as the FIRST draw that consumes the pen's
    # FILL, and the parity requirement that keeps ONE circle rule in the
    # rasteriser: rx == ry is byte-identical to c_disc at r = 1, 2, 37 and 120
    # (work buffers compared, not just hashes); the 1-px-axis extremes carry
    # golden hashes and an exact 83-pixel count; a zero axis draws nothing; a
    # frame with no_fill skips and NAMES the op with no pixel moved; and the
    # same op sequence twice hashes the same twice. Claims: ops/ops.json
    # ellipse/no_fill/fill, gyrfalcon_color.h c_ellipse.
    gyrfalcon_gate(gyrfalcon-ellipse-tests test_ellipse.c
                   ellipse-fill-and-disc-parity)
    # The polygon (wire opcode 78) as ONE vertex-blob draw that reuses the
    # engine's ONE coverage rule instead of founding a second one: a 3-vertex
    # polygon is byte-identical to c_triangle in every vertex order, a convex
    # quad is byte-identical to the two c_triangle calls that split it along a
    # diagonal (no seam, no pixel composited twice, checked with a half-alpha
    # ink), a CONCAVE polygon is correct where a fan from vertex 0 paints the
    # notch, the non-zero winding rule is pinned where it differs from
    # even-odd, and the op consumes the pen's FILL (no_fill = counted, named, no
    # pixel). Claims: ops/ops.json polygon/no_fill/fill, gyrfalcon_color.h
    # c_polygon, prims_tri.c's top-left rule.
    gyrfalcon_gate(gyrfalcon-polygon-tests test_polygon.c
                   polygon-scanline-fill)
    # The curve (wire opcode 79) as a TESSELLATOR that fills through the polygon
    # rather than a second rasteriser: the same control points twice give the
    # same vertex sequence byte for byte, a control polygon that is a straight
    # line flattens to exactly its two endpoints (byte-identical fill to the
    # polygon of those endpoints, which catches a tessellator that wanders), a
    # tightly curved bezier's drawn polyline stays within the row's stated
    # tol + 1 px of the TRUE curve computed by the test's own exact rational
    # evaluation, the vertex cap refuses an emission WHOLE instead of
    # truncating it, fill off draws nothing and is counted and named, and the
    # frame hash is stable twice over. Claims: ops/ops.json curve/no_fill/fill,
    # gyrfalcon_color.h's curve block (the flatness metric and the integer
    # domain), prims_curve.c.
    gyrfalcon_gate(gyrfalcon-curve-tests test_curve.c curve-tessellation)
    # The transform stage (wire opcodes 67/68): the matrix moves the VERTICES of
    # the vertex-defined primitives and nothing else, and the gate's whole point
    # is the identity row — every primitive that takes the mapping AND one that
    # refuses must be BYTE-IDENTICAL with an identity matrix pushed and with no
    # transform at all, so the stage costs nothing when it is not used. Then a
    # translation equals drawing at the pre-translated vertices (line, triangle,
    # polygon, several offsets, including a fractional 16.16 one), a 90-degree
    # rotation equals the pre-rotated vertices EXACTLY and an arbitrary angle
    # equals the vertices the stated rounding rule produces with a proved <= 0.5
    # px bound, a balanced push/modify/pop equals no transform at all, a singular
    # matrix draws nothing and is counted and named, and every extent-defined
    # primitive under a non-identity matrix is a counted, NAMED refusal. Claims:
    # ops/ops.json transform/transform_reset, gyrfalcon.h lk_xform (the rounding
    # rule), gyrfalcon_color.h c_xform.
    gyrfalcon_gate(gyrfalcon-xform-tests test_xform.c transform-vertex-mapping)

    # The pen's ALPHA (wire opcode 80) and the two pen-driven shapes (81/82),
    # split into two entries because they are two claims: `pen-alpha-state` is
    # that the pen can paint anything but opaque at all, `pen-draw-rect-and-disc`
    # is that the rect and the disc join the shapes it reaches.
    #
    # pen-alpha-state: the default 255 is a no-op (a frame with the op is
    # byte-identical to one without it, so the default costs nothing), the alpha
    # reaches BOTH halves of the pen (ring/arc for stroke, ellipse/polygon/curve
    # for fill) and every pen-consuming draw reads it through ONE path at 128,
    # a ring at 128 is byte-identical to the same ring drawn with
    # lk_cpaint_solid at 128 (the case leafOS actually needs, proved against the
    # OLD path), push/modify/pop restores it, an alpha op enables NOTHING (a
    # ring after no_stroke + pen_alpha draws nothing, counted and named), alpha 0
    # is legal state and not a refusal, and the same ops twice hash the same.
    # Claims: ops/ops.json pen_alpha/no_stroke/fill, gyrfalcon_color.h lk_pen /
    # c_pen_set_alpha / c_pen_alpha.
    gyrfalcon_gate(gyrfalcon-pen-alpha-tests test_pen_alpha.c pen-alpha-state)
    # pen-draw-rect-and-disc: pen_rect (81) and pen_disc (82) carry NO colour,
    # follow fill_rect's and circle's wire conventions field for field (compared
    # by offset, not by text), and produce those verbs' frames BYTE-IDENTICALLY
    # for the same colour - including at alpha 128, which is the only case that
    # distinguishes "the alpha is wired through" from "the op is opaque
    # everywhere"; the edge/rim pixels are also asserted arithmetically, the
    # near edge inclusive and the far one exclusive, so a second span loop with
    # an off-by-one cannot pass; with the fill off both draw nothing, are
    # counted and are named and never borrow the stroke pen; r 0 is drawn (the
    # verb's rule, not a refusal); and the same ops twice hash the same. Claims:
    # ops/ops.json pen_rect/pen_disc/no_fill/fill_rect/circle,
    # gyrfalcon_color.h c_rect / c_disc.
    gyrfalcon_gate(gyrfalcon-pen-draw-tests test_pen_draw.c
                   pen-draw-rect-and-disc)
    # stroke_style (0xCE): fixed payload validation, the four approved
    # per-stroke blends, fill isolation, no-op default, and push/pop scope.
    gyrfalcon_gate(gyrfalcon-stroke-style-tests test_stroke_style.c
                   stroke-style-state)

    # The pen's 8-BIT COLOUR (wire opcode 83) — the gate is a ROUND-TRIP
    # PROPERTY over the whole registry palette, not a byte-identity: for every
    # token leafOS's Look page can set (src/registry.c: 255,255,255 /
    # 0,0,0 / 80,140,255), 8-bit -> wire -> engine -> paint must equal the
    # original, on BOTH halves of the pen. It fails for the accent through the
    # 565 field (80,140,255 become 82,142,255) and passes here, in the work
    # buffer.
    #
    # pen-rgb888-state: the row is state (opcode 83, four u8, classified
    # supported); every registry token survives on the FILL half (pen_rect,
    # pen_disc, ellipse) and on the STROKE half (ring, arc) where the 8-bit
    # write follows the frozen `stroke` op and overrides only its colour;
    # the LEGACY 565 path is byte-identical to the same verb called with
    # gfx_rgb565_to_rgba(word) and still answers 82,142,255 for the accent (the
    # loss is preserved, not quietly fixed) with 565 -> channels -> 565 proved
    # exact over all 65,536 words; all 16,777,216 8-bit colours reach the paint
    # unchanged; the op ENABLES NOTHING (a ring after no_stroke + pen_rgb888
    # draws nothing, counted and named); a `which` outside {0,1} is a counted,
    # named refusal that moves no pixel; push/modify/pop restores the colour;
    # and the same ops twice hash the same. Claims: ops/ops.json pen_rgb888 /
    # no_fill / no_stroke / fill / stroke, gyrfalcon_color.h lk_pen /
    # c_pen_set_rgb888 / c_pen_fill_rgba / c_pen_stroke_rgba.
    gyrfalcon_gate(gyrfalcon-pen-rgb888-tests test_pen_rgb888.c
                   pen-rgb888-state)

    # The KDP RESOURCE STORE (wire opcodes 0x80..0x84 plus `blit`): one entry
    # per rule the spec states, not one per function.
    #
    #  - docs/KDP.md §4 rule 3 — "a BLIT of a resource with no committed LOD
    #    draws nothing. It must not blank the frame": a declared-but-uncommitted
    #    resource leaves the frame hash IDENTICAL, and so does an uncommitted
    #    blit after other draws;
    #  - rule 2 — "Never render a partially received LOD. RES_COMMIT is the
    #    barrier": a half-streamed LOD is invisible until it commits, and a
    #    commit of an incomplete LOD is a named refusal that leaves the PREVIOUS
    #    committed LOD drawing;
    #  - rule 1 — "Render the highest committed LOD held for a resource":
    #    declaring LOD 1 while LOD 0 is committed leaves LOD 0 drawing, and
    #    committing LOD 1 replaces it;
    #  - rule 4 — "RES_EVICT frees a resource": an evicted resource stops
    #    drawing, and the frame returns to the hash it had before it arrived;
    #  - a chunk that overflows the size RES_DECLARE promised is refused BY
    #    NAME and writes nothing (mutation that breaks it: clamp `n` to fit);
    #  - docs/KDP.md §5 — the `text` resolution order, in order: a committed
    #    atlas for the face, then the face its fallback names, then the system
    #    face; each step observed as PIXELS, and the last one asserted
    #    byte-identical to the built-in 6x8 the storeless path draws.
    # Claims: ops/ops.json blit / res_declare / res_chunk / res_commit /
    # res_evict / font_face / text, docs/KDP.md §4 and §5,
    # include/gyrfalcon_res.h.
    gyrfalcon_gate(gyrfalcon-resource-tests test_resource_store.c
                   resource-store)

    # "Freestanding, integer-only, allocation-free: no float, no heap, no RNG,
    # no clock" (README.md, AGENTS.md §2) is a *link* fact, so this gate inspects
    # the archive the build just produced (symbol closure + a named deny-list +
    # a float-keyword scan of src/ and include/). It must run on both presets;
    # sanitizer instrumentation is the one allowed external symbol class.
    add_test(NAME library-purity
      COMMAND ${CMAKE_COMMAND}
        -DNM=${CMAKE_NM}
        -DARCHIVE=$<TARGET_FILE:gyrfalcon>
        -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src
        -DINC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
        -DOPS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/ops/generated
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_purity.cmake)

    # ── The op stream (ops-out) ──────────────────────────────────────────────
    # Claims gated here, quoted from include/gyrfalcon_ops.h and ops/ops.json:
    #
    #  - "a frame is a pure function of the ops appended to it" — writer then
    #    executor is byte-identical to calling the same engine verbs directly;
    #  - "a truncated or corrupt frame cannot paint a partial scene" — every
    #    rejection variant leaves the canvas byte-identical;
    #  - "nothing is skipped silently" — every opcode in the layout table is
    #    classified exactly once, and a skipped op is counted and named;
    #  - "the emitter cannot drift from the wire" — payload sizes come from the
    #    generated layout, and the committed byte vector pins a whole frame.
    # The vector file is the cross-repo conformance artefact: a consumer host
    # (the platform's KDP encoder, a mirror) compares its own bytes against it.
    add_executable(gyrfalcon-ops-tests tests/test_ops.c)
    target_include_directories(gyrfalcon-ops-tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(gyrfalcon-ops-tests PRIVATE
      GYRFALCON_VECTOR_PATH="${CMAKE_CURRENT_SOURCE_DIR}/ops/vectors/kdp_v6_scene.hex"
      GYRFALCON_VECTOR_CORE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/ops/vectors/kdp_v6_core.hex")
    target_link_libraries(gyrfalcon-ops-tests PRIVATE gyrfalcon)
    add_test(NAME ops-stream COMMAND gyrfalcon-ops-tests)

    # Wire v5 RESERVES the seven ids retired by v3/v4. The generated
    # GFX_RETIRED_OPS rows are the authority; this gate proves the executor
    # refuses every one in BOTH dialect walks with KDP's reason, names it, and
    # paints nothing, and that no active op reuses the number. state_core is
    # GFX_OP_STATE_CORE, not sprite's old number.
    # Wire v6: the one style record, its named refusals, scope restore and
    # the style-driven text/coverage paths.
    gyrfalcon_gate(gyrfalcon-style-v6-tests test_style_v6.c style-v6-authority)
    gyrfalcon_gate(gyrfalcon-retired-ops-tests test_retired_ops.c
                   retired-opcode-refusal)
    # Generated-table-driven one-scene-per-family hash census: every active
    # op family is enumerated from ops/ops_table.inc, and a no-pixel pass is a
    # failure rather than a green sweep.
    gyrfalcon_gate(gyrfalcon-semantic-sweep-tests test_semantic_sweep.c
                   semantic-op-sweep)

    # The four native extension-range wire ops (0xC5..0xC8) are ADDITIVE: each
    # one must reach the engine verb it names and paint byte-for-byte the same
    # work pixels as the direct c_line / c_rect_outline / c_point / c_blit_a8
    # call, with the same cost record. Their r/g/b/a are four u8 fields, so a
    # non-565 token (80,140,255) and a half-coverage alpha must survive all the
    # way to the work buffer. Claims: ops/ops.json line_rgba / rect_outline_rgba
    # / point_rgba / coverage_blit, gyrfalcon_color.h's four verb contracts.
    gyrfalcon_gate(gyrfalcon-wire-rgbaops-tests test_wire_rgbaops.c
                   wire-rgbaops-byte-identity)

    # The RGB444 sprite (folded into GFX_OP_IMAGE in wire v3/v4, its old id
    # RESERVED by wire v5) is the ONE integer art blit behind
    # leafOS's rotated medallion, 1:1 tile and mirrored/faded reflection. Its
    # gate drives the op through gfx_exec_frame_res and compares the work
    # buffer byte-for-byte with an independently coded direct reference of the
    # same inverse-rotation, Bayer and row-fade arithmetic, over several angles,
    # sizes, flag combinations and dither modes. Named refusals for a bad
    # format, flags, dither or box must move no pixel. Claims: ops/ops.json
    # image / res_declare / res_commit, include/gyrfalcon_res.h.
    gyrfalcon_gate(gyrfalcon-sprite-blit-tests test_sprite_blit.c
                   sprite-blit-leafos-parity)

    # The generic image (wire opcode 0xCA) is the scaled sibling of sprite:
    # ONE integer RGB444 loop over the committed LOD's own source size, with
    # explicit reverse/row-fade/footprint selectors. Its gate drives the op
    # through gfx_exec_frame_res and memcmps the WHOLE work buffer against an
    # independent direct reference of leafOS's image.c scaling and clip math,
    # over scaled boxes, 1-pixel axes, both clips, both dither modes and panel
    # edges. Named refusals for bad format, flags, dither and box move no
    # pixel. Claims: ops/ops.json image / res_declare / res_commit,
    # include/gyrfalcon_res.h, leafos/src/image.c.
    gyrfalcon_gate(gyrfalcon-image-draw-tests test_image_draw.c
                   image-draw-leafos-parity)
  endif()

  # ── Install / CMake package ───────────────────────────────────────────────
  # A consumer writes find_package(gyrfalcon) + gyrfalcon::gyrfalcon. Only the
  # static archive and the three public headers ship: the hosted artefacts
  # (colour runner, kin-emu, bench) are test/tooling surface, and this whole
  # block sits in the non-WASM branch, so a wasm32 configure installs nothing at
  # all (gyrfalcon_wasm is an OBJECT library, build-tree only).
  include(GNUInstallDirs)
  include(CMakePackageConfigHelpers)

  install(TARGETS gyrfalcon
    EXPORT gyrfalconTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

  # Explicit header list, not install(DIRECTORY include/): gyrfalcon_internal.h
  # states "Not installed, not part of the public contract" and stays in the
  # build tree, where the engine's own .c files find it via BUILD_INTERFACE.
  # The two generated op headers are installed with gyrfalcon_ops.h because it
  # includes them; an installed package that shipped the umbrella without them
  # would not compile.
  install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gfx_backend.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon_color.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon_ops.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon_res.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/gyrfalcon_version.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/ops/generated/ops_emit.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/ops/generated/ops_wire.h"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

  # The export file *is* the package config: gyrfalcon has no external
  # dependency, so there is nothing for a wrapper Config.cmake to find.
  install(EXPORT gyrfalconTargets
    FILE gyrfalconConfig.cmake
    NAMESPACE gyrfalcon::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gyrfalcon)

  # Version comes from include/gyrfalcon_version.h via project(VERSION) above;
  # no literal is restated here. docs/VERSIONING.md.
  write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/gyrfalconConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/gyrfalconConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gyrfalcon)
endif()
