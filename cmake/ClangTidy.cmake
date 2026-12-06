# clang-tidy static analysis
#
# Copyright © 2026 Roger Leigh <rleigh@codelibre.net>
# Written by Roger Leigh <rleigh@codelibre.net>
#
# Permission to use, copy, modify, distribute, and sell this software and
# its documentation for any purpose is hereby granted without fee, provided
# that (i) the above copyright notices and this permission notice appear in
# all copies of the software and related documentation, and (ii) the names of
# Sam Leffler and Silicon Graphics may not be used in any advertising or
# publicity relating to the software without the specific, prior written
# permission of Sam Leffler and Silicon Graphics.
#
# THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
# EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
# WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
#
# IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
# ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
# OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
# WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
# LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
# OF THIS SOFTWARE.

# With -Dclang-tidy=ON, every C and C++ source file is checked with
# clang-tidy as it is compiled, using the checks enabled by the .clang-tidy
# files in the source tree.  Combined with -Dfatal-warnings=ON, a clang-tidy
# diagnostic fails the build, as a compiler warning would.
#
# clang-tidy is driven by the compiler command line, so it is intended for
# builds with Clang; with other compilers, it may reject options which only
# that compiler understands.  The clang-tidy program used may be chosen with
# -DCLANG_TIDY_EXECUTABLE=/path/to/clang-tidy.

option(clang-tidy "Check C and C++ sources with clang-tidy during compilation" OFF)

if(clang-tidy)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(WARNING
      "clang-tidy=ON is intended for Clang builds (found ${CMAKE_C_COMPILER_ID}); "
      "clang-tidy may not understand all of this compiler's options")
  endif()

  # Versioned names are used by some distributions (e.g. clang-tidy-23 on
  # Debian and Ubuntu, clang-tidy23 in FreeBSD ports).  Prefer the version
  # matching the compiler (e.g. clang-tidy23 for clang23), and look next to
  # the compiler first.
  set(_tiff_clang_tidy_names)
  if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_COMPILER_VERSION)
    string(REGEX MATCH "^[0-9]+" _tiff_clang_tidy_major "${CMAKE_C_COMPILER_VERSION}")
    list(APPEND _tiff_clang_tidy_names
         "clang-tidy${_tiff_clang_tidy_major}"
         "clang-tidy-${_tiff_clang_tidy_major}")
    unset(_tiff_clang_tidy_major)
  endif()
  list(APPEND _tiff_clang_tidy_names clang-tidy)
  foreach(_tiff_clang_tidy_version RANGE 30 14 -1)
    list(APPEND _tiff_clang_tidy_names
         "clang-tidy${_tiff_clang_tidy_version}"
         "clang-tidy-${_tiff_clang_tidy_version}")
  endforeach()
  # CLANG_TIDY_EXECUTABLE may also be given as a program name without a
  # directory (e.g. -DCLANG_TIDY_EXECUTABLE=clang-tidy23), which is searched
  # for in the same way, rather than taken relative to the build directory.
  if(CLANG_TIDY_EXECUTABLE AND NOT CLANG_TIDY_EXECUTABLE MATCHES "[/\\\\]")
    set(_tiff_clang_tidy_names "${CLANG_TIDY_EXECUTABLE}")
    unset(CLANG_TIDY_EXECUTABLE CACHE)
  endif()
  get_filename_component(_tiff_clang_tidy_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
  find_program(CLANG_TIDY_EXECUTABLE NAMES ${_tiff_clang_tidy_names}
               NAMES_PER_DIR
               HINTS "${_tiff_clang_tidy_compiler_dir}"
               DOC "clang-tidy program used when clang-tidy=ON")
  unset(_tiff_clang_tidy_names)
  unset(_tiff_clang_tidy_version)
  unset(_tiff_clang_tidy_compiler_dir)
  if(NOT CLANG_TIDY_EXECUTABLE OR NOT EXISTS "${CLANG_TIDY_EXECUTABLE}")
    message(FATAL_ERROR
      "clang-tidy=ON but clang-tidy was not found (${CLANG_TIDY_EXECUTABLE}); "
      "set CLANG_TIDY_EXECUTABLE")
  endif()

  execute_process(COMMAND "${CLANG_TIDY_EXECUTABLE}" --version
                  OUTPUT_VARIABLE _tiff_clang_tidy_version_output
                  ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
  string(REGEX MATCH "version [0-9]+(\\.[0-9]+)*" _tiff_clang_tidy_version_output
         "${_tiff_clang_tidy_version_output}")
  message(STATUS "Using clang-tidy: ${CLANG_TIDY_EXECUTABLE} (${_tiff_clang_tidy_version_output})")
  unset(_tiff_clang_tidy_version_output)

  # The checks themselves are configured by the .clang-tidy files, which
  # clang-tidy finds from the location of each source file.  Only headers in
  # the source tree are checked; headers of dependencies and generated
  # headers in an out-of-tree build directory are not.
  string(REGEX REPLACE "([][+.*()^$?|\\\\])" "\\\\\\1"
         _tiff_clang_tidy_source_regex "${PROJECT_SOURCE_DIR}")
  set(TIFF_CLANG_TIDY_COMMAND
      "${CLANG_TIDY_EXECUTABLE}"
      "--header-filter=^${_tiff_clang_tidy_source_regex}/"
      "--quiet")
  unset(_tiff_clang_tidy_source_regex)
  if(fatal-warnings)
    list(APPEND TIFF_CLANG_TIDY_COMMAND "--warnings-as-errors=*")
  endif()

  set(CMAKE_C_CLANG_TIDY ${TIFF_CLANG_TIDY_COMMAND})
  set(CMAKE_CXX_CLANG_TIDY ${TIFF_CLANG_TIDY_COMMAND})

  # A unity build would check the generated unity sources rather than the
  # real ones, so that each source file would no longer be checked as a
  # translation unit of its own.  Check the real sources instead.
  if(CMAKE_UNITY_BUILD)
    message(STATUS "clang-tidy=ON: disabling CMAKE_UNITY_BUILD")
    set(CMAKE_UNITY_BUILD OFF)
  endif()
endif()
