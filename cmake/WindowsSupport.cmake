# Windows support
#
# Copyright © 2015 Open Microscopy Environment / University of Dundee
# Copyright © 2021 Roger Leigh <rleigh@codelibre.net>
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

if(MSVC)
    # Debug postfix
    set(CMAKE_DEBUG_POSTFIX "d")

    # disable deprecation warnings
    add_definitions(-D_CRT_SECURE_NO_DEPRECATE -D_CRT_NONSTDC_NO_DEPRECATE)
    # suppress deprecation warning for MSVC POSIX names
    add_definitions(-D_CRT_SECURE_NO_WARNINGS -D_CRT_NONSTDC_NO_WARNINGS)

    # Don't warn about use of deprecated functions
    add_compile_options(/wd4996)
endif()

# Win32 file I/O
set(win32_io_default OFF)
if(WIN32)
    set(win32_io_default ON)
endif()

option(win32-io "Use Win32 I/O" ${win32_io_default})

set(USE_WIN32_FILEIO ${win32-io})

# tiff_install_pdb(<target>...)
#
# Install the MSVC program database (PDB) of each <target> beside its
# installed binary, so the installed files can be debugged after the build
# tree is removed.  A DLL or executable has a linker PDB, installed to the
# bin directory.  A static library has only the compiler PDB, which CMake
# puts in the object directory without the debug postfix when using Ninja;
# give it a known directory and the .lib's base name for each
# configuration, and install it to the lib directory.  CMake before 4.x
# does not evaluate generator expressions in the COMPILE_PDB_* properties,
# so they are set per configuration with plain values.  OPTIONAL skips
# configurations that write no PDB, such as Release.
function(tiff_install_pdb)
  if(NOT MSVC)
    return()
  endif()
  get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if(multi_config)
    set(configs ${CMAKE_CONFIGURATION_TYPES})
  else()
    set(configs ${CMAKE_BUILD_TYPE})
  endif()
  foreach(target IN LISTS ARGN)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "STATIC_LIBRARY")
      set(pdb_dir "${CMAKE_CURRENT_BINARY_DIR}/pdb/${target}")
      foreach(config IN LISTS configs)
        string(TOUPPER "${config}" upper)
        get_target_property(postfix ${target} ${upper}_POSTFIX)
        if(NOT postfix)
          set(postfix "")
        endif()
        set_target_properties(${target} PROPERTIES
          COMPILE_PDB_NAME_${upper} "${target}${postfix}"
          COMPILE_PDB_OUTPUT_DIRECTORY_${upper} "${pdb_dir}/${config}")
      endforeach()
      install(DIRECTORY "${pdb_dir}/$<CONFIG>/"
              DESTINATION "${CMAKE_INSTALL_LIBDIR}"
              OPTIONAL
              FILES_MATCHING PATTERN "*.pdb")
    else()
      install(FILES "$<TARGET_PDB_FILE:${target}>"
              DESTINATION "${CMAKE_INSTALL_BINDIR}"
              OPTIONAL)
    endif()
  endforeach()
endfunction()
