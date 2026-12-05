# Tag Image File Format (TIFF) Software
#
# Process this file with automake to produce Makefile.in.
#
# Google Test unit tests.  Each test_<name>.cpp is built into the
# unit_<name> program.  There are two kinds of test program (see
# doc/sphinx/project/unit-tests.rst):
#
# - White-box tests of library internals are linked against the
#   libtiff_unit convenience library (a static, never-installed copy of
#   libtiff) so that internal symbols are visible.
# - Black-box tests of the public API include only tiffio.h and link the
#   regular (shared, where built) library, as an application would.

AUTOMAKE_OPTIONS = 1.11 color-tests parallel-tests foreign

EXTRA_DIST = \
	CMakeLists.txt \
	check_api_pins.cmake \
	check_api_pins.sh \
	raw_tiff.h \
	tiff_image_compare.h \
	tiff_test_support.h \
	tool_runner.h

if TIFF_UNITTESTS

# gtest requires C++14 or later; the unit tests use C++20.
AM_CXXFLAGS = -std=gnu++20
AM_CPPFLAGS = -I$(top_srcdir)/libtiff -I$(top_builddir)/libtiff $(GTEST_CFLAGS)

# Shared helpers (in-memory TIFF, diagnostic capture) linked into every test.
check_LTLIBRARIES = libtifftestsupport.la
libtifftestsupport_la_SOURCES = tiff_test_support.cpp tiff_test_support.h \
	raw_tiff.cpp raw_tiff.h \
	tiff_image_compare.cpp tiff_image_compare.h
# Distributed test data, used by the image helpers.
libtifftestsupport_la_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_IMAGES_DIR='"$(abs_top_srcdir)/test/images"' \
	-DTIFFTEST_REFS_DIR='"$(abs_top_srcdir)/test/refs"'

check_PROGRAMS = unit_sanity unit_support unit_swab unit_hash_set unit_aux unit_dirread_internals unit_dirread \
	unit_field_roundtrip \
	unit_public_sanity unit_raw_tiff unit_api_signatures unit_open unit_open_options unit_error \
	unit_get_set_field unit_field_info unit_custom_tags unit_query unit_size \
	unit_scanline_io unit_strip_io unit_tile_io unit_directory \
	unit_custom_directory unit_dirread_types unit_dirread_malformed \
	unit_dirread_striles unit_dirwrite_robustness \
	unit_rgba unit_getimage_formats unit_getimage_orientation \
	unit_getimage_robustness unit_color unit_codec unit_codec_dumpmode \
	unit_codec_fax unit_codec_jpeg unit_codec_lerc unit_codec_luv \
	unit_codec_lzma unit_codec_lzw unit_codec_next unit_codec_packbits \
	unit_codec_pixarlog unit_codec_predict unit_codec_thunder \
	unit_codec_webp unit_codec_zip unit_codec_zstd unit_memory

# The JBIG suite interposes a jbig-kit symbol, so it only exists where
# the codec does.
if HAVE_JBIG
check_PROGRAMS += unit_codec_jbig
endif

# The C++ stream interface (TIFFStreamOpen) lives in the tiffxx library.
if HAVE_CXX
check_PROGRAMS += unit_stream
endif

# The tool subprocess suites drive the command-line tools as child
# processes, so they need the tools to be built.
if TIFF_TOOLS
check_PROGRAMS += unit_tool_tiffcp unit_tool_tiffdump unit_tool_tiffinfo \
	unit_tool_tiffsplit unit_tool_tiff2rgba unit_tool_tiff2bw \
	unit_tool_tiffcrop unit_tool_tiff2ps unit_tool_tiff2pdf \
	unit_tool_ppm2tiff unit_tool_fax2tiff unit_tool_tiffmedian
endif

# The addtiffo suite drives the contrib addtiffo tool, which is only built
# with the contrib directory (built before test/ in the top-level SUBDIRS).
if TIFF_CONTRIB
check_PROGRAMS += unit_tool_addtiffo
endif

unit_sanity_SOURCES = test_sanity.cpp
unit_sanity_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_support_SOURCES = test_support.cpp
unit_support_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_swab_SOURCES = test_swab.cpp
unit_swab_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_hash_set_SOURCES = test_hash_set.cpp
unit_hash_set_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_aux_SOURCES = test_aux.cpp
unit_aux_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_dirread_internals_SOURCES = test_dirread_internals.cpp
unit_dirread_internals_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_dirread_SOURCES = test_dirread.cpp
unit_dirread_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_field_roundtrip_SOURCES = test_field_roundtrip.cpp
unit_field_roundtrip_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

# Black-box tests of the public API link the regular (shared) library.
unit_public_sanity_SOURCES = test_public_sanity.cpp
unit_public_sanity_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_raw_tiff_SOURCES = test_raw_tiff.cpp
unit_raw_tiff_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_api_signatures_SOURCES = test_api_signatures.cpp
unit_api_signatures_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_open_SOURCES = test_open.cpp
unit_open_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_open_options_SOURCES = test_open_options.cpp
unit_open_options_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_error_SOURCES = test_error.cpp
unit_error_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_get_set_field_SOURCES = test_get_set_field.cpp
unit_get_set_field_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_field_info_SOURCES = test_field_info.cpp
unit_field_info_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_custom_tags_SOURCES = test_custom_tags.cpp
unit_custom_tags_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_query_SOURCES = test_query.cpp
unit_query_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_size_SOURCES = test_size.cpp
unit_size_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_STRIP_SIZE_DEFAULT=$(TIFF_TEST_STRIP_SIZE_DEFAULT)
unit_size_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_scanline_io_SOURCES = test_scanline_io.cpp
unit_scanline_io_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_strip_io_SOURCES = test_strip_io.cpp
unit_strip_io_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tile_io_SOURCES = test_tile_io.cpp
unit_tile_io_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_rgba_SOURCES = test_rgba.cpp
unit_rgba_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_getimage_formats_SOURCES = test_getimage_formats.cpp
unit_getimage_formats_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_getimage_orientation_SOURCES = test_getimage_orientation.cpp
unit_getimage_orientation_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_getimage_robustness_SOURCES = test_getimage_robustness.cpp
unit_getimage_robustness_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_directory_SOURCES = test_directory.cpp
unit_directory_CPPFLAGS = $(AM_CPPFLAGS) $(TIFF_TEST_DEFER_STRILE_LOAD_FLAG)
unit_directory_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_custom_directory_SOURCES = test_custom_directory.cpp
unit_custom_directory_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_dirread_types_SOURCES = test_dirread_types.cpp
unit_dirread_types_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_dirread_malformed_SOURCES = test_dirread_malformed.cpp
unit_dirread_malformed_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_dirread_striles_SOURCES = test_dirread_striles.cpp
unit_dirread_striles_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_dirwrite_robustness_SOURCES = test_dirwrite_robustness.cpp
unit_dirwrite_robustness_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_color_SOURCES = test_color.cpp
unit_color_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_SOURCES = test_codec.cpp
unit_codec_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_dumpmode_SOURCES = test_codec_dumpmode.cpp
unit_codec_dumpmode_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_fax_SOURCES = test_codec_fax.cpp
unit_codec_fax_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_jbig_SOURCES = test_codec_jbig.cpp
unit_codec_jbig_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff_unit.la $(GTEST_LIBS)

unit_codec_jpeg_SOURCES = test_codec_jpeg.cpp
unit_codec_jpeg_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)
# 12-bit JPEG: libjpeg-turbo >= 3.0 dual mode, or a separate libjpeg12
unit_codec_jpeg_CPPFLAGS = $(AM_CPPFLAGS)
if HAVE_JPEG
if HAVE_JPEGTURBO_DUAL_MODE_8_12
unit_codec_jpeg_CPPFLAGS += -DTIFFTEST_HAVE_JPEG12
else
if HAVE_JPEG12
unit_codec_jpeg_CPPFLAGS += -DTIFFTEST_HAVE_JPEG12
endif
endif
endif

unit_codec_lerc_SOURCES = test_codec_lerc.cpp
unit_codec_lerc_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_luv_SOURCES = test_codec_luv.cpp
unit_codec_luv_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_lzma_SOURCES = test_codec_lzma.cpp
unit_codec_lzma_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_lzw_SOURCES = test_codec_lzw.cpp
unit_codec_lzw_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_next_SOURCES = test_codec_next.cpp
unit_codec_next_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_packbits_SOURCES = test_codec_packbits.cpp
unit_codec_packbits_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_pixarlog_SOURCES = test_codec_pixarlog.cpp
unit_codec_pixarlog_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_predict_SOURCES = test_codec_predict.cpp
unit_codec_predict_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_thunder_SOURCES = test_codec_thunder.cpp
unit_codec_thunder_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_webp_SOURCES = test_codec_webp.cpp
unit_codec_webp_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_zip_SOURCES = test_codec_zip.cpp
unit_codec_zip_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_codec_zstd_SOURCES = test_codec_zstd.cpp
unit_codec_zstd_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_memory_SOURCES = test_memory.cpp
unit_memory_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_stream_SOURCES = test_stream.cpp
unit_stream_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiffxx.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiffcp_SOURCES = test_tool_tiffcp.cpp tool_runner.h
unit_tool_tiffcp_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)
unit_tool_tiffcp_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'

unit_tool_tiffdump_SOURCES = test_tool_tiffdump.cpp tool_runner.h
unit_tool_tiffdump_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)
unit_tool_tiffdump_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'

unit_tool_tiffinfo_SOURCES = test_tool_tiffinfo.cpp tool_runner.h
unit_tool_tiffinfo_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiffinfo_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiffsplit_SOURCES = test_tool_tiffsplit.cpp tool_runner.h
unit_tool_tiffsplit_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiffsplit_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiff2rgba_SOURCES = test_tool_tiff2rgba.cpp tool_runner.h \
	tool_test_images.h
unit_tool_tiff2rgba_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiff2rgba_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiff2bw_SOURCES = test_tool_tiff2bw.cpp tool_runner.h \
	tool_test_images.h
unit_tool_tiff2bw_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiff2bw_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiffcrop_SOURCES = test_tool_tiffcrop.cpp tool_runner.h \
	tool_test_images.h
unit_tool_tiffcrop_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiffcrop_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiff2ps_SOURCES = test_tool_tiff2ps.cpp tool_runner.h
unit_tool_tiff2ps_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiff2ps_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiff2pdf_SOURCES = test_tool_tiff2pdf.cpp tool_runner.h
unit_tool_tiff2pdf_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiff2pdf_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_ppm2tiff_SOURCES = test_tool_ppm2tiff.cpp tool_runner.h
unit_tool_ppm2tiff_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_ppm2tiff_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_fax2tiff_SOURCES = test_tool_fax2tiff.cpp tool_runner.h
unit_tool_fax2tiff_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_fax2tiff_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_tiffmedian_SOURCES = test_tool_tiffmedian.cpp tool_runner.h
unit_tool_tiffmedian_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/tools"'
unit_tool_tiffmedian_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

unit_tool_addtiffo_SOURCES = test_tool_addtiffo.cpp tool_runner.h
unit_tool_addtiffo_CPPFLAGS = $(AM_CPPFLAGS) \
	-DTIFFTEST_TOOLS_DIR='"$(abs_top_builddir)/contrib/addtiffo"'
unit_tool_addtiffo_LDADD = libtifftestsupport.la \
	$(top_builddir)/libtiff/libtiff.la $(GTEST_LIBS)

# Check that every symbol in the linker map has a pin in
# test_api_signatures.cpp.  The wrapper is generated so that the test runs
# from the build directory with paths into the source directory.
check_SCRIPTS = unit_api_pin_completeness
CLEANFILES = unit_api_pin_completeness

unit_api_pin_completeness: Makefile
	$(AM_V_GEN)echo '#!/bin/sh' > $@-t && \
	echo 'exec $(SHELL) "$(abs_srcdir)/check_api_pins.sh" "$(abs_top_srcdir)/libtiff/libtiff.map" "$(abs_srcdir)/test_api_signatures.cpp"' >> $@-t && \
	chmod +x $@-t && mv $@-t $@

# The tiffcp suite drives the thumbnail tool, which is an EXTRA_PROGRAMS
# member of tools/ that only its own "make check" reaches, so build it
# from here too.  check_SCRIPTS is made before check-TESTS runs
# (check-local is not); the phony target is never up to date, which
# keeps the recursive make current when tools/ sources change.
if TIFF_TOOLS
check_SCRIPTS += tools-thumbnail
.PHONY: tools-thumbnail
tools-thumbnail:
	$(MAKE) -C $(top_builddir)/tools thumbnail$(EXEEXT)
endif

TESTS = $(check_PROGRAMS) unit_api_pin_completeness

endif
