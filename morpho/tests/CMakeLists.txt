cmake_minimum_required(VERSION 3.24)

# Tests assert by contract. A Release build defines NDEBUG, which compiles
# every assert() in this suite away — leaving the binaries with no checks at
# all, so a green host-release would be measuring nothing. A test that cannot
# fail is not a test, so keep asserts live in every configuration. Same fix and
# same reasoning as nautilus/tests/CMakeLists.txt and
# noctilio/tests/CMakeLists.txt.
if(NOT MSVC)
  add_compile_options(-UNDEBUG)
else()
  add_compile_options(/UNDEBUG)
endif()

# ── Contract gate ───────────────────────────────────────────────────────
# Every claim in include/morpho/mg_cd_effect.h that can be observed from
# outside: the three pinned lock-step values, the capture window, the detune
# clamp, the preset tuples, the config clamps, the phase advance, and the one
# op emission (compared against a direct c_cd_disc call, so "the driver adds
# nothing" is measured rather than asserted).
add_executable(test_cd_effect test_cd_effect.c)
target_link_libraries(test_cd_effect PRIVATE morpho)
add_test(NAME morpho-cd-effect-contract COMMAND test_cd_effect)

# ── Allocation gate ─────────────────────────────────────────────────────
# The counting allocator is compiled into the *_no_alloc binary only: it
# defines malloc/calloc/realloc/free forwarding to the real allocator (malloc
# zones on Apple, __libc_* on glibc), so a call from the statically linked
# library resolves to the counter at link time. Linking it into any other
# binary would intercept that binary's allocations too. The test proves the
# hook is live before it asserts a zero count, and exits 77 (SKIP) where no
# mechanism exists rather than passing without measuring.
add_executable(test_cd_no_alloc test_cd_no_alloc.c mg_alloc_hook.c)
target_link_libraries(test_cd_no_alloc PRIVATE morpho)
add_test(NAME morpho-cd-no-alloc COMMAND test_cd_no_alloc)
set_tests_properties(morpho-cd-no-alloc PROPERTIES
  SKIP_RETURN_CODE 77
  SKIP_REGULAR_EXPRESSION "MORPHO_ALLOC_GATE_SKIPPED")
