# Tag Image File Format (TIFF) Software
#
# Copyright (C) 2004, Andrey Kiselev <dron@ak4719.spb.edu>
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

# Process this file with automake to produce Makefile.in.

AUTOMAKE_OPTIONS = 1.11 color-tests parallel-tests foreign

SUBDIRS = . unit

LIBTIFF = $(top_builddir)/libtiff/libtiff.la

# Environment parameters to be used during tests
TESTS_ENVIRONMENT = \
	MAKE="$(MAKE)" \
	MAKEFLAGS="$(MAKEFLAGS)" \
	MEMCHECK="$(MEMCHECK)"

EXTRA_DIST = \
	$(REFFILES) \
	$(TESTSCRIPTS) \
	$(IMAGES_EXTRA_DIST) \
	CMakeLists.txt \
	common.sh \
	Tiff2PdfJpegPassthroughTest.cmake \
	TiffSplitTest.cmake \
	TiffTestCommon.cmake \
	TiffTest.cmake \
	TiffcropTiledBilevelTest.cmake

# All of the tests to execute via 'make check'
if TIFF_TESTS
TESTS = $(check_PROGRAMS) $(TESTSCRIPTS_TO_RUN)
endif

# Tests which are expected to fail
XFAIL_TESTS =

# Extra files which should be cleaned by 'make clean'
CLEANFILES = test_packbits.tif o-*

JPEG_DEPENDENT_TESTSCRIPTS=\
	tiff2pdf-jpeg-passthrough.sh \
	tiff2rgba-quad-tile.jpg.sh \
	tiff2rgba-ojpeg_zackthecat_subsamp22_single_strip.sh \
	tiff2rgba-ojpeg_chewey_subsamp21_multi_strip.sh \
	tiff2rgba-ojpeg_single_strip_no_rowsperstrip.sh \
	tiff2rgba-32bpp-None-jpeg.sh \
	tiffcp-32bpp-None-jpeg.sh \
	tiffcrop-32bpp-None-jpeg.sh

if TIFF_TOOLS
TIFF_TOOLS_DEPENDENT_CHECK_PROG=test_tiffmedian_samples test_tiffcp_multibyte_separate test_tiffcp_exif
else
TIFF_TOOLS_DEPENDENT_CHECK_PROG=
endif

if HAVE_JPEG
if TIFF_TOOLS
JPEG_DEPENDENT_CHECK_PROG=raw_decode test_tiff2pdf_jpeg
JPEG_DEPENDENT_TESTSCRIPTS_TO_RUN=$(JPEG_DEPENDENT_TESTSCRIPTS)
endif
else
JPEG_DEPENDENT_CHECK_PROG=
JPEG_DEPENDENT_TESTSCRIPTS_TO_RUN=
endif

if HAVE_JPEG
if HAVE_LZW
JPEG_LZW_DEPENDENT_CHECK_PROG=test_codec_change_write
endif
else
JPEG_LZW_DEPENDENT_CHECK_PROG=
endif

# 12-bit JPEG: libjpeg-turbo >= 3.0 dual mode, or a separate libjpeg12
if HAVE_JPEG
if HAVE_JPEGTURBO_DUAL_MODE_8_12
JPEG12_DEPENDENT_CHECK_PROG=test_jpeg12
else
if HAVE_JPEG12
JPEG12_DEPENDENT_CHECK_PROG=test_jpeg12
endif
endif
else
JPEG12_DEPENDENT_CHECK_PROG=
endif

if HAVE_LZW
LZW_DEPENDENT_CHECK_PROG=test_predictor_encode_tile_failure
else
LZW_DEPENDENT_CHECK_PROG=
endif

JBIG_DEPENDENT_TESTSCRIPTS=\
	tiffcp-lzw-single-strip-jbig.sh

if HAVE_JBIG
JBIG_DEPENDENT_CHECK_PROG=test_jbig_decoded_size
if TIFF_TOOLS
JBIG_DEPENDENT_TESTSCRIPTS_TO_RUN=$(JBIG_DEPENDENT_TESTSCRIPTS)
endif
else
JBIG_DEPENDENT_CHECK_PROG=
JBIG_DEPENDENT_TESTSCRIPTS_TO_RUN=
endif

if HAVE_WEBP
WEBP_DEPENDENT_CHECK_PROG=test_webp_write test_webp_separate
else
WEBP_DEPENDENT_CHECK_PROG=
endif

if HAVE_PIXARLOG
PIXARLOG_DEPENDENT_CHECK_PROG=test_pixarlog_write test_pixarlog_stale_tags
else
PIXARLOG_DEPENDENT_CHECK_PROG=
endif

if BUILD_STATIC
STATIC_CHECK_PROGS=rational_precision2double test_write_read_tags test_transferfunction_write_read test_overflow_ext test_hash_set test_parse_uint32
endif

# Executable programs which need to be built in order to support tests
if TIFF_TESTS
check_PROGRAMS = \
	read_from_user_buffer ascii_tag long_tag short_tag strip_rw rewrite custom_dir custom_dir_EXIF_231 test_user_buffer_decode_failure test_read_buffer_setup test_postdecode_length \
	defer_strile_loading defer_strile_writing test_directory test_IFD_enlargement test_open_options \
	test_append_to_strip test_write_seek_failure test_deflate_extra_data test_ifd_loop_detection test_ycbcr_rgba_strip_read_size test_tile_index_overflow test_exif_custom_ifd test_logluv_stale_tags test_fax3_padding_bits test_RGBAImage test_RGBAImageYCbCrOffsets test_clear_unwritten_buffer testtypes test_signed_tags test_setbytearray_uaf test_ycbcr_tile_crop thunder_decode test_sgilog_small_write_buffer test_sgilog_datafmt_change test_colormap_bitspersample test_write_buffer_size test_dirwrite_asserts test_mixed_read_write logluv_fractional_rows test_ycbcr_tile_row_size $(LZW_DEPENDENT_CHECK_PROG) test_allocfail_set_field test_jpeg_upsampled_dir_switch test_write_after_read_same_strip test_postencode_dir_switch test_negative_size_args test_user_buffer_input_size test_packbits_small_write_buffer test_ycbcr_strip_crop test_jpeg_separate_short_scanline test_ojpeg_short_scanlines $(JPEG_DEPENDENT_CHECK_PROG) $(JPEG_LZW_DEPENDENT_CHECK_PROG) $(WEBP_DEPENDENT_CHECK_PROG) $(JPEG12_DEPENDENT_CHECK_PROG) $(PIXARLOG_DEPENDENT_CHECK_PROG) $(TIFF_TOOLS_DEPENDENT_CHECK_PROG) $(JBIG_DEPENDENT_CHECK_PROG) $(STATIC_CHECK_PROGS)
endif

# Test scripts to execute
BASE_TESTSCRIPTS = \
	ppm2tiff_pbm.sh \
	ppm2tiff_pgm.sh \
	ppm2tiff_ppm.sh \
	fax2tiff.sh \
	tiffcp-g3.sh \
	tiffcp-g3-1d.sh \
	tiffcp-g3-1d-fill.sh \
	tiffcp-g3-2d.sh \
	tiffcp-g3-2d-fill.sh \
	tiffcp-g4.sh \
	tiffcp-logluv.sh \
	tiffcp-thumbnail.sh \
	tiffcp-lzw-compat.sh \
	tiffcp-lzw-scanline-decode.sh \
	tiffdump.sh \
	tiffinfo.sh \
	tiffcp-split.sh \
	tiffcp-split-join.sh \
	tiff2ps-PS1.sh \
	tiff2ps-PS2.sh \
	tiff2ps-PS3.sh \
	tiff2ps-EPS1.sh \
	tiff2pdf.sh \
	tiffcrop-doubleflip-logluv-3c-16b.sh \
	tiffcrop-doubleflip-minisblack-1c-16b.sh \
	tiffcrop-doubleflip-minisblack-1c-8b.sh \
	tiffcrop-doubleflip-minisblack-2c-8b-alpha.sh \
	tiffcrop-doubleflip-miniswhite-1c-1b.sh \
	tiffcrop-doubleflip-palette-1c-1b.sh \
	tiffcrop-doubleflip-palette-1c-4b.sh \
	tiffcrop-doubleflip-palette-1c-8b.sh \
	tiffcrop-doubleflip-rgb-3c-16b.sh \
	tiffcrop-doubleflip-rgb-3c-8b.sh \
	tiffcrop-extract-logluv-3c-16b.sh \
	tiffcrop-extract-minisblack-1c-16b.sh \
	tiffcrop-extract-minisblack-1c-8b.sh \
	tiffcrop-extract-minisblack-2c-8b-alpha.sh \
	tiffcrop-extract-miniswhite-1c-1b.sh \
	tiffcrop-extract-palette-1c-1b.sh \
	tiffcrop-extract-palette-1c-4b.sh \
	tiffcrop-extract-palette-1c-8b.sh \
	tiffcrop-extract-rgb-3c-16b.sh \
	tiffcrop-extract-rgb-3c-8b.sh \
	tiffcrop-extractz14-logluv-3c-16b.sh \
	tiffcrop-extractz14-minisblack-1c-16b.sh \
	tiffcrop-extractz14-minisblack-1c-8b.sh \
	tiffcrop-extractz14-minisblack-2c-8b-alpha.sh \
	tiffcrop-extractz14-miniswhite-1c-1b.sh \
	tiffcrop-extractz14-palette-1c-1b.sh \
	tiffcrop-extractz14-palette-1c-4b.sh \
	tiffcrop-extractz14-palette-1c-8b.sh \
	tiffcrop-extractz14-rgb-3c-16b.sh \
	tiffcrop-extractz14-rgb-3c-8b.sh \
	tiffcrop-R90-logluv-3c-16b.sh \
	tiffcrop-R90-minisblack-1c-16b.sh \
	tiffcrop-R90-minisblack-1c-8b.sh \
	tiffcrop-R90-minisblack-2c-8b-alpha.sh \
	tiffcrop-R90-miniswhite-1c-1b.sh \
	tiffcrop-R90-palette-1c-1b.sh \
	tiffcrop-R90-palette-1c-4b.sh \
	tiffcrop-R90-palette-1c-8b.sh \
	tiffcrop-R90-rgb-3c-16b.sh \
	tiffcrop-R90-rgb-3c-8b.sh \
	tiffcrop-tiled-bilevel.sh \
	tiff2bw-palette-1c-8b.sh \
	tiff2bw-quad-lzw-compat.sh \
	tiff2bw-rgb-3c-8b.sh \
	tiff2rgba-logluv-3c-16b.sh \
	tiff2rgba-minisblack-1c-16b.sh \
	tiff2rgba-minisblack-1c-8b.sh \
	tiff2rgba-minisblack-2c-8b-alpha.sh \
	tiff2rgba-miniswhite-1c-1b.sh \
	tiff2rgba-palette-1c-1b.sh \
	tiff2rgba-palette-1c-4b.sh \
	tiff2rgba-palette-1c-8b.sh \
	tiff2rgba-rgb-3c-16b.sh \
	tiff2rgba-rgb-3c-8b.sh \
	testfax4.sh \
	testfax3_bug_513.sh \
	testfax3_bug54_1dnoEOL.sh \
	testdeflatelaststripextradata.sh

TESTSCRIPTS =$(BASE_TESTSCRIPTS) \
	$(JPEG_DEPENDENT_TESTSCRIPTS) \
	$(JBIG_DEPENDENT_TESTSCRIPTS)

if TIFF_TOOLS
TESTSCRIPTS_TO_RUN=$(BASE_TESTSCRIPTS) \
	$(JPEG_DEPENDENT_TESTSCRIPTS_TO_RUN) \
	$(JBIG_DEPENDENT_TESTSCRIPTS_TO_RUN)
else
TESTSCRIPTS_TO_RUN=
endif

# This list should contain the references files
# from the 'refs' subdirectory
REFFILES = \
	refs/o-tiff2ps-EPS1.ps \
	refs/o-tiff2ps-PS1.ps \
	refs/o-tiff2ps-PS2.ps \
	refs/o-tiff2ps-PS3.ps \
	refs/o-testfax4.tiff \
	refs/o-testfax3_bug_513.tiff \
	refs/o-testfax3_bug54_1dnoEOL.tiff \
	refs/o-deflate-last-strip-extra-data.tiff

# This list should contain all of the TIFF files in the 'images'
# subdirectory which are intended to be used as input images for
# tests.  All of these files should use the extension ".tiff".
TIFFIMAGES = \
	images/logluv-3c-16b.tiff \
	images/minisblack-1c-16b.tiff \
	images/minisblack-1c-8b.tiff \
	images/minisblack-2c-8b-alpha.tiff \
	images/miniswhite-1c-1b.tiff \
	images/palette-1c-1b.tiff \
	images/palette-1c-4b.tiff \
	images/palette-1c-8b.tiff \
	images/rgb-3c-16b.tiff \
	images/rgb-3c-8b.tiff \
	images/quad-tile.jpg.tiff \
	images/quad-lzw-compat.tiff \
	images/lzw-single-strip.tiff \
	images/ojpeg_zackthecat_subsamp22_single_strip.tiff \
	images/ojpeg_chewey_subsamp21_multi_strip.tiff \
	images/ojpeg_single_strip_no_rowsperstrip.tiff \
	images/testfax4.tiff \
	images/deflate-last-strip-extra-data.tiff \
	images/custom_dir_EXIF_GPS.tiff \
	images/testfax3_bug_513.tiff \
	images/32bpp-None.tiff

PNMIMAGES = \
	images/minisblack-1c-8b.pgm \
	images/miniswhite-1c-1b.pbm \
	images/rgb-3c-16b.ppm \
	images/rgb-3c-8b.ppm

# This list should include all of the files in the 'images'
# subdirectory which are intended to be distributed.  This may include
# files which are not currently used by the tests.
IMAGES_EXTRA_DIST = \
	images/README.txt \
	images/miniswhite-1c-1b.g3 \
	images/test_float64_predictor2_le_lzw.tif \
	images/test_float64_predictor2_be_lzw.tif \
	images/tiff_with_subifd_chain.tif \
	images/test_ifd_loop_to_self.tif \
	images/test_ifd_loop_to_first.tif \
	images/test_two_ifds.tif \
	images/test_ifd_loop_subifd.tif \
	images/webp_lossless_rgba_alpha_fully_opaque.tif \
	images/32bpp-None-jpeg.tiff \
	images/testfax3_bug54_1dnoEOL.tif \
	$(PNMIMAGES) \
	$(TIFFIMAGES)

noinst_HEADERS = tifftest.h

test_signed_tags_SOURCES = test_signed_tags.c
test_signed_tags_LDADD = $(LIBTIFF)
ascii_tag_SOURCES = ascii_tag.c
ascii_tag_LDADD = $(LIBTIFF)
long_tag_SOURCES = long_tag.c check_tag.c check_tag.h
long_tag_LDADD = $(LIBTIFF)
short_tag_SOURCES = short_tag.c check_tag.c check_tag.h
short_tag_LDADD = $(LIBTIFF)
strip_rw_SOURCES = strip_rw.c strip.c strip.h test_arrays.c test_arrays.h
strip_rw_LDADD = $(LIBTIFF)
logluv_fractional_rows_SOURCES = logluv_fractional_rows.c
logluv_fractional_rows_LDADD = $(LIBTIFF)
rewrite_SOURCES = rewrite_tag.c
rewrite_LDADD = $(LIBTIFF)
read_from_user_buffer_SOURCES = read_from_user_buffer.c
read_from_user_buffer_LDADD = $(LIBTIFF)
raw_decode_SOURCES = raw_decode.c
raw_decode_LDADD = $(LIBTIFF)
test_tiff2pdf_jpeg_SOURCES = test_tiff2pdf_jpeg.c
test_tiff2pdf_jpeg_LDADD = $(LIBTIFF)
test_codec_change_write_SOURCES = test_codec_change_write.c
test_codec_change_write_LDADD = $(LIBTIFF)
test_jpeg12_SOURCES = test_jpeg12.c
test_jpeg12_LDADD = $(LIBTIFF)

test_webp_separate_SOURCES = test_webp_separate.c
test_webp_separate_LDADD = $(LIBTIFF)
test_tiffmedian_samples_SOURCES = test_tiffmedian_samples.c
test_tiffmedian_samples_LDADD = $(LIBTIFF)
test_tiffmedian_samples_CPPFLAGS = $(AM_CPPFLAGS) -DTIFFMEDIAN_PATH=\"$(top_builddir)/tools/tiffmedian$(EXEEXT)\"
test_tiffcp_exif_SOURCES = test_tiffcp_exif.c
test_tiffcp_exif_LDADD = $(LIBTIFF)
test_tiffcp_exif_CPPFLAGS = $(AM_CPPFLAGS) -DTIFFCP_PATH=\"$(top_builddir)/tools/tiffcp$(EXEEXT)\"
test_jbig_decoded_size_SOURCES = test_jbig_decoded_size.c
test_jbig_decoded_size_LDADD = $(LIBTIFF)
test_tiffcp_multibyte_separate_SOURCES = test_tiffcp_multibyte_separate.c
test_tiffcp_multibyte_separate_LDADD = $(LIBTIFF)
test_tiffcp_multibyte_separate_CPPFLAGS = $(AM_CPPFLAGS) -DTIFFCP_PATH=\"$(top_builddir)/tools/tiffcp$(EXEEXT)\"
custom_dir_SOURCES = custom_dir.c
custom_dir_LDADD = $(LIBTIFF)
thunder_decode_SOURCES = thunder_decode.c
thunder_decode_LDADD = $(LIBTIFF)
test_read_buffer_setup_SOURCES = test_read_buffer_setup.c
test_read_buffer_setup_LDADD = $(LIBTIFF)
test_postdecode_length_SOURCES = test_postdecode_length.c
test_postdecode_length_LDADD = $(LIBTIFF)
test_negative_size_args_SOURCES = test_negative_size_args.c
test_negative_size_args_LDADD = $(LIBTIFF)

test_write_buffer_size_SOURCES = test_write_buffer_size.c
test_write_buffer_size_LDADD = $(LIBTIFF)

if BUILD_STATIC
test_hash_set_SOURCES = test_hash_set.c
test_hash_set_LDADD = $(LIBTIFF)
test_hash_set_LDFLAGS = -static

rational_precision2double_SOURCES = rational_precision2double.c
rational_precision2double_LDADD = $(LIBTIFF)
rational_precision2double_LDFLAGS = -static

test_write_read_tags_SOURCES = test_write_read_tags.c
test_write_read_tags_LDADD = $(LIBTIFF)
test_write_read_tags_LDFLAGS = -static

test_transferfunction_write_read_SOURCES = test_transferfunction_write_read.c
test_transferfunction_write_read_LDADD = $(LIBTIFF)
test_transferfunction_write_read_LDFLAGS = -static
test_overflow_ext_SOURCES = test_overflow_ext.c
test_overflow_ext_LDADD = $(LIBTIFF)
test_overflow_ext_LDFLAGS = -static
test_parse_uint32_SOURCES = test_parse_uint32.c
test_parse_uint32_LDADD = $(LIBTIFF)
test_parse_uint32_LDFLAGS = -static
endif

custom_dir_EXIF_231_SOURCES = custom_dir_EXIF_231.c
custom_dir_EXIF_231_LDADD = $(LIBTIFF)
test_dirwrite_asserts_SOURCES = test_dirwrite_asserts.c
test_dirwrite_asserts_LDADD = $(LIBTIFF)
defer_strile_loading_SOURCES = defer_strile_loading.c
defer_strile_loading_LDADD = $(LIBTIFF)
defer_strile_writing_SOURCES = defer_strile_writing.c
defer_strile_writing_LDADD = $(LIBTIFF)
test_directory_SOURCES = test_directory.c
test_directory_LDADD = $(LIBTIFF)
test_IFD_enlargement_SOURCES = test_IFD_enlargement.c
test_IFD_enlargement_LDADD = $(LIBTIFF)
test_colormap_bitspersample_SOURCES = test_colormap_bitspersample.c
test_colormap_bitspersample_LDADD = $(LIBTIFF)
test_open_options_SOURCES = test_open_options.c
test_open_options_LDADD = $(LIBTIFF)
if HAVE_LZW
test_predictor_encode_tile_failure_SOURCES = test_predictor_encode_tile_failure.c
test_predictor_encode_tile_failure_LDADD = $(LIBTIFF)
endif
test_append_to_strip_SOURCES = test_append_to_strip.c
test_append_to_strip_LDADD = $(LIBTIFF)
test_deflate_extra_data_SOURCES = test_deflate_extra_data.c
test_deflate_extra_data_LDADD = $(LIBTIFF)
test_write_seek_failure_SOURCES = test_write_seek_failure.c
test_write_seek_failure_LDADD = $(LIBTIFF)
test_packbits_small_write_buffer_SOURCES = test_packbits_small_write_buffer.c
test_packbits_small_write_buffer_LDADD = $(LIBTIFF)
test_user_buffer_decode_failure_SOURCES = test_user_buffer_decode_failure.c
test_user_buffer_decode_failure_LDADD = $(LIBTIFF)
test_postencode_dir_switch_SOURCES = test_postencode_dir_switch.c
test_postencode_dir_switch_LDADD = $(LIBTIFF)
test_write_after_read_same_strip_SOURCES = test_write_after_read_same_strip.c
test_write_after_read_same_strip_LDADD = $(LIBTIFF)
test_jpeg_upsampled_dir_switch_SOURCES = test_jpeg_upsampled_dir_switch.c
test_jpeg_upsampled_dir_switch_LDADD = $(LIBTIFF)
test_allocfail_set_field_SOURCES = test_allocfail_set_field.c
test_allocfail_set_field_LDADD = $(LIBTIFF)

test_mixed_read_write_SOURCES = test_mixed_read_write.c
test_mixed_read_write_LDADD = $(LIBTIFF)

test_sgilog_small_write_buffer_SOURCES = test_sgilog_small_write_buffer.c
test_sgilog_small_write_buffer_LDADD = $(LIBTIFF)
test_jpeg_separate_short_scanline_SOURCES = test_jpeg_separate_short_scanline.c
test_jpeg_separate_short_scanline_LDADD = $(LIBTIFF)
test_sgilog_datafmt_change_SOURCES = test_sgilog_datafmt_change.c
test_sgilog_datafmt_change_LDADD = $(LIBTIFF)
test_ifd_loop_detection_CFLAGS = -DSOURCE_DIR=\"@srcdir@\"
test_ifd_loop_detection_SOURCES = test_ifd_loop_detection.c
test_ifd_loop_detection_LDADD = $(LIBTIFF)
test_tile_index_overflow_SOURCES = test_tile_index_overflow.c
test_tile_index_overflow_LDADD = $(LIBTIFF)
test_ycbcr_rgba_strip_read_size_SOURCES = test_ycbcr_rgba_strip_read_size.c
test_ycbcr_rgba_strip_read_size_LDADD = $(LIBTIFF)
test_RGBAImage_SOURCES = test_RGBAImage.c
test_RGBAImage_LDADD = $(LIBTIFF)
test_RGBAImageYCbCrOffsets_SOURCES = test_RGBAImageYCbCrOffsets.c
test_RGBAImageYCbCrOffsets_LDADD = $(LIBTIFF)
test_user_buffer_input_size_SOURCES = test_user_buffer_input_size.c
test_user_buffer_input_size_LDADD = $(LIBTIFF)
test_user_buffer_input_size_CFLAGS = -DSOURCE_DIR=\"@srcdir@\"
test_webp_write_SOURCES = test_webp_write.c
test_webp_write_LDADD = $(LIBTIFF)
test_setbytearray_uaf_SOURCES = test_setbytearray_uaf.c
test_setbytearray_uaf_LDADD = $(LIBTIFF)
test_ycbcr_tile_crop_SOURCES = test_ycbcr_tile_crop.c
test_ycbcr_tile_crop_LDADD = $(LIBTIFF)

test_ycbcr_strip_crop_SOURCES = test_ycbcr_strip_crop.c
test_ycbcr_strip_crop_LDADD = $(LIBTIFF)

test_clear_unwritten_buffer_CFLAGS = -DSOURCE_DIR=\"@srcdir@\"
test_clear_unwritten_buffer_SOURCES = test_clear_unwritten_buffer.c
test_clear_unwritten_buffer_LDADD = $(LIBTIFF)

test_pixarlog_write_SOURCES = test_pixarlog_write.c
test_pixarlog_write_LDADD = $(LIBTIFF)

test_pixarlog_stale_tags_SOURCES = test_pixarlog_stale_tags.c
test_pixarlog_stale_tags_LDADD = $(LIBTIFF)

test_logluv_stale_tags_SOURCES = test_logluv_stale_tags.c
test_logluv_stale_tags_LDADD = $(LIBTIFF)

test_fax3_padding_bits_SOURCES = test_fax3_padding_bits.c
test_fax3_padding_bits_LDADD = $(LIBTIFF)

test_ycbcr_tile_row_size_SOURCES = test_ycbcr_tile_row_size.c
test_ycbcr_tile_row_size_LDADD = $(LIBTIFF)

test_exif_custom_ifd_SOURCES = test_exif_custom_ifd.c
test_exif_custom_ifd_LDADD = $(LIBTIFF)

test_ojpeg_short_scanlines_SOURCES = test_ojpeg_short_scanlines.c
test_ojpeg_short_scanlines_LDADD = $(LIBTIFF)

AM_CPPFLAGS = -I$(top_srcdir)/libtiff

# memcheck: valgrind's memory access checker.
#
# The suppressions which come with valgrind are sometimes insufficient
# to handle certain system library aspects which may be reported and
# which are unrelated to libtiff.  When first starting with a new
# system (or after a major system update), it is good to execute the
# test suite (known to already be passing!) like 'make memcheck
# VALGRIND_EXTRA_OPTS=--gen-suppressions=all' to create valgrind
# suppression entries in the test log.  Make sure that none of the
# suppressions are due to libtiff itself.  Tell valgrind about the
# suppressions by creating a .valgrindrc file with content like:
# --memcheck:suppressions=mysupp.supp
memcheck:
	$(MAKE) MEMCHECK='valgrind --tool=memcheck --leak-check=full --read-var-info=yes \
	--error-exitcode=2 --track-origins=yes --num-callers=12 \
	--quiet $(VALGRIND_EXTRA_OPTS)' check

# ptrcheck: valgrind's experimental pointer checking tool.
ptrcheck:
	$(MAKE) MEMCHECK='valgrind --tool=exp-ptrcheck --quiet $(VALGRIND_EXTRA_OPTS)' check

# tiff2bw is pretty lame so currently only the generated scripts
# tiff2bw-palette-1c-8b.sh, tiff2bw-quad-lzw-compat.sh, and
# tiff2bw-rgb-3c-8b.sh pass tests.
generate-tiff2bw-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiff2bw-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiff2bw-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFF2BW\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

generate-tiff2rgba-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiff2rgba-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiff2rgba-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFF2RGBA\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

# Test rotations
generate-tiffcrop-R90-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiffcrop-R90-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiffcrop-R90-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFFCROP -R90\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

# Test flip (mirror)
generate-tiffcrop-doubleflip-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiffcrop-doubleflip-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiffcrop-doubleflip-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFFCROP -F both\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

# Test extracting a section 100 pixels wide and 100 pixels high
generate-tiffcrop-extract-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiffcrop-extract-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiffcrop-extract-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFFCROP -U px -E top -X 60 -Y 60\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

# Test extracting the first and fourth quarters from the left side.
generate-tiffcrop-extractz14-tests:
	for file in $(TIFFIMAGES) ; \
	do \
	base=`basename $$file .tiff` ; \
	testscript=$(srcdir)/tiffcrop-extractz14-$$base.sh ; \
	( \
	  echo "#!/bin/sh" ; \
	  echo "# Generated file, master is Makefile.am" ; \
	  echo ". \$${srcdir:-.}/common.sh" ; \
	  echo "infile=\"\$$srcdir/$$file\"" ; \
	  echo "outfile=\"o-tiffcrop-extractz14-$$base.tiff\"" ; \
	  echo "f_test_convert \"\$$TIFFCROP -E left -Z1:4,2:4\" \$$infile \$$outfile" ; \
	  echo "f_tiffinfo_validate \$$outfile" ; \
	) > $$testscript ; \
	chmod +x $$testscript ; \
	done

generate-tiffcrop-tests: \
	generate-tiffcrop-R90-tests \
	generate-tiffcrop-doubleflip-tests \
	generate-tiffcrop-extract-tests \
	generate-tiffcrop-extractz14-tests

generate-tests: \
	generate-tiff2bw-tests \
	generate-tiff2rgba-tests \
	generate-tiffcrop-tests
