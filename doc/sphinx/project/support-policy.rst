Support Policy
==============

This page states which platforms, toolchains, tools and libraries the
LibTIFF project supports, and how that list changes over time.

Support policy
--------------

What "supported" means
^^^^^^^^^^^^^^^^^^^^^^

**Supported means tested by us.**  A supported platform is one that the
project builds, and runs the test suite on, in its continuous integration
(CI) pipelines.  A failure on a supported platform is treated as a bug and
blocks a release.

**Unsupported does not mean broken.**  It means untested.  LibTIFF is
written in portable C99 and is expected to build and work on most current
POSIX and Windows systems, including many that are not listed here.  We
do not, however, take responsibility for platforms that are not on the
lists below.  A system that is many years old may need some additional
work to build current LibTIFF, and that work is for the people who use it.

Linux distributions
^^^^^^^^^^^^^^^^^^^

Linux testing is done on Ubuntu LTS releases, but there is nothing
Ubuntu-specific about LibTIFF.  All current Linux distributions are
expected to work.  The Ubuntu releases are chosen because they give a
well-defined, two-yearly baseline for the compilers, tools and libraries
that LibTIFF is tested with.

How platform versions are chosen
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

.. list-table::
    :header-rows: 1
    :widths: 25 75

    * - Platform
      - Supported versions
    * - Linux
      - The two most recent Ubuntu LTS releases.  With a new LTS release
        every two years, the older of the two is between two and four years
        old.  Its compilers, tools and libraries set the oldest tested
        version of each.
    * - Windows (Visual Studio)
      - The two most recent Visual Studio major versions.  Dependencies are
        built with vcpkg, at its current version.
    * - Windows (MinGW-w64, Cygwin)
      - The current MSYS2 (UCRT64) and Cygwin releases.
    * - macOS
      - The current macOS release, with its Command Line Tools and with
        dependencies from Homebrew.  The CI runner is upgraded after each
        new macOS release, so for a time it may run the previous release.
    * - FreeBSD
      - The current FreeBSD release, with its compiler and dependencies
        from the ports collection.

Homebrew, vcpkg, MSYS2, Cygwin and the FreeBSD ports collection are rolling
releases, so they are supported at their current version only.

When versions change
^^^^^^^^^^^^^^^^^^^^

* A new platform version (for example, a new Ubuntu LTS or Visual Studio
  release) is added to CI as soon as practical after its release.
* The oldest version is then dropped.  This takes effect from the next
  LibTIFF feature release and is announced in its release notes.  Existing
  releases are not affected.
* A declared minimum (of CMake, Autotools, the C standard or a dependency)
  may be raised once no supported platform needs the older version.  This
  is a deliberate decision, announced in the release notes; it does not
  happen automatically when a platform version is dropped.
* A new platform is added when a CI runner is available for it and a
  maintainer is willing to look after it.

Unsupported platforms
^^^^^^^^^^^^^^^^^^^^^

Patches for unsupported platforms are welcome when they are small and
self-contained, and do not make the code harder to maintain for supported
ones.  Since we cannot test them, they may be broken again by later
changes without anyone noticing.

Toolchains
----------

.. list-table::
    :header-rows: 1
    :widths: 20 40 40

    * - Compiler
      - Platform
      - Version tested
    * - GCC
      - Ubuntu 24.04 LTS
      - 13.3
    * -
      - Ubuntu 26.04 LTS
      - 15.2
    * -
      - Cygwin
      - 14.4
    * -
      - MSYS2 UCRT64 (MinGW-w64 15)
      - 16.2
    * - Clang
      - Ubuntu 24.04 LTS
      - 18.1
    * -
      - Ubuntu 26.04 LTS (fuzzing and sanitizers)
      - 21.1
    * -
      - FreeBSD (``llvm`` port, with clang-tidy)
      - 23.1
    * - Apple Clang
      - macOS (Command Line Tools 26)
      - 21.0
    * - MSVC
      - Visual Studio 2022 (17.14)
      - 19.44
    * -
      - Visual Studio 2026 (18.x)
      - 19.52

The oldest supported compiler of each family is:

* **GCC:** the GCC of the oldest supported Ubuntu LTS release (now GCC 13).
* **Clang:** the Clang of the oldest supported Ubuntu LTS release (now
  Clang 18).
* **MSVC:** the compiler of the older supported Visual Studio version (now
  Visual Studio 2022).

The library is written in C99.  C++ is optional: it is needed only for the
C++ stream interface (``libtiffxx``) and the unit tests, which require
C++20.  A newer C or C++ standard may be required once every supported
compiler supports it.

Operating systems
-----------------

.. list-table::
    :header-rows: 1
    :widths: 20 45 35

    * - Operating system
      - Versions tested
      - Architecture
    * - Linux
      - Ubuntu 24.04 LTS, Ubuntu 26.04 LTS
      - x86-64
    * - macOS
      - macOS 26
      - ARM64
    * - FreeBSD
      - FreeBSD 15
      - x86-64
    * - Windows
      - Windows Server 2025 and Windows 11, with Visual Studio, MSYS2
        (UCRT64) and Cygwin
      - x86-64

Other Windows versions that are still supported by Microsoft are expected
to work.

32-bit and big-endian systems are not tested.  The library is intended to
be portable to them, and fixes for them are welcome.

Tools
-----

.. list-table::
    :header-rows: 1
    :widths: 25 20 55

    * - Tool
      - Versions tested
      - Notes
    * - CMake
      - 3.28 to 4.5
      - The declared minimum, and the policy version, is 3.20.  The build
        must not use CMake commands, options or features added after
        that version.  CI uses the Ninja and Ninja Multi-Config
        generators.
    * - Ninja
      - 1.11 to 1.13
      -
    * - Autoconf, Automake, Libtool
      - 2.71 to 2.72, 1.16.5 to 1.18.1, 2.4.7 to 2.5.4
      - Needed only to build from a Git checkout: release archives include
        a generated :file:`configure` script.  Tested on Linux only; the
        declared minimum is Autoconf 2.71.
    * - Sphinx
      - 5.3 to 9.2
      - Builds this manual and the manual pages.
    * - Doxygen
      - 1.9.8 to 1.18.0
      - Builds the library reference.  The minimum is 1.9.8.  Graphviz is
        optional.
    * - clang-format
      - 21.1.8
      - Source formatting is checked with exactly this version, which is
        the version pinned in :file:`.pre-commit-config.yaml`.

Libraries
---------

All codec libraries are optional; see :doc:`../build` for how to enable
them.  The oldest tested versions are mostly those of the oldest supported
Ubuntu LTS release.

.. list-table::
    :header-rows: 1
    :widths: 30 25 45

    * - Library
      - Versions tested
      - Used for
    * - zlib
      - 1.2.12 to 1.4
      - Deflate (ZIP) and PixarLog compression
    * - libdeflate
      - 1.19 to 1.27
      - Faster Deflate compression and decompression
    * - libjpeg-turbo
      - 2.1.5 to 3.2.1
      - JPEG compression (8- and 12-bit with libjpeg-turbo 3)
    * - JBIG-KIT
      - 2.1 to 2.2
      - JBIG compression
    * - liblzma (XZ Utils)
      - 5.4.5 to 5.8.5
      - LZMA compression
    * - zstd
      - 1.5.5 to 1.6.0
      - Zstandard compression
    * - libwebp
      - 1.3.2 to 1.6.0
      - WebP compression
    * - LERC
      - 4.0.0 to 4.3.0
      - LERC compression
    * - OpenGL and GLUT
      - freeglut 3.4 to 3.8
      - The :program:`tiffgt` viewer
    * - GoogleTest
      - 1.14.0 to 1.18.0
      - The unit tests
