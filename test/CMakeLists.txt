# CMake build for libtiff
#
# Copyright © 2015 Open Microscopy Environment / University of Dundee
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

# Images for tiff2bw (8-bit RGB only)
set(RGBIMAGES
    images/palette-1c-8b.tiff
    images/rgb-3c-8b.tiff
    images/quad-lzw-compat.tiff
)

# This list should contain all of the TIFF files in the 'images'
# subdirectory which are intended to be used as input images for
# tests.  All of these files should use the extension ".tiff".
set(TIFFIMAGES
    images/custom_dir_EXIF_GPS.tiff
    images/logluv-3c-16b.tiff
    images/minisblack-1c-16b.tiff
    images/minisblack-1c-8b.tiff
    images/minisblack-2c-8b-alpha.tiff
    images/miniswhite-1c-1b.tiff
    images/palette-1c-1b.tiff
    images/palette-1c-4b.tiff
    images/palette-1c-8b.tiff
    images/rgb-3c-16b.tiff
    images/rgb-3c-8b.tiff
    images/quad-lzw-compat.tiff
    images/lzw-single-strip.tiff
    images/testfax4.tiff
    images/testfax3_bug_513.tiff
    images/32bpp-None.tiff
)
# TIFF images using old-jpeg.  Unused unless JPEG support is enabled.
set(TIFFIMAGES_OJPEG)

if(JPEG_SUPPORT)
    list(APPEND TIFFIMAGES images/quad-tile.jpg.tiff)
endif()

if (OJPEG_SUPPORT)
    list(APPEND TIFFIMAGES_OJPEG
        images/ojpeg_zackthecat_subsamp22_single_strip.tiff
        images/ojpeg_chewey_subsamp21_multi_strip.tiff
        images/ojpeg_single_strip_no_rowsperstrip.tiff
    )
endif()

set(BMPIMAGES
    images/palette-1c-8b.bmp
    images/rgb-3c-8b.bmp)

set(GIFIMAGES
    images/palette-1c-8b.gif)

set(PNMIMAGES
    images/minisblack-1c-8b.pgm
    images/miniswhite-1c-1b.pbm
    images/rgb-3c-16b.ppm
    images/rgb-3c-8b.ppm)

# All uncompressed image files
set(UNCOMPRESSEDIMAGES
    images/minisblack-1c-16b.tiff
    images/minisblack-1c-8b.tiff
    images/miniswhite-1c-1b.tiff
    images/palette-1c-1b.tiff
    images/palette-1c-4b.tiff
    images/palette-1c-8b.tiff
    images/rgb-3c-8b.tiff)

# This list should include all of the files in the 'images'
# subdirectory which are intended to be distributed.  This may include
# files which are not currently used by the tests.
set(IMAGES_EXTRA_DIST
    images/README.txt
    images/miniswhite-1c-1b.g3
    images/32bpp-None-jpeg.tiff
    ${BMPIMAGES}
    ${GIFIMAGES}
    ${PNMIMAGES}
    ${TIFFIMAGES})

set(noinst_HEADERS tifftest.h)

set(simple_tests)

# Test programs
add_executable(test_signed_tags ../placeholder.h)
target_sources(test_signed_tags PRIVATE test_signed_tags.c)
set_target_properties(test_signed_tags PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_signed_tags PRIVATE tiff tiff_port)
list(APPEND simple_tests test_signed_tags)

add_executable(ascii_tag ../placeholder.h)
target_sources(ascii_tag PRIVATE ascii_tag.c)
set_target_properties(ascii_tag PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(ascii_tag PRIVATE tiff tiff_port)
list(APPEND simple_tests ascii_tag)

add_executable(long_tag ../placeholder.h)
target_sources(long_tag PRIVATE long_tag.c check_tag.c)
set_target_properties(long_tag PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(long_tag PRIVATE tiff tiff_port)
list(APPEND simple_tests long_tag)

add_executable(short_tag ../placeholder.h)
target_sources(short_tag PRIVATE short_tag.c check_tag.c)
set_target_properties(short_tag PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(short_tag PRIVATE tiff tiff_port)
list(APPEND simple_tests short_tag)

add_executable(strip_rw ../placeholder.h)
target_sources(strip_rw PRIVATE strip_rw.c strip.c test_arrays.c test_arrays.h)
set_target_properties(strip_rw PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(strip_rw PRIVATE tiff tiff_port)
list(APPEND simple_tests strip_rw)

# LogLuv strip/tile row-multiple precondition (tif_luv.c)
add_executable(logluv_fractional_rows ../placeholder.h)
target_sources(logluv_fractional_rows PRIVATE logluv_fractional_rows.c)
set_target_properties(logluv_fractional_rows PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(logluv_fractional_rows PRIVATE tiff tiff_port)
list(APPEND simple_tests logluv_fractional_rows)

add_executable(rewrite ../placeholder.h)
target_sources(rewrite PRIVATE rewrite_tag.c)
set_target_properties(rewrite PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(rewrite PRIVATE tiff tiff_port)
list(APPEND simple_tests rewrite)

if(JPEG_SUPPORT)
  add_executable(raw_decode ../placeholder.h)
  target_sources(raw_decode PRIVATE raw_decode.c)
  set_target_properties(raw_decode PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(raw_decode PRIVATE tiff tiff_port JPEG::JPEG)
  list(APPEND simple_tests raw_decode)

  # Helper for the tiff2pdf-jpeg-passthrough test; not a test by itself.
  add_executable(test_tiff2pdf_jpeg ../placeholder.h)
  target_sources(test_tiff2pdf_jpeg PRIVATE test_tiff2pdf_jpeg.c)
  set_target_properties(test_tiff2pdf_jpeg PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_tiff2pdf_jpeg PRIVATE tiff tiff_port)

  if(LZW_SUPPORT)
    add_executable(test_codec_change_write ../placeholder.h)
    target_sources(test_codec_change_write PRIVATE test_codec_change_write.c)
    set_target_properties(test_codec_change_write PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(test_codec_change_write PRIVATE tiff tiff_port)
    list(APPEND simple_tests test_codec_change_write)
  endif()

  if(HAVE_JPEGTURBO_DUAL_MODE_8_12 OR JPEG_DUAL_MODE_8_12)
    add_executable(test_jpeg12 ../placeholder.h)
    target_sources(test_jpeg12 PRIVATE test_jpeg12.c)
    set_target_properties(test_jpeg12 PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(test_jpeg12 PRIVATE tiff tiff_port)
    list(APPEND simple_tests test_jpeg12)
  endif()
endif()

if(WEBP_SUPPORT)
  add_executable(test_webp_separate ../placeholder.h)
  target_sources(test_webp_separate PRIVATE test_webp_separate.c)
  set_target_properties(test_webp_separate PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_webp_separate PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_webp_separate)

  add_executable(test_webp_write ../placeholder.h)
  target_sources(test_webp_write PRIVATE test_webp_write.c)
  set_target_properties(test_webp_write PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_webp_write PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_webp_write)
endif()

add_executable(thunder_decode ../placeholder.h)
target_sources(thunder_decode PRIVATE thunder_decode.c)
set_target_properties(thunder_decode PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(thunder_decode PRIVATE tiff tiff_port)
list(APPEND simple_tests thunder_decode)

add_executable(test_read_buffer_setup ../placeholder.h)
target_sources(test_read_buffer_setup PRIVATE test_read_buffer_setup.c)
set_target_properties(test_read_buffer_setup PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_read_buffer_setup PRIVATE tiff tiff_port)
list(APPEND simple_tests test_read_buffer_setup)
add_executable(test_postdecode_length ../placeholder.h)
target_sources(test_postdecode_length PRIVATE test_postdecode_length.c)
set_target_properties(test_postdecode_length PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_postdecode_length PRIVATE tiff tiff_port)
list(APPEND simple_tests test_postdecode_length)
add_executable(test_write_buffer_size ../placeholder.h)
target_sources(test_write_buffer_size PRIVATE test_write_buffer_size.c)
set_target_properties(test_write_buffer_size PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_write_buffer_size PRIVATE tiff)
list(APPEND simple_tests test_write_buffer_size)

add_executable(test_negative_size_args ../placeholder.h)
target_sources(test_negative_size_args PRIVATE test_negative_size_args.c)
set_target_properties(test_negative_size_args PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_negative_size_args PRIVATE tiff)
list(APPEND simple_tests test_negative_size_args)

add_executable(read_from_user_buffer ../placeholder.h)
target_sources(read_from_user_buffer PRIVATE read_from_user_buffer.c)
target_link_libraries(read_from_user_buffer PRIVATE tiff tiff_port)
list(APPEND simple_tests read_from_user_buffer)

# The test interposes jbg_dec_getsize() with a weak definition.  MSVC has
# no weak symbols: the test could only ever skip there (libtiff resolves the
# symbol in a JBIG DLL), and with a static libjbig its definition is a
# duplicate (LNK2005).
set(TIFF_TEST_JBIG_INTERPOSE FALSE)
if(JBIG_SUPPORT AND NOT MSVC)
  set(TIFF_TEST_JBIG_INTERPOSE TRUE)
endif()
if(TIFF_TEST_JBIG_INTERPOSE)
  add_executable(test_jbig_decoded_size ../placeholder.h)
  target_sources(test_jbig_decoded_size PRIVATE test_jbig_decoded_size.c)
  set_target_properties(test_jbig_decoded_size PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_jbig_decoded_size PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_jbig_decoded_size)
endif()

add_executable(custom_dir ../placeholder.h)
target_sources(custom_dir PRIVATE custom_dir.c)
set_target_properties(custom_dir PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(custom_dir PRIVATE tiff tiff_port)
list(APPEND simple_tests custom_dir)

# Uses private functions from static library
if(NOT BUILD_SHARED_LIBS)
  add_executable(test_hash_set ../placeholder.h)
  target_sources(test_hash_set PRIVATE test_hash_set.c)
  set_target_properties(test_hash_set PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_hash_set PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_hash_set)

  add_executable(rational_precision2double ../placeholder.h)
  target_sources(rational_precision2double PRIVATE rational_precision2double.c)
  set_target_properties(rational_precision2double PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(rational_precision2double PRIVATE tiff tiff_port)
  list(APPEND simple_tests rational_precision2double)
  
  add_executable(test_write_read_tags ../placeholder.h)
  target_sources(test_write_read_tags PRIVATE test_write_read_tags.c)
  set_target_properties(test_write_read_tags PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_write_read_tags PRIVATE tiff)
  list(APPEND simple_tests test_write_read_tags)
  
  add_executable(test_transferfunction_write_read ../placeholder.h)
  target_sources(test_transferfunction_write_read PRIVATE test_transferfunction_write_read.c)
  set_target_properties(test_transferfunction_write_read PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_transferfunction_write_read PRIVATE tiff)
  list(APPEND simple_tests test_transferfunction_write_read)

  add_executable(test_overflow_ext ../placeholder.h)
  target_sources(test_overflow_ext PRIVATE test_overflow_ext.c)
  set_target_properties(test_overflow_ext PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_overflow_ext PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_overflow_ext)

  add_executable(test_parse_uint32 ../placeholder.h)
  target_sources(test_parse_uint32 PRIVATE test_parse_uint32.c)
  set_target_properties(test_parse_uint32 PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_parse_uint32 PRIVATE tiff)
  list(APPEND simple_tests test_parse_uint32)
endif()

add_executable(custom_dir_EXIF_231 ../placeholder.h)
target_sources(custom_dir_EXIF_231 PRIVATE custom_dir_EXIF_231.c)
set_target_properties(custom_dir_EXIF_231 PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(custom_dir_EXIF_231 PRIVATE tiff tiff_port)
list(APPEND simple_tests custom_dir_EXIF_231)

add_executable(test_dirwrite_asserts ../placeholder.h)
target_sources(test_dirwrite_asserts PRIVATE test_dirwrite_asserts.c)
target_link_libraries(test_dirwrite_asserts PRIVATE tiff tiff_port)
list(APPEND simple_tests test_dirwrite_asserts)

add_executable(defer_strile_loading ../placeholder.h)
target_sources(defer_strile_loading PRIVATE defer_strile_loading.c)
set_target_properties(defer_strile_loading PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(defer_strile_loading PRIVATE tiff tiff_port)
list(APPEND simple_tests defer_strile_loading)

add_executable(defer_strile_writing ../placeholder.h)
target_sources(defer_strile_writing PRIVATE defer_strile_writing.c)
set_target_properties(defer_strile_writing PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(defer_strile_writing PRIVATE tiff tiff_port)
list(APPEND simple_tests defer_strile_writing)

add_executable(test_directory ../placeholder.h)
target_sources(test_directory PRIVATE test_directory.c)
set_target_properties(test_directory PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_directory PRIVATE tiff tiff_port)
list(APPEND simple_tests test_directory)

add_executable(test_IFD_enlargement ../placeholder.h)
target_sources(test_IFD_enlargement PRIVATE test_IFD_enlargement.c)
set_target_properties(test_IFD_enlargement PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_IFD_enlargement PRIVATE tiff tiff_port)
list(APPEND simple_tests test_IFD_enlargement)

add_executable(testtypes ../placeholder.h)
target_sources(testtypes PRIVATE testtypes.c)
set_target_properties(testtypes PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(testtypes PRIVATE tiff tiff_port)
list(APPEND simple_tests testtypes)

add_executable(test_open_options ../placeholder.h)
target_sources(test_open_options PRIVATE test_open_options.c)
set_target_properties(test_open_options PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_open_options PRIVATE tiff tiff_port)
list(APPEND simple_tests test_open_options)

if(LZW_SUPPORT)
  add_executable(test_predictor_encode_tile_failure ../placeholder.h)
  target_sources(test_predictor_encode_tile_failure PRIVATE test_predictor_encode_tile_failure.c)
  target_link_libraries(test_predictor_encode_tile_failure PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_predictor_encode_tile_failure)

  add_executable(test_mixed_read_write ../placeholder.h)
  target_sources(test_mixed_read_write PRIVATE test_mixed_read_write.c)
  set_target_properties(test_mixed_read_write PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_mixed_read_write PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_mixed_read_write)
endif()

add_executable(test_append_to_strip ../placeholder.h)
target_sources(test_append_to_strip PRIVATE test_append_to_strip.c)
set_target_properties(test_append_to_strip PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_append_to_strip PRIVATE tiff tiff_port)
list(APPEND simple_tests test_append_to_strip)

add_executable(test_deflate_extra_data ../placeholder.h)
target_sources(test_deflate_extra_data PRIVATE test_deflate_extra_data.c)
set_target_properties(test_deflate_extra_data PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_deflate_extra_data PRIVATE tiff tiff_port)
list(APPEND simple_tests test_deflate_extra_data)

add_executable(test_write_seek_failure ../placeholder.h)
target_sources(test_write_seek_failure PRIVATE test_write_seek_failure.c)
set_target_properties(test_write_seek_failure PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_write_seek_failure PRIVATE tiff tiff_port)
list(APPEND simple_tests test_write_seek_failure)

add_executable(test_packbits_small_write_buffer ../placeholder.h)
target_sources(test_packbits_small_write_buffer PRIVATE test_packbits_small_write_buffer.c)
set_target_properties(test_packbits_small_write_buffer PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_packbits_small_write_buffer PRIVATE tiff tiff_port)
list(APPEND simple_tests test_packbits_small_write_buffer)

add_executable(test_user_buffer_decode_failure ../placeholder.h)
target_sources(test_user_buffer_decode_failure PRIVATE test_user_buffer_decode_failure.c)
set_target_properties(test_user_buffer_decode_failure PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_user_buffer_decode_failure PRIVATE tiff tiff_port)
list(APPEND simple_tests test_user_buffer_decode_failure)

add_executable(test_postencode_dir_switch ../placeholder.h)
target_sources(test_postencode_dir_switch PRIVATE test_postencode_dir_switch.c)
set_target_properties(test_postencode_dir_switch PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_postencode_dir_switch PRIVATE tiff tiff_port)
list(APPEND simple_tests test_postencode_dir_switch)

add_executable(test_write_after_read_same_strip ../placeholder.h)
target_sources(test_write_after_read_same_strip PRIVATE test_write_after_read_same_strip.c)
set_target_properties(test_write_after_read_same_strip PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_write_after_read_same_strip PRIVATE tiff tiff_port)
list(APPEND simple_tests test_write_after_read_same_strip)

add_executable(test_jpeg_upsampled_dir_switch ../placeholder.h)
target_sources(test_jpeg_upsampled_dir_switch PRIVATE test_jpeg_upsampled_dir_switch.c)
set_target_properties(test_jpeg_upsampled_dir_switch PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_jpeg_upsampled_dir_switch PRIVATE tiff tiff_port)
list(APPEND simple_tests test_jpeg_upsampled_dir_switch)

add_executable(test_allocfail_set_field ../placeholder.h)
target_sources(test_allocfail_set_field PRIVATE test_allocfail_set_field.c)
set_target_properties(test_allocfail_set_field PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_allocfail_set_field PRIVATE tiff tiff_port)
list(APPEND simple_tests test_allocfail_set_field)

add_executable(test_sgilog_small_write_buffer ../placeholder.h)
target_sources(test_sgilog_small_write_buffer PRIVATE test_sgilog_small_write_buffer.c)
set_target_properties(test_sgilog_small_write_buffer PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_sgilog_small_write_buffer PRIVATE tiff tiff_port)
list(APPEND simple_tests test_sgilog_small_write_buffer)

add_executable(test_jpeg_separate_short_scanline ../placeholder.h)
target_sources(test_jpeg_separate_short_scanline PRIVATE test_jpeg_separate_short_scanline.c)
set_target_properties(test_jpeg_separate_short_scanline PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_jpeg_separate_short_scanline PRIVATE tiff tiff_port)
list(APPEND simple_tests test_jpeg_separate_short_scanline)

add_executable(test_sgilog_datafmt_change ../placeholder.h)
target_sources(test_sgilog_datafmt_change PRIVATE test_sgilog_datafmt_change.c)
set_target_properties(test_sgilog_datafmt_change PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_sgilog_datafmt_change PRIVATE tiff tiff_port)
list(APPEND simple_tests test_sgilog_datafmt_change)

add_executable(test_ifd_loop_detection ../placeholder.h)
target_sources(test_ifd_loop_detection PRIVATE test_ifd_loop_detection.c)
set_target_properties(test_ifd_loop_detection PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ifd_loop_detection PRIVATE tiff tiff_port)
target_compile_definitions(test_ifd_loop_detection PRIVATE SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\")
list(APPEND simple_tests test_ifd_loop_detection)

add_executable(test_tile_index_overflow ../placeholder.h)
target_sources(test_tile_index_overflow PRIVATE test_tile_index_overflow.c)
set_target_properties(test_tile_index_overflow PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_tile_index_overflow PRIVATE tiff tiff_port)
list(APPEND simple_tests test_tile_index_overflow)

if(PIXARLOG_SUPPORT)
  add_executable(test_pixarlog_write ../placeholder.h)
  target_sources(test_pixarlog_write PRIVATE test_pixarlog_write.c)
  set_target_properties(test_pixarlog_write PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_pixarlog_write PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_pixarlog_write)

  add_executable(test_pixarlog_stale_tags ../placeholder.h)
  target_sources(test_pixarlog_stale_tags PRIVATE test_pixarlog_stale_tags.c)
  set_target_properties(test_pixarlog_stale_tags PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_pixarlog_stale_tags PRIVATE tiff tiff_port)
  list(APPEND simple_tests test_pixarlog_stale_tags)
endif()

add_executable(test_colormap_bitspersample ../placeholder.h)
target_sources(test_colormap_bitspersample PRIVATE test_colormap_bitspersample.c)
set_target_properties(test_colormap_bitspersample PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_colormap_bitspersample PRIVATE tiff tiff_port)
list(APPEND simple_tests test_colormap_bitspersample)

add_executable(test_ycbcr_rgba_strip_read_size ../placeholder.h)
target_sources(test_ycbcr_rgba_strip_read_size PRIVATE test_ycbcr_rgba_strip_read_size.c)
set_target_properties(test_ycbcr_rgba_strip_read_size PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ycbcr_rgba_strip_read_size PRIVATE tiff tiff_port)
list(APPEND simple_tests test_ycbcr_rgba_strip_read_size)

add_executable(test_RGBAImage ../placeholder.h)
target_sources(test_RGBAImage PRIVATE test_RGBAImage.c)
set_target_properties(test_RGBAImage PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_RGBAImage PRIVATE tiff tiff_port)
target_compile_definitions(test_RGBAImage PRIVATE SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\")
list(APPEND simple_tests test_RGBAImage)

add_executable(test_user_buffer_input_size ../placeholder.h)
target_sources(test_user_buffer_input_size PRIVATE test_user_buffer_input_size.c)
set_target_properties(test_user_buffer_input_size PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_user_buffer_input_size PRIVATE tiff tiff_port)
target_compile_definitions(test_user_buffer_input_size PRIVATE SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
list(APPEND simple_tests test_user_buffer_input_size)

add_executable(test_setbytearray_uaf ../placeholder.h)
target_sources(test_setbytearray_uaf PRIVATE test_setbytearray_uaf.c)
set_target_properties(test_setbytearray_uaf PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_setbytearray_uaf PRIVATE tiff tiff_port)
list(APPEND simple_tests test_setbytearray_uaf)

add_executable(test_ycbcr_tile_crop ../placeholder.h)
target_sources(test_ycbcr_tile_crop PRIVATE test_ycbcr_tile_crop.c)
set_target_properties(test_ycbcr_tile_crop PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ycbcr_tile_crop PRIVATE tiff tiff_port)
list(APPEND simple_tests test_ycbcr_tile_crop)

add_executable(test_ycbcr_strip_crop ../placeholder.h)
target_sources(test_ycbcr_strip_crop PRIVATE test_ycbcr_strip_crop.c)
set_target_properties(test_ycbcr_strip_crop PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ycbcr_strip_crop PRIVATE tiff tiff_port)
list(APPEND simple_tests test_ycbcr_strip_crop)

add_executable(test_clear_unwritten_buffer ../placeholder.h)
target_sources(test_clear_unwritten_buffer PRIVATE test_clear_unwritten_buffer.c)
set_target_properties(test_clear_unwritten_buffer PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_clear_unwritten_buffer PRIVATE tiff tiff_port)
target_compile_definitions(test_clear_unwritten_buffer PRIVATE SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\")
list(APPEND simple_tests test_clear_unwritten_buffer)

add_executable(test_logluv_stale_tags ../placeholder.h)
target_sources(test_logluv_stale_tags PRIVATE test_logluv_stale_tags.c)
set_target_properties(test_logluv_stale_tags PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_logluv_stale_tags PRIVATE tiff tiff_port)
list(APPEND simple_tests test_logluv_stale_tags)

add_executable(test_fax3_padding_bits ../placeholder.h)
target_sources(test_fax3_padding_bits PRIVATE test_fax3_padding_bits.c)
set_target_properties(test_fax3_padding_bits PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_fax3_padding_bits PRIVATE tiff tiff_port)
list(APPEND simple_tests test_fax3_padding_bits)

if(tiff-tools)
  add_executable(test_tiffmedian_samples ../placeholder.h)
  target_sources(test_tiffmedian_samples PRIVATE test_tiffmedian_samples.c)
  set_target_properties(test_tiffmedian_samples PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_tiffmedian_samples PRIVATE tiff tiff_port)
  target_compile_definitions(test_tiffmedian_samples
                             PRIVATE TIFFMEDIAN_PATH="$<TARGET_FILE:tiffmedian>")
  add_dependencies(test_tiffmedian_samples tiffmedian)
  list(APPEND simple_tests test_tiffmedian_samples)

  add_executable(test_tiffcp_exif ../placeholder.h)
  target_sources(test_tiffcp_exif PRIVATE test_tiffcp_exif.c)
  set_target_properties(test_tiffcp_exif PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_tiffcp_exif PRIVATE tiff tiff_port)
  target_compile_definitions(test_tiffcp_exif
                             PRIVATE TIFFCP_PATH="$<TARGET_FILE:tiffcp>")
  add_dependencies(test_tiffcp_exif tiffcp)
  list(APPEND simple_tests test_tiffcp_exif)
endif()

add_executable(test_RGBAImageYCbCrOffsets ../placeholder.h)
target_sources(test_RGBAImageYCbCrOffsets PRIVATE test_RGBAImageYCbCrOffsets.c)
set_target_properties(test_RGBAImageYCbCrOffsets PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_RGBAImageYCbCrOffsets PRIVATE tiff tiff_port)
list(APPEND simple_tests test_RGBAImageYCbCrOffsets)

add_executable(test_ycbcr_tile_row_size ../placeholder.h)
target_sources(test_ycbcr_tile_row_size PRIVATE test_ycbcr_tile_row_size.c)
set_target_properties(test_ycbcr_tile_row_size PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ycbcr_tile_row_size PRIVATE tiff tiff_port)
list(APPEND simple_tests test_ycbcr_tile_row_size)
if(tiff-tools)
  add_executable(test_tiffcp_multibyte_separate ../placeholder.h)
  target_sources(test_tiffcp_multibyte_separate
                 PRIVATE test_tiffcp_multibyte_separate.c)
  set_target_properties(test_tiffcp_multibyte_separate
                        PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(test_tiffcp_multibyte_separate PRIVATE tiff tiff_port)
  target_compile_definitions(test_tiffcp_multibyte_separate
                             PRIVATE TIFFCP_PATH="$<TARGET_FILE:tiffcp>")
  add_dependencies(test_tiffcp_multibyte_separate tiffcp)
  list(APPEND simple_tests test_tiffcp_multibyte_separate)
endif()
add_executable(test_exif_custom_ifd ../placeholder.h)
target_sources(test_exif_custom_ifd PRIVATE test_exif_custom_ifd.c)
set_target_properties(test_exif_custom_ifd PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_exif_custom_ifd PRIVATE tiff tiff_port)
list(APPEND simple_tests test_exif_custom_ifd)

add_executable(test_ojpeg_short_scanlines ../placeholder.h)
target_sources(test_ojpeg_short_scanlines PRIVATE test_ojpeg_short_scanlines.c)
set_target_properties(test_ojpeg_short_scanlines PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(test_ojpeg_short_scanlines PRIVATE tiff tiff_port)
list(APPEND simple_tests test_ojpeg_short_scanlines)

# Apply C++ compatibility mode to all test targets if enabled
foreach(target ${simple_tests})
  tiff_target_compile_as_cxx(${target})
endforeach()

if(WEBP_SUPPORT AND EMSCRIPTEN)
  # Emscripten is pretty finnicky about linker flags.
  # It needs --shared-memory if and only if atomics or bulk-memory is used.
  foreach(target
          ascii_tag
          long_tag
          short_tag
          strip_rw
          rewrite
          custom_dir
          defer_strile_loading
          defer_strile_writing
          )
    target_link_options(${target} PUBLIC "-Wl,--shared-memory")
  endforeach()
  if(JPEG_SUPPORT)
    target_link_options(raw_decode PUBLIC "-Wl,--shared-memory")
  endif()
endif()

set(TEST_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/output")
file(MAKE_DIRECTORY "${TEST_OUTPUT}")

set(tiff_test_extra_args "-DLIBTIFF=$<TARGET_FILE:tiff>")

if(tiff-tools)
  list(APPEND tiff_test_extra_args "-DTIFFCP=$<TARGET_FILE:tiffcp>")
  list(APPEND tiff_test_extra_args "-DTIFFINFO=$<TARGET_FILE:tiffinfo>")
  list(APPEND tiff_test_extra_args "-DTIFFSPLIT=$<TARGET_FILE:tiffsplit>")
endif()

if(WIN32)
  list(APPEND tiff_test_extra_args "-DWIN32=${WIN32}")
endif()
if(CYGWIN)
  list(APPEND tiff_test_extra_args "-DCYGWIN=${CYGWIN}")
endif()

function(tiff_test_convert name command1 command2 command3 infile outfile validate)
  add_test(NAME "${name}"
           COMMAND "${CMAKE_COMMAND}"
           "-DCONVERT_COMMAND1=${command1}"
           "-DCONVERT_COMMAND2=${command2}"
           "-DCONVERT_COMMAND3=${command3}"
           "-DINFILE=${infile}"
           "-DOUTFILE=${outfile}"
           "-DVALIDATE=${validate}"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffTest.cmake")
endfunction()

function(tiff_test_stdout name suffix command infile outfile)
  if (suffix)
     set(name "${name}-${suffix}")
  endif()
  add_test(NAME "${name}"
           COMMAND "${CMAKE_COMMAND}"
           "-DSTDOUT_COMMAND=${command}"
           "-DINFILE=${infile}"
           "-DOUTFILE=${outfile}"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffTest.cmake")
endfunction()

function(tiff_test_stdout_noargs name command)
  add_test(NAME "${name}"
          COMMAND "${CMAKE_COMMAND}"
          "-DSTDOUT_COMMAND=$<TARGET_FILE:${command}>"
          ${tiff_test_extra_args}
          -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffTest.cmake"
          WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties("${name}" PROPERTIES ENVIRONMENT
          "srcdir=${CMAKE_CURRENT_SOURCE_DIR}")
endfunction()

function(tiff_test_reader name command infile)
  add_test(NAME "${name}"
           COMMAND "${CMAKE_COMMAND}"
           "-DREADER_COMMAND=${command}"
           "-DINFILE=${infile}"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffTest.cmake")
endfunction()

function(add_convert_test_multi_out_in commandname1 commandname2 commandname3
      categoryname commandargs1 commandargs2 commandargs3
      image validate)
  string(REPLACE " " "^" escaped_commandargs1 "${commandargs1}")
  string(REPLACE " " "^" escaped_commandargs2 "${commandargs2}")
  string(REPLACE " " "^" escaped_commandargs3 "${commandargs3}")
  get_filename_component(name "${image}" NAME)
  get_filename_component(base "${image}" NAME_WE)
  set(testname "${commandname1}-${categoryname}-${base}")
  if(commandname1)
    set(command1
        "$<TARGET_FILE:${commandname1}>^${escaped_commandargs1}")
  else()
    set(command1)
  endif()
  if(commandname2)
    set(command2
        "$<TARGET_FILE:${commandname2}>^${escaped_commandargs2}")
  else()
    set(command2)
  endif()
  if(commandname3)
    set(command3
        "$<TARGET_FILE:${commandname3}>^${escaped_commandargs3}")
  else()
    set(command3)
  endif()
  set(infile "${TEST_OUTPUT}/${image}")
  set(outfile "${TEST_OUTPUT}/${commandname1}-${categoryname}-${base}.tiff")
  tiff_test_convert("${testname}" "${command1}" "${command2}" "${command3}"
                    "${infile}" "${outfile}" "${validate}")
endfunction()

function(add_convert_test_multi commandname1 commandname2 commandname3
      categoryname commandargs1 commandargs2 commandargs3
      image validate)
  string(REPLACE " " "^" escaped_commandargs1 "${commandargs1}")
  string(REPLACE " " "^" escaped_commandargs2 "${commandargs2}")
  string(REPLACE " " "^" escaped_commandargs3 "${commandargs3}")
  get_filename_component(name "${image}" NAME)
  get_filename_component(base "${image}" NAME_WE)
  set(testname "${commandname1}-${categoryname}-${base}")
  if(commandname1)
    set(command1
        "$<TARGET_FILE:${commandname1}>^${escaped_commandargs1}")
  else()
    set(command1)
  endif()
  if(commandname2)
    set(command2
        "$<TARGET_FILE:${commandname2}>^${escaped_commandargs2}")
  else()
    set(command2)
  endif()
  if(commandname3)
    set(command3
        "$<TARGET_FILE:${commandname3}>^${escaped_commandargs3}")
  else()
    set(command3)
  endif()
  set(infile "${CMAKE_CURRENT_SOURCE_DIR}/${image}")
  set(outfile "${TEST_OUTPUT}/${commandname1}-${categoryname}-${base}.tiff")
  tiff_test_convert("${testname}" "${command1}" "${command2}" "${command3}"
                    "${infile}" "${outfile}" "${validate}")
endfunction()

function(add_convert_test commandname
      categoryname commandargs
      image validate)
    add_convert_test_multi("${commandname}" "" ""
                           "${categoryname}" "${commandargs}" "" ""
                           "${image}" "${validate}")
endfunction()

function(add_convert_tests_multi commandname1 commandname2 commandname3
      categoryname
      commandargs1 commandargs2 commandargs3
      images validate)
  foreach(file ${${images}})
    add_convert_test_multi("${commandname1}" "${commandname2}"
                           "${commandname3}" "${categoryname}"
                           "${commandargs1}" "${commandargs2}"
                           "${commandargs3}" "${file}" "${validate}")
  endforeach()
endfunction()

function(add_convert_tests commandname categoryname commandargs images validate)
  foreach(file ${${images}})
    add_convert_test("${commandname}" "${categoryname}"
                     "${commandargs}" "${file}" "${validate}")
  endforeach()
endfunction()

function(add_stdout_test commandname suffix commandargs image)
  string(REPLACE " " "^" escaped_commandargs "${commandargs}")
  get_filename_component(name "${image}" NAME)
  get_filename_component(base "${image}" NAME_WE)
  set(testname "${commandname}-${base}")
  set(command "$<TARGET_FILE:${commandname}>^${escaped_commandargs}")
  set(infile "${CMAKE_CURRENT_SOURCE_DIR}/${image}")
  set(outfile "${TEST_OUTPUT}/${commandname}-${name}")
  string(REGEX REPLACE "\\.tiff\$" "" name "${name}")
  tiff_test_stdout("${testname}" "${suffix}" "${command}" "${infile}" "${outfile}")
endfunction()

function(add_reader_test commandname commandargs image)
  string(REPLACE " " "^" escaped_commandargs "${commandargs}")
  get_filename_component(name "${image}" NAME)
  get_filename_component(base "${image}" NAME_WE)
  set(testname "${commandname}-${base}")
  set(command "$<TARGET_FILE:${commandname}>^${escaped_commandargs}")
  set(infile "${CMAKE_CURRENT_SOURCE_DIR}/${image}")
  tiff_test_reader("${testname}" "${command}" "${infile}")
endfunction()

# Plain executables with no arguments
foreach(target IN LISTS simple_tests)
  tiff_test_stdout_noargs("${target}" "${target}")
endforeach()

# The stdout wrapper puts the built libtiff on PATH (needed on Windows and
# Cygwin), but turns exit status 77 into a failure, so detect the skip from
# the test's message instead.
set_tests_properties(test_packbits_small_write_buffer PROPERTIES
  SKIP_REGULAR_EXPRESSION "PackBits compression support is not configured: skipped")
if(PIXARLOG_SUPPORT)
  set_tests_properties(test_pixarlog_stale_tags PROPERTIES
    SKIP_REGULAR_EXPRESSION "PixarLog compression support is not configured: skipped")
endif()
set_tests_properties(test_sgilog_small_write_buffer test_logluv_stale_tags
  logluv_fractional_rows test_sgilog_datafmt_change
  PROPERTIES
  SKIP_REGULAR_EXPRESSION "SGILog compression support is not configured: skipped")
if(LZW_SUPPORT)
  set_tests_properties(test_mixed_read_write PROPERTIES
    SKIP_REGULAR_EXPRESSION "LZW compression support is not configured, skipping")
endif()
if(TIFF_TEST_JBIG_INTERPOSE)
  set_tests_properties(test_jbig_decoded_size PROPERTIES
    SKIP_REGULAR_EXPRESSION "size gate not exercised: skipped")
endif()

if(tiff-tools)
  # PPM
  add_convert_test(ppm2tiff miniswhite "" "images/miniswhite-1c-1b.pbm" TRUE)
  add_convert_test(ppm2tiff minisblack "" "images/minisblack-1c-8b.pgm" TRUE)
  add_convert_test(ppm2tiff rgb        "" "images/rgb-3c-16b.ppm"       TRUE)
  add_convert_test(ppm2tiff rgb        "" "images/rgb-3c-8b.ppm"        TRUE)

  # tiffcp
  # Reading / writing TIFF images with different encoding schemes.
  add_convert_tests(tiffcp TIFFIMG    ""                         TIFFIMAGES TRUE)

  # Convert some images to another coding scheme.
  add_convert_test(tiffcp   g3         "-c g3"         "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test(tiffcp   g31d       "-c g3:1d"      "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test(tiffcp   g31dfill   "-c g3:1d:fill" "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test(tiffcp   g32d       "-c g3:2d"      "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test(tiffcp   g32dfill   "-c g3:2d:fill" "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test(tiffcp   g4         "-c g4"         "images/miniswhite-1c-1b.tiff" FALSE)
  add_convert_test_multi(tiffcp tiffcp "" logluv "-c none" "-c sgilog" ""
                         "images/logluv-3c-16b.tiff"    FALSE)
  add_convert_test_multi(tiffcp thumbnail "" thumbnail "-c g3:1d" "" ""
                         "images/miniswhite-1c-1b.tiff"    FALSE)
  add_convert_test(tiffcp   none       "-c none"       "images/quad-lzw-compat.tiff" FALSE)
  add_convert_test(tiffcp   noner1     "-c none -r 1"  "images/lzw-single-strip.tiff" FALSE)
  add_convert_test(tiffcp   float64_lzw_2_le "-c lzw:2"       "images/test_float64_predictor2_le_lzw.tif" FALSE)
  add_convert_test(tiffcp   float64_lzw_2_be "-c lzw:2"       "images/test_float64_predictor2_be_lzw.tif" FALSE)

  # Test for Group 3 fax 1d without EOL
  add_convert_test(tiffcp   testfax3_bug54_1dnoEOL "-c none"  "images/testfax3_bug54_1dnoEOL.tif" TRUE)
  

  if(WEBP_SUPPORT)
    add_convert_test(tiffcp   webp_lossless_rgba_alpha_fully_opaque "-c none"    "images/webp_lossless_rgba_alpha_fully_opaque.tif" FALSE)
  endif()
  
  add_convert_test(tiff2rgba 32BPP    "-B 255 -n"     "images/32bpp-None.tiff" TRUE)
  if(JPEG_SUPPORT)
    add_convert_test(tiffcp 32BPP-JPEG "-c jpeg"      "images/32bpp-None-jpeg.tiff" TRUE)
  endif()

  if(JBIG_SUPPORT)
    add_convert_test(tiffcp   jbig         "-c jbig"         "images/lzw-single-strip.tiff" TRUE)
  endif()
  
  # Old-JPEG tests
  #--- tiffcp does not support subsampled images, as the OldJPEG ones are ---
  #    ToDo: a test for OldJPEG is missing.
  #add_convert_tests(test_tiffcp OldJPEG    ""                         TIFFIMAGES_OJPEG TRUE)

  # tiffdump
  add_reader_test(tiffdump "" "images/miniswhite-1c-1b.tiff")

  # tiffinfo
  add_reader_test(tiffinfo "-c -D -d -j -s" "images/custom_dir_EXIF_GPS.tiff")
  add_reader_test(tiffinfo "-c -D -d -j -s" "images/minisblack-1c-16b.tiff")
  add_reader_test(tiffinfo " " "images/tiff_with_subifd_chain.tif")

  # tiffcp split/join
  foreach(image ${UNCOMPRESSEDIMAGES})
    list(APPEND ESCAPED_UNCOMPRESSED "${CMAKE_CURRENT_SOURCE_DIR}/${image}")
  endforeach()
  string(REPLACE ";" "^" ESCAPED_UNCOMPRESSED "${ESCAPED_UNCOMPRESSED}")
  add_test(NAME "tiffcp-split"
           COMMAND "${CMAKE_COMMAND}"
           "-DTESTFILES=${ESCAPED_UNCOMPRESSED}"
           "-DCONJOINED=${TEST_OUTPUT}/tiffcp-split-conjoined.tiff"
           "-DSPLITFILE=${TEST_OUTPUT}/tiffcp-split-split-"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffSplitTest.cmake")
  add_test(NAME "tiffcp-split-join"
           COMMAND "${CMAKE_COMMAND}"
           "-DTESTFILES=${ESCAPED_UNCOMPRESSED}"
           "-DCONJOINED=${TEST_OUTPUT}/tiffcp-split-join-conjoined.tiff"
           "-DSPLITFILE=${TEST_OUTPUT}/tiffcp-split-join-split-"
           "-DRECONJOINED=${TEST_OUTPUT}/tiffcp-split-join-reconjoined.tiff"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffSplitTest.cmake")

  # PDF
  add_stdout_test(tiff2pdf "" "" "images/miniswhite-1c-1b.tiff" TRUE)
  if(JPEG_SUPPORT)
    # Test JPEG passthrough of single- and multi-strip images.
    add_test(NAME "tiff2pdf-jpeg-passthrough"
             COMMAND "${CMAKE_COMMAND}"
             "-DTIFFCP=$<TARGET_FILE:tiffcp>"
             "-DTIFF2PDF=$<TARGET_FILE:tiff2pdf>"
             "-DCHECKER=$<TARGET_FILE:test_tiff2pdf_jpeg>"
             "-DINFILE_RGB=${CMAKE_CURRENT_SOURCE_DIR}/images/rgb-3c-8b.tiff"
             "-DINFILE_GRAY=${CMAKE_CURRENT_SOURCE_DIR}/images/minisblack-1c-8b.tiff"
             "-DTEST_OUTPUT=${TEST_OUTPUT}"
             ${tiff_test_extra_args}
             -P "${CMAKE_CURRENT_SOURCE_DIR}/Tiff2PdfJpegPassthroughTest.cmake")
  endif()

  # PS
  add_stdout_test(tiff2ps "ps-1" "-a -p -1" "images/miniswhite-1c-1b.tiff" TRUE)
  add_stdout_test(tiff2ps "ps-2" "-a -p -2" "images/miniswhite-1c-1b.tiff" TRUE)
  add_stdout_test(tiff2ps "ps-3" "-a -p -3" "images/miniswhite-1c-1b.tiff" TRUE)
  add_stdout_test(tiff2ps "eps-1" "-e -1" "images/miniswhite-1c-1b.tiff" TRUE)

  # BW
  add_convert_tests(tiff2bw default      ""                         RGBIMAGES TRUE)

  # RGBA
  add_convert_tests(tiff2rgba default    ""                         TIFFIMAGES TRUE)
  # RGBA (old-jpeg)
  add_convert_tests(tiff2rgba default    ""                         TIFFIMAGES_OJPEG TRUE)
  # Test rotations
  add_convert_tests(tiffcrop  R90        "-R90"                     TIFFIMAGES TRUE)
  # Test flip (mirror)
  add_convert_tests(tiffcrop  doubleflip "-F both"                  TIFFIMAGES TRUE)
  # Test extracting a section 60 pixels wide and 60 pixels high
  add_convert_tests(tiffcrop  extract    "-U px -E top -X 60 -Y 60" TIFFIMAGES TRUE)
  # Test extracting the first and fourth quarters from the left side.
  add_convert_tests(tiffcrop  extractz14 "-E left -Z1:4,2:4"        TIFFIMAGES TRUE)
  # Test a tiled bilevel input, which tiffcrop assembles bit by bit.
  add_test(NAME "tiffcrop-tiled-bilevel"
           COMMAND "${CMAKE_COMMAND}"
           "-DTIFFCROP=$<TARGET_FILE:tiffcrop>"
           "-DTIFFCMP=$<TARGET_FILE:tiffcmp>"
           "-DINFILE=${CMAKE_CURRENT_SOURCE_DIR}/images/miniswhite-1c-1b.tiff"
           "-DTILED=${TEST_OUTPUT}/tiffcrop-tiled-bilevel-in.tiff"
           "-DOUTFILE=${TEST_OUTPUT}/tiffcrop-tiled-bilevel-out.tiff"
           ${tiff_test_extra_args}
           -P "${CMAKE_CURRENT_SOURCE_DIR}/TiffcropTiledBilevelTest.cmake")
endif()

if(TIFF_BUILD_UNITTESTS)
  add_subdirectory(unit)
endif()
