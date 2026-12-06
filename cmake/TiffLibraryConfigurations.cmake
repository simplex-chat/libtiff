# Tag Image File Format (TIFF) Software
#
# Debug and Release library selection for the find modules in this
# directory.  It is installed alongside them for a static libtiff's
# tiff-config.cmake, so it must not depend on anything else in libtiff.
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

include_guard(GLOBAL)

# tiff_assign_library_configurations(<prefix>)
#
# Call after find_library() has set <prefix>_LIBRARY_RELEASE (and, where
# the library has debug names, <prefix>_LIBRARY_DEBUG), and before
# select_library_configurations(<prefix>).
#
# Some layouts, vcpkg's among them, install the debug build of a library
# under the same file name as the release build: <root>/lib/<name> for
# release and <root>/debug/lib/<name> for debug.  The debug names (with a
# "d" suffix) then find nothing, and the release search finds whichever
# directory comes first on the search path.  vcpkg's toolchain puts the
# debug directories first when CMAKE_BUILD_TYPE is Debug or unset, as it
# is with a multi-config generator, so Release would link the debug
# library.  For a library found in such a layout, this assigns the file in
# lib to release and the file in debug/lib to debug.
function(tiff_assign_library_configurations prefix)
  set(_release "${${prefix}_LIBRARY_RELEASE}")
  if(NOT _release)
    return()
  endif()
  get_filename_component(_dir "${_release}" DIRECTORY)
  get_filename_component(_name "${_release}" NAME)
  set(_debug_dir_regex "[/\\\\][Dd][Ee][Bb][Uu][Gg]([/\\\\][^/\\\\]+)$")
  if(_dir MATCHES "${_debug_dir_regex}")
    # The release search found <root>/debug/lib/<name>.
    string(REGEX REPLACE "${_debug_dir_regex}" "\\1" _release_dir "${_dir}")
    if(NOT ${prefix}_LIBRARY_DEBUG)
      set(${prefix}_LIBRARY_DEBUG "${_release}" CACHE FILEPATH
          "Path to a library." FORCE)
    endif()
    if(EXISTS "${_release_dir}/${_name}")
      set(${prefix}_LIBRARY_RELEASE "${_release_dir}/${_name}" CACHE FILEPATH
          "Path to a library." FORCE)
    else()
      set(${prefix}_LIBRARY_RELEASE "${prefix}_LIBRARY_RELEASE-NOTFOUND"
          CACHE FILEPATH "Path to a library." FORCE)
    endif()
  elseif(NOT ${prefix}_LIBRARY_DEBUG)
    # The release search found <root>/lib/<name>; use <root>/debug/lib/<name>
    # for debug if it exists.
    get_filename_component(_root "${_dir}" DIRECTORY)
    get_filename_component(_leaf "${_dir}" NAME)
    if(EXISTS "${_root}/debug/${_leaf}/${_name}")
      set(${prefix}_LIBRARY_DEBUG "${_root}/debug/${_leaf}/${_name}" CACHE
          FILEPATH "Path to a library." FORCE)
    endif()
  endif()
endfunction()
