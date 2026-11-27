# Tag Image File Format (TIFF) Software
#
# Process this file with automake to produce Makefile.in.
#
# Google Test unit tests.  Each test_<name>.cpp is built into the
# unit_<name> program and linked statically against libtiff so that the
# library internals are visible.

AUTOMAKE_OPTIONS = 1.11 color-tests parallel-tests foreign

EXTRA_DIST = \
	CMakeLists.txt \
	test_sanity.cpp

if TIFF_UNITTESTS

# gtest requires C++14 or later; the unit tests use C++17.
AM_CXXFLAGS = -std=gnu++17
AM_CPPFLAGS = -I$(top_srcdir)/libtiff -I$(top_builddir)/libtiff $(GTEST_CFLAGS)

check_PROGRAMS = unit_sanity

unit_sanity_SOURCES = test_sanity.cpp
unit_sanity_LDADD = $(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)
unit_sanity_LDFLAGS = -static

TESTS = $(check_PROGRAMS)

endif
