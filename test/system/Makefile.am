# GoogleTest system tests of distributed TIFF files.
AUTOMAKE_OPTIONS = 1.11 color-tests parallel-tests foreign

EXTRA_DIST = CMakeLists.txt libtiff-pics.sha256 run-extended.sh

if TIFF_UNITTESTS
AM_CXXFLAGS = -std=gnu++20
AM_CPPFLAGS = -I$(top_srcdir)/libtiff -I$(top_builddir)/libtiff $(GTEST_CFLAGS) \
    -DTIFFTEST_CORPUS_DIR='"$(abs_top_srcdir)/test/images/corpus"'

check_PROGRAMS = system_tiff_corpus
system_tiff_corpus_SOURCES = test_tiff_corpus.cpp
system_tiff_corpus_LDADD = $(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

TESTS = system_tiff_corpus
AM_TESTS_ENVIRONMENT = GTEST_FILTER=-ExtendedTiffCorpus.*; export GTEST_FILTER;
endif
