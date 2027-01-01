# Commit and state of the library on ESP-IDF, asked in every build. In the CMakeLists.txt of the main component of an
# example, behind idf_component_register():
#   include(../../../common/testkit/testkit_git.cmake)
#   testkit_git(${COMPONENT_LIB} ADS1115)
# Its C++ sources then have ADS1115_GIT_COMMIT (40 digits) and ADS1115_GIT_STATUS (clean or dirty), without an #include.
# Each is "unknown" if Git fails or if the library is no repository of its own, but a part of another one.
if(NOT CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  set(TESTKIT_GIT "${CMAKE_CURRENT_LIST_FILE}")
  function(testkit_git target prefix)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/testkit_git.h")
    add_custom_target(${target}_git
      COMMAND "${CMAKE_COMMAND}" "-DHEADER=${header}" "-DPREFIX=${prefix}" -P "${TESTKIT_GIT}"
      BYPRODUCTS "${header}" VERBATIM)
    add_dependencies(${target} ${target}_git)
    target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include \"${header}\">")
  endfunction()
  return()
endif()

# From here on it is the script of that target. This file lies in examples/common/testkit/ of the library.
function(git result)
  execute_process(COMMAND git --no-optional-locks ${ARGN} WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../../.."
    RESULT_VARIABLE code OUTPUT_VARIABLE text ERROR_QUIET TIMEOUT 20)
  if(NOT code STREQUAL "0")
    set(text "failed")
  endif()
  set(${result} "${text}" PARENT_SCOPE)
endfunction()

set(commit unknown)
set(state unknown)
git(head rev-parse --show-prefix HEAD)
if(head MATCHES "^\n([0-9a-f]+)\n$")  # the first line is the folder inside of a repository around the library
  set(commit "${CMAKE_MATCH_1}")
  git(changes status --porcelain --untracked-files=no)
  if(changes STREQUAL "")
    set(state clean)
  elseif(NOT changes STREQUAL "failed")
    set(state dirty)
  endif()
endif()

# Written only if it changed, so that nothing is compiled again without a reason.
set(old "")
if(EXISTS "${HEADER}")
  file(READ "${HEADER}" old)
endif()
set(new "#define ${PREFIX}_GIT_COMMIT \"${commit}\"\n#define ${PREFIX}_GIT_STATUS \"${state}\"\n")
if(NOT new STREQUAL old)
  file(WRITE "${HEADER}" "${new}")
endif()
