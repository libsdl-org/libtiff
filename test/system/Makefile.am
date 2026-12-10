# GoogleTest system tests of distributed TIFF files.
AUTOMAKE_OPTIONS = 1.11 color-tests parallel-tests foreign

EXTRA_DIST = CMakeLists.txt run-extended.sh generate-corpus-reference.py

if TIFF_UNITTESTS
AM_CXXFLAGS = -std=gnu++20 $(TIFF_TEST_CXX_WARNINGS)
AM_CPPFLAGS = -I$(top_srcdir)/libtiff -I$(top_builddir)/libtiff $(GTEST_CFLAGS) \
    -DTIFFTEST_CORPUS_DIR='"$(abs_top_srcdir)/test/images/corpus"'

check_PROGRAMS = system_tiff_corpus
system_tiff_corpus_SOURCES = test_tiff_corpus.cpp test_corpus_reference.cpp
system_tiff_corpus_LDADD = $(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)
system_tiff_corpus_CPPFLAGS = $(AM_CPPFLAGS)
# 16-bit lossless JPEG: libjpeg-turbo >= 3.0
if HAVE_JPEGTURBO_LOSSLESS_16
system_tiff_corpus_CPPFLAGS += -DTIFFTEST_HAVE_JPEG16
endif

TESTS = system_tiff_corpus
AM_TESTS_ENVIRONMENT = GTEST_FILTER=-ExtendedTiffCorpus.*; export GTEST_FILTER;
endif
