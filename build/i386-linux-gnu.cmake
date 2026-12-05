# CMake toolchain file for a native 32-bit (i386) multilib build on an
# x86_64 Debian or Ubuntu host with gcc-multilib and g++-multilib installed.
# Used by the linux-cmake-i386-library CI job.
set(CMAKE_C_FLAGS_INIT "-m32")
set(CMAKE_CXX_FLAGS_INIT "-m32")

# Find the 32-bit libm and ignore the native 64-bit libraries.
set(CMAKE_LIBRARY_PATH /usr/lib32)
set(CMAKE_IGNORE_PATH /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu)
set(CMAKE_IGNORE_PREFIX_PATH /usr/lib/x86_64-linux-gnu)
set(ENV{PKG_CONFIG_LIBDIR} /usr/lib32/pkgconfig)
