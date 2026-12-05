/*
 * The image corpus the tool suites parameterise over: every TIFF file in
 * test/images that the old shell-script and CMake conversion matrices
 * iterated, each with the codec its compression scheme needs at runtime
 * (0 when every build can read it).  Tests skip a cell when the codec is
 * not configured (SKIP_WITHOUT_CODEC).
 */

#ifndef TIFF_TOOL_TEST_IMAGES_H
#define TIFF_TOOL_TEST_IMAGES_H

#include <cstdint>

#include "tiff.h"

namespace tifftest
{

struct ToolImage
{
    const char *name;       /* file name under test/images */
    uint16_t requiredCodec; /* COMPRESSION_* to skip without; 0 = none */
};

/* The CMake TIFFIMAGES list, including the JPEG-gated quad-tile image. */
inline constexpr ToolImage kToolImages[17] = {
    {"custom_dir_EXIF_GPS.tiff", 0},
    {"logluv-3c-16b.tiff", COMPRESSION_SGILOG},
    {"minisblack-1c-16b.tiff", 0},
    {"minisblack-1c-8b.tiff", 0},
    {"minisblack-2c-8b-alpha.tiff", 0},
    {"miniswhite-1c-1b.tiff", 0},
    {"palette-1c-1b.tiff", 0},
    {"palette-1c-4b.tiff", 0},
    {"palette-1c-8b.tiff", 0},
    {"rgb-3c-16b.tiff", 0},
    {"rgb-3c-8b.tiff", 0},
    {"quad-lzw-compat.tiff", COMPRESSION_LZW},
    {"lzw-single-strip.tiff", COMPRESSION_LZW},
    {"testfax4.tiff", COMPRESSION_CCITTFAX4},
    {"testfax3_bug_513.tiff", COMPRESSION_CCITTFAX3},
    {"32bpp-None.tiff", 0},
    {"quad-tile.jpg.tiff", COMPRESSION_JPEG},
};

/* The old-JPEG images (CMake TIFFIMAGES_OJPEG). */
inline constexpr ToolImage kOjpegImages[3] = {
    {"ojpeg_zackthecat_subsamp22_single_strip.tiff", COMPRESSION_OJPEG},
    {"ojpeg_chewey_subsamp21_multi_strip.tiff", COMPRESSION_OJPEG},
    {"ojpeg_single_strip_no_rowsperstrip.tiff", COMPRESSION_OJPEG},
};

} /* namespace tifftest */

#endif /* TIFF_TOOL_TEST_IMAGES_H */
