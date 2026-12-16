# One runner, one row per claim: a failure names the property, not a hash.
add_executable(sepia-runtime-tests test_sepia_runtime.c)
target_link_libraries(sepia-runtime-tests PRIVATE sepia)

foreach(gate abi glyph-lookup atlas-extent exact-coverage rotation subpixel
             shadow-zero stroke-band frame-bytes)
  add_test(NAME sepia-${gate} COMMAND sepia-runtime-tests --gate ${gate})
endforeach()

# "No allocation, float, libm, clock or I/O" is a LINK fact, not a prose one:
# inspect the archive the build produced. Sanitizer helpers are the one allowed
# undefined class on a host build; a missing nm is a failure, never a skip.
find_program(SEPIA_NM nm)
if(NOT SEPIA_NM)
  message(FATAL_ERROR "sepia-library-purity needs nm; no skip path exists")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/check_purity.cmake" [===[
set(failures 0)
execute_process(COMMAND "${NM}" -P -u "${TARGET_FILE}"
  OUTPUT_VARIABLE undef ERROR_VARIABLE nmerr RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(SEND_ERROR "sepia-library-purity: nm failed (${rc}): ${nmerr}")
  return()
endif()
execute_process(COMMAND "${NM}" -P --defined-only "${TARGET_FILE}"
  OUTPUT_VARIABLE defined ERROR_VARIABLE derr RESULT_VARIABLE drc)
if(NOT drc EQUAL 0)
  message(SEND_ERROR "sepia-library-purity: nm --defined-only failed (${drc}): ${derr}")
  return()
endif()
string(REGEX REPLACE "\n" ";" undef_lines "${undef}")
string(REGEX REPLACE "\n" ";" def_lines "${defined}")
set(defined_symbols "")
foreach(line IN LISTS def_lines)
  if(line MATCHES "^([^ ]+) ")
    list(APPEND defined_symbols "${CMAKE_MATCH_1}")
  endif()
endforeach()
foreach(line IN LISTS undef_lines)
  if(line MATCHES "^([^ ]+) [Uu] ")
    set(sym "${CMAKE_MATCH_1}")
    # An unresolved symbol defined by the OTHER archive TU is internal.
    # Stack-protector, ASan and UBSan helpers are toolchain-generated.
    if(NOT sym IN_LIST defined_symbols AND
       NOT sym MATCHES "__(asan|ubsan|sanitizer)|___stack_chk")
      message(SEND_ERROR "sepia-library-purity: external import ${line}")
      set(failures 1)
    endif()
  endif()
endforeach()
if(failures EQUAL 0)
  message(STATUS "sepia-library-purity: no non-sanitizer imports")
endif()
]===])
add_test(NAME sepia-library-purity
  COMMAND ${CMAKE_COMMAND}
    "-DNM=${SEPIA_NM}"
    "-DTARGET_FILE=$<TARGET_FILE:sepia>"
    -P "${CMAKE_CURRENT_BINARY_DIR}/check_purity.cmake")
