/*
 * Whole-image decoding and comparison helpers for the unit tests.
 *
 * These helpers decode TIFF files from disk (the distributed images under
 * test/images, or files a test has just written) into RGBA rasters and
 * compare them, and provide a structural soundness check that walks every
 * directory and reads every strip or tile.
 *
 * Output files created by tests are named "<suite>_<test>_..." in the
 * current working directory (the build directory under CTest and
 * Automake) and are removed on success, so concurrently running suites
 * never collide.
 */

#ifndef TIFF_IMAGE_COMPARE_H
#define TIFF_IMAGE_COMPARE_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace tifftest
{

/**
 * An image decoded to RGBA.
 *
 * The raster is row-major from the top-left corner
 * (ORIENTATION_TOPLEFT); each pixel is a packed RGBA value as produced
 * by TIFFReadRGBAImageOriented() and taken apart with TIFFGetR() and
 * friends.
 */
struct DecodedImage
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint32_t> pixels;
};

/**
 * Decode one directory of the TIFF file at @p path to RGBA.
 *
 * @param path      the file to read
 * @param dirIndex  the directory (page) to decode
 * @param error     filled with the failure reason when decoding fails;
 *                  may be null
 * @return the decoded image, or an empty optional on failure
 */
std::optional<DecodedImage> decodeRGBA(const std::string &path,
                                       uint16_t dirIndex = 0,
                                       std::string *error = nullptr);

/**
 * Check that the file at @p path opens and that every strip or tile of
 * every directory decodes.  Strictly stronger than `tiffinfo -D`, which
 * the shell-script tests used as their validation step.
 */
testing::AssertionResult structurallySound(const std::string &path);

/** Compare two decoded images for exact equality of geometry and pixels.
 * The failure message names the first differing pixel as "(x, y)". */
testing::AssertionResult imagesIdentical(const DecodedImage &a,
                                         const DecodedImage &b);

/**
 * Compare two decoded images, allowing each channel of each pixel to
 * differ by at most @p tolerance.  The failure message names the worst
 * pixel and its difference.  Use this instead of imagesIdentical()
 * wherever a lossy codec (JPEG especially) is involved, whose exact
 * output varies between codec library versions.
 */
testing::AssertionResult imagesClose(const DecodedImage &a,
                                     const DecodedImage &b, int tolerance);

/** The path of a distributed test image under test/images. */
std::string imagePath(const char *name);

/** The path of a distributed reference file under test/refs. */
std::string refPath(const char *name);

/** The number of directories in the file at @p path, or 0 when it cannot
 * be opened. */
unsigned directoryCount(const std::string &path);

} // namespace tifftest

#endif /* TIFF_IMAGE_COMPARE_H */
