/*
 * Black-box tests of the tiffcrop command-line tool (tools/tiffcrop.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the tiffcrop shell scripts and their CMake twins,
 * and extend them: where the scripts checked only the exit status plus a
 * `tiffinfo -D` walk, these tests compute the expected output pixels
 * from the source image (rotation, flip, crop region) and compare every
 * pixel, alongside structural and tag checks.
 *
 * Replaced scripts (Autotools) and CMake test definitions:
 *  - tiffcrop-R90-<image>.sh / add_convert_tests(tiffcrop R90 "-R90")
 *                                            -> TiffcropR90
 *  - tiffcrop-doubleflip-<image>.sh / add_convert_tests(tiffcrop
 *    doubleflip "-F both")                   -> TiffcropDoubleflip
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
using tifftest::imagesClose;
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

/* Run tiffcrop and require success; failures show the captured stderr. */
void runTiffcropOk(const std::vector<std::string> &args)
{
    ToolResult result = runTool("tiffcrop", args);
    ASSERT_EQ(result.exitCode, 0) << "tiffcrop failed; stderr:\n"
                                  << result.errors << "\nstdout:\n"
                                  << result.output;
}

/* Rotate 90 degrees clockwise: dst(x, y) = src(y, H-1-x). */
DecodedImage rotate90(const DecodedImage &src)
{
    DecodedImage dst;
    dst.width = src.height;
    dst.height = src.width;
    dst.pixels.resize(src.pixels.size());
    for (uint32_t y = 0; y < dst.height; y++)
        for (uint32_t x = 0; x < dst.width; x++)
            dst.pixels[static_cast<size_t>(y) * dst.width + x] =
                src.pixels[static_cast<size_t>(src.height - 1 - x) * src.width +
                           y];
    return dst;
}

/* Flip both ways (180-degree rotation): dst(x, y) = src(W-1-x, H-1-y). */
DecodedImage flipBoth(const DecodedImage &src)
{
    DecodedImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.assign(src.pixels.rbegin(), src.pixels.rend());
    return dst;
}

/* The JPEG matrix cell re-encodes through libjpeg, which is lossy; the
 * worst channel difference observed with libjpeg-turbo was 41 for one
 * pass (see the tiffcp suite); a rotation pass stays in the same range,
 * pinned with the same headroom. */
constexpr int kJpegTolerance = 56;

/* Run "tiffcrop <args...> <src> <out>" and compare against the expected
 * rendering; expected.width/height also pin the output's dimension tags. */
void runTransformCase(const ToolImage &param,
                      const std::vector<std::string> &args, const char *outTag,
                      const DecodedImage &expected)
{
    const std::string source = imagePath(param.name);
    const std::string out =
        std::string("tool_tiffcrop_") + outTag + "_" + param.name;

    std::vector<std::string> argv = args;
    argv.push_back(source);
    argv.push_back(out);
    runTiffcropOk(argv);

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    /* tiffcrop re-encodes with the source's compression scheme. */
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION),
              readTag16(source, TIFFTAG_COMPRESSION));

    std::string error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_EQ(outImage->width, expected.width);
    EXPECT_EQ(outImage->height, expected.height);
    if (param.requiredCodec == COMPRESSION_JPEG)
        EXPECT_TRUE(imagesClose(expected, *outImage, kJpegTolerance));
    else
        EXPECT_TRUE(imagesIdentical(expected, *outImage));

    std::remove(out.c_str());
}

std::string transformName(const testing::TestParamInfo<ToolImage> &info)
{
    std::string name = info.param.name;
    for (char &c : name)
        if (c == '.' || c == '-')
            c = '_';
    return name;
}

/* --------------------------- rotation (R90) --------------------------- */

class TiffcropR90 : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropR90, RotatesNinetyDegrees)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-R90"}, "r90", rotate90(*sourceImage));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropR90,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

/* ------------------------- flip both (-F both) ------------------------ */

class TiffcropDoubleflip : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropDoubleflip, FlipsHorizontallyAndVertically)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-F", "both"}, "doubleflip",
                     flipBoth(*sourceImage));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropDoubleflip,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

} /* namespace */
