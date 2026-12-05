/*
 * Black-box tests of the tiff2rgba command-line tool (tools/tiff2rgba.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the tiff2rgba shell scripts and their CMake twins,
 * and extend them: where the scripts checked only the exit status plus a
 * `tiffinfo -D` walk, these tests verify the converted file's structure,
 * its tags, and that its pixels are exactly the RGBA rendering of the
 * source (both sides go through the same TIFFReadRGBAImage engine, and
 * the tool's default PackBits output is lossless).
 *
 * Replaced scripts (Autotools) and CMake test definitions:
 *  - tiff2rgba-<image>.sh / add_convert_tests(tiff2rgba ... TIFFIMAGES
 *    and TIFFIMAGES_OJPEG)                     -> Tiff2RgbaConvert
 *  - tiff2rgba-32bpp-None-jpeg.sh / add_convert_test(tiff2rgba 32BPP
 *    "-B 255 -n" images/32bpp-None.tiff)       ->
 *    Tiff2RgbaOptions.BackgroundCompositesUnassociatedAlpha
 *
 * Output files follow the "<suite>_<test>_..." naming convention from
 * tiff_image_compare.h and are removed when each test ends.
 */

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_runner.h"
#include "tool_test_images.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::imagesIdentical;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolImage;
using tifftest::ToolResult;

namespace
{

/* GTEST_SKIP() only returns from the function it appears in, so the
 * guard must be a macro used directly in the test body. */
#define SKIP_WITHOUT_CODEC(compression, name)                                  \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(compression))                               \
            GTEST_SKIP() << name << " support is not configured";              \
    } while (0)

/* Read a single uint16 tag; 0 when absent. */
uint16_t readTag16(const std::string &path, uint32_t tag)
{
    uint16_t value = 0;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        (void)TIFFGetFieldDefaulted(tif, tag, &value);
        TIFFClose(tif);
    }
    return value;
}

/* Run tiff2rgba and require success; failures show the captured stderr. */
void runTiff2RgbaOk(const std::vector<std::string> &args)
{
    ToolResult result = runTool("tiff2rgba", args);
    ASSERT_EQ(result.exitCode, 0) << "tiff2rgba failed; stderr:\n"
                                  << result.errors << "\nstdout:\n"
                                  << result.output;
}

/* ------------------------- conversion matrix ------------------------- */

class Tiff2RgbaConvert : public testing::TestWithParam<ToolImage>
{
};

TEST_P(Tiff2RgbaConvert, OutputIsTheRgbaRenderingOfTheSource)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    const std::string source = imagePath(param.name);
    const std::string out = std::string("tool_tiff2rgba_") + param.name;

    runTiff2RgbaOk({source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 8);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 4);
    /* The tool's default output compression (tools/tiff2rgba.c). */
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_PACKBITS);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    std::remove(out.c_str());
}

std::string convertName(const testing::TestParamInfo<ToolImage> &info)
{
    std::string name = info.param.name;
    for (char &c : name)
    {
        if (c == '.' || c == '-')
        {
            c = '_';
        }
    }
    return name;
}

std::vector<ToolImage> allImages()
{
    std::vector<ToolImage> images(std::begin(tifftest::kToolImages),
                                  std::end(tifftest::kToolImages));
    images.insert(images.end(), std::begin(tifftest::kOjpegImages),
                  std::end(tifftest::kOjpegImages));
    return images;
}

INSTANTIATE_TEST_SUITE_P(Images, Tiff2RgbaConvert,
                         testing::ValuesIn(allImages()), convertName);

/* ----------------------------- options ------------------------------- */

TEST(Tiff2RgbaOptions, NoAlphaDropsTheAlphaChannel)
{
    const std::string source = imagePath("rgb-3c-8b.tiff");
    const std::string out = "tool_tiff2rgba_noalpha.tiff";

    runTiff2RgbaOk({"-n", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 3);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    std::remove(out.c_str());
}

TEST(Tiff2RgbaOptions, BackgroundCompositesUnassociatedAlpha)
{
    /* The old tiff2rgba-32bpp-None-jpeg.sh: "-B 255 -n" on an RGBA
     * source with transparent regions.  With -n the tool composites
     * each pixel against the -B background before dropping alpha:
     * out = (c*a + background*(255-a)) / 255, truncating
     * (tools/tiff2rgba.c, the no_alpha loop). */
    const std::string source = imagePath("32bpp-None.tiff");
    const std::string out = "tool_tiff2rgba_background.tiff";

    runTiff2RgbaOk({"-B", "255", "-n", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 3);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;

    DecodedImage expected = *sourceImage;
    for (uint32_t &pixel : expected.pixels)
    {
        const uint32_t a = TIFFGetA(pixel);
        const uint32_t bg = 255 * (255 - a);
        const uint32_t r = (TIFFGetR(pixel) * a + bg) / 255;
        const uint32_t g = (TIFFGetG(pixel) * a + bg) / 255;
        const uint32_t b = (TIFFGetB(pixel) * a + bg) / 255;
        pixel = r | (g << 8) | (b << 16) | (0xFFu << 24);
    }

    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(expected, *outImage));

    std::remove(out.c_str());
}

TEST(Tiff2RgbaOptions, MissingFileReportsButExitsZero)
{
    /* Characterisation: tiff2rgba prints the TIFFOpen diagnostic but
     * still exits 0 when an input file cannot be opened (tools/
     * tiff2rgba.c main loop ignores the failed open's return).  Pinned
     * as-is; on the findings list to report upstream. */
    const std::string out = "tool_tiff2rgba_missing_out.tiff";
    ToolResult result =
        runTool("tiff2rgba", {"tiff2rgba-does-not-exist.tiff", out});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.errors.find("tiff2rgba-does-not-exist.tiff"),
              std::string::npos)
        << result.errors;
    /* The tool opens the output before reading the input, so the failed
     * run leaves an empty output file behind. */
    std::remove(out.c_str());
}

} /* namespace */
