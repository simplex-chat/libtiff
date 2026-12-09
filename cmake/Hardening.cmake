# Run-time hardening flags
#
# Copyright © 2026 Roger Leigh <rleigh@codelibre.net>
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

# libtiff parses untrusted input.  These flags make the compiled code trap,
# or limit the damage from, memory errors that get past the checks in the
# code: buffer overflows into the stack or past known object sizes, stack
# exhaustion, reads of uninitialised variables, and control-flow hijacking.
# They do not change the ABI.  Each flag is used only if the compiler (or
# linker) accepts it, and only GCC and Clang are supported; MSVC enables
# its stack protection (/GS) by default.  Windows GNU toolchains (MinGW,
# Cygwin) are skipped, as their stack protector and _FORTIFY_SOURCE need
# libssp.
#
# The option is off by default, so that a normal build is compiled as it was
# before, with only the flags the user or distribution chose.  The CI builds
# turn it on.

include(CheckCCompilerFlag)
include(CheckCSourceCompiles)
include(CheckLinkerFlag)
include(CMakePushCheckState)

option(hardening "Build with run-time hardening flags (GCC and Clang)" OFF)

# What -ftrivial-auto-var-init initialises automatic variables to: "zero"
# is cheapest and makes a missed initialisation harmless; "pattern" (used
# in CI) makes one more likely to fail visibly; "uninitialized" leaves them
# alone.
set(hardening-auto-var-init "zero" CACHE STRING
    "Initialise automatic variables when hardening: zero, pattern or uninitialized")
set_property(CACHE hardening-auto-var-init
             PROPERTY STRINGS zero pattern uninitialized)
if(NOT hardening-auto-var-init MATCHES "^(zero|pattern|uninitialized)$")
  message(FATAL_ERROR
          "hardening-auto-var-init must be zero, pattern or uninitialized, "
          "not \"${hardening-auto-var-init}\"")
endif()

set(TIFF_HARDENING_FLAGS "")

if(hardening
   AND (CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
   AND NOT (WIN32 OR CYGWIN))

  if(CMAKE_CXX_COMPILER_LOADED)
    include(CheckCXXCompilerFlag)
  endif()

  # Add a compiler flag for C, and for C++ if it is used, where accepted.
  # A flag is only accepted if it causes no warning, such as Clang's
  # warning that a flag is unused on the target.
  macro(tiff_hardening_compile_flag flag)
    string(REGEX REPLACE "[^A-Za-z0-9]" "_" flag_var "${flag}")
    cmake_push_check_state()
    set(CMAKE_REQUIRED_FLAGS "-Werror")
    check_c_compiler_flag("${flag}" "C_HARDENING${flag_var}")
    if(C_HARDENING${flag_var})
      add_compile_options("$<$<COMPILE_LANGUAGE:C>:${flag}>")
      list(APPEND TIFF_HARDENING_FLAGS "${flag}")
    endif()
    if(CMAKE_CXX_COMPILER_LOADED)
      check_cxx_compiler_flag("${flag}" "CXX_HARDENING${flag_var}")
      if(CXX_HARDENING${flag_var})
        add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:${flag}>")
      endif()
    endif()
    cmake_pop_check_state()
  endmacro()

  # Stack canaries, and probing of large stack allocations so that they
  # cannot jump over the guard page.
  tiff_hardening_compile_flag(-fstack-protector-strong)
  tiff_hardening_compile_flag(-fstack-clash-protection)
  # Control-flow protection: CET on x86, PAC and BTI on AArch64.  Each is
  # rejected on the other architecture.  Not on Apple platforms, where
  # C++ exceptions cannot unwind through functions built with
  # -mbranch-protection (and the arm64 ABI does not use pointer
  # authentication; arm64e does).
  tiff_hardening_compile_flag(-fcf-protection=full)
  if(NOT APPLE)
    tiff_hardening_compile_flag(-mbranch-protection=standard)
  endif()
  if(NOT hardening-auto-var-init STREQUAL "uninitialized")
    tiff_hardening_compile_flag(
      "-ftrivial-auto-var-init=${hardening-auto-var-init}")
  endif()
  # Only [] arrays are flexible array members, so that bounds checks
  # (including _FORTIFY_SOURCE) also apply to trailing [0] and [1] arrays.
  tiff_hardening_compile_flag(-fstrict-flex-arrays=3)
  # Warn where the stricter flexible array members disable a bounds check.
  # This needs -fstrict-flex-arrays, so it is set here rather than with
  # the other extra warnings.
  if(extra-warnings AND C_HARDENING_fstrict_flex_arrays_3)
    cmake_push_check_state()
    set(CMAKE_REQUIRED_FLAGS "-Werror -fstrict-flex-arrays=3")
    check_c_compiler_flag(-Wstrict-flex-arrays C_FLAG_Wstrict_flex_arrays)
    cmake_pop_check_state()
    if(C_FLAG_Wstrict_flex_arrays)
      add_compile_options("$<$<COMPILE_LANGUAGE:C>:-Wstrict-flex-arrays>")
    endif()
  endif()

  # The C library's checks of memcpy() and similar calls against known
  # object sizes.  They need optimisation, so they are only used in the
  # optimised build types.  Any _FORTIFY_SOURCE level the compiler or
  # CFLAGS already set is replaced.  The check calls the fortified
  # functions with the project's warning flags (CMAKE_C_FLAGS), as some C
  # libraries' fortified macros cause warnings: FreeBSD's, for example,
  # with -Wc++-compat (cxx-compat-warnings).
  cmake_push_check_state(RESET)
  # Both in the flags, which keep their order (definitions would be
  # placed before the -U).
  set(CMAKE_REQUIRED_FLAGS "-O2 -Werror -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3")
  check_c_source_compiles(
    "#include <stdio.h>
     #include <string.h>
     int main(int argc, char **argv)
     {
         char b[16];
         (void)argv;
         strcpy(b, \"x\");
         memcpy(b + 1, \"yz\", 2);
         snprintf(b + 3, sizeof(b) - 3, \"%d\", argc);
         return b[0];
     }"
    TIFF_HAVE_FORTIFY_SOURCE)
  cmake_pop_check_state()
  if(TIFF_HAVE_FORTIFY_SOURCE)
    add_compile_options(
      "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=3>")
    list(APPEND TIFF_HARDENING_FLAGS
         "-D_FORTIFY_SOURCE=3 (optimised builds)")
  endif()

  # Bounds and precondition checks in the C++ standard library, used by the
  # C++ API and the unit tests: libstdc++ and libc++ (LLVM 18 and later)
  # respectively.  Neither changes the ABI.
  if(CMAKE_CXX_COMPILER_LOADED)
    add_compile_definitions(
      "$<$<COMPILE_LANGUAGE:CXX>:_GLIBCXX_ASSERTIONS>")
    if(NOT CMAKE_CXX_FLAGS MATCHES "_LIBCPP_HARDENING_MODE")
      add_compile_definitions(
        "$<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE>")
    endif()
  endif()

  # Read-only relocations, bound at load time, and a non-executable stack
  # (ELF linkers; Apple's linker rejects these, and needs neither).
  cmake_push_check_state()
  set(CMAKE_REQUIRED_FLAGS "-Werror")
  foreach(flag -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
    string(REGEX REPLACE "[^A-Za-z0-9]" "_" flag_var "${flag}")
    check_linker_flag(C "${flag}" "LINKER_HARDENING${flag_var}")
    if(LINKER_HARDENING${flag_var})
      add_link_options("${flag}")
      list(APPEND TIFF_HARDENING_FLAGS "${flag}")
    endif()
  endforeach()
  cmake_pop_check_state()
endif()

if(TIFF_HARDENING_FLAGS)
  list(JOIN TIFF_HARDENING_FLAGS " " TIFF_HARDENING_SUMMARY)
elseif(hardening)
  set(TIFF_HARDENING_SUMMARY "none supported")
else()
  set(TIFF_HARDENING_SUMMARY "disabled")
endif()
