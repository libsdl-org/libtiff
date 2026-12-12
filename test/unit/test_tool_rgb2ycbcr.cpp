/*
 * Black-box tests of the rgb2ycbcr command-line tool (tools/rgb2ycbcr.c),
 * run as a child process through tool_runner.h.
 *
 * rgb2ycbcr has no help option: -h sets the horizontal subsampling, so a
 * bare -h is an option missing its value.  An input that cannot be opened
 * is skipped without failing the run, leaving an output file with no
 * directories; the test pins that.
 *
 * Files are named "tool_rgb2ycbcr_<test>_*" in the working directory and
 * removed before and after each test.
 */

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::failsWith;
using tifftest::imagePath;
using tifftest::imagesClose;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: rgb2ycbcr [options] input output";
const char *const kRgb = "rgb-3c-8b.tiff";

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

using Subsampling = std::pair<uint16_t, uint16_t>;

/* The YCbCrSubsampling pair of @p path. */
Subsampling subsampling(const std::string &path)
{
    uint16_t horizontal = 0;
    uint16_t vertical = 0;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        (void)TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &horizontal,
                                    &vertical);
        TIFFClose(tif);
    }
    return {horizontal, vertical};
}

/* The ReferenceBlackWhite values of @p path (empty when absent). */
std::vector<float> referenceBlackWhite(const std::string &path)
{
    std::vector<float> values;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        float *ref = nullptr;
        if (TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &ref) &&
            ref != nullptr)
        {
            values.assign(ref, ref + 6);
        }
        TIFFClose(tif);
    }
    return values;
}

void runRgb2YCbCrOk(const std::vector<std::string> &args)
{
    const ToolResult result = runTool("rgb2ycbcr", args);
    ASSERT_EQ(result.exitCode, 0) << "rgb2ycbcr failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
}

} // namespace

/* ----------------------------- rgb2ycbcr CLI ----------------------------- */

TEST(Rgb2YCbCrCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("rgb2ycbcr", {}), 1, Stream::Err, kUsage));
}

TEST(Rgb2YCbCrCli, HIsSubsamplingNotHelp)
{
    /* -h takes a value, so on its own it is a missing option value. */
    const ToolResult result = runTool("rgb2ycbcr", {"-h"});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_TRUE(tifftest::getoptMentions(result.errors, 'h')) << result.errors;
}

TEST(Rgb2YCbCrCli, UnknownOptionShowsUsageAndFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_unknown_out.tif");
    EXPECT_TRUE(showsUsage(runTool("rgb2ycbcr", {"-Q", imagePath(kRgb), out}),
                           1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Rgb2YCbCrCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("rgb2ycbcr", {"-c"}), 1, Stream::Err, kUsage));
}

TEST(Rgb2YCbCrCli, InvalidCompressionShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("rgb2ycbcr", {"-c", "bogus", "in.tif", "out.tif"}),
                   1, Stream::Err, kUsage));
}

TEST(Rgb2YCbCrCli, InvalidSubsamplingShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("rgb2ycbcr", {"-h", "3", "in.tif", "out.tif"}), 1,
                   Stream::Err, kUsage));
    EXPECT_TRUE(
        showsUsage(runTool("rgb2ycbcr", {"-v", "3", "in.tif", "out.tif"}), 1,
                   Stream::Err, kUsage));
}

TEST(Rgb2YCbCrCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("rgb2ycbcr", {"in.tif"}), 1, Stream::Err, kUsage));
}

TEST(Rgb2YCbCrCli, MissingInputFailsWithoutOutput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("rgb2ycbcr", {"tool_rgb2ycbcr_no_such.tif", out}), 1,
                  "tool_rgb2ycbcr_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Rgb2YCbCrCli, MissingInputKeepsAFifoOutput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_fifo_out");
    if (!tifftest::makeFifo(out))
    {
        GTEST_SKIP() << "cannot create a FIFO";
    }
    EXPECT_TRUE(
        failsWith(runTool("rgb2ycbcr", {"tool_rgb2ycbcr_no_such.tif", out}), 1,
                  "tool_rgb2ycbcr_no_such.tif"));
    EXPECT_TRUE(tifftest::isFifo(out));
}

TEST(Rgb2YCbCrCli, MissingSecondInputFailsWithoutOutput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_missing2_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("rgb2ycbcr",
                          {imagePath(kRgb), "tool_rgb2ycbcr_no_such.tif", out}),
                  1, "tool_rgb2ycbcr_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Rgb2YCbCrCli, UnwritableOutputFails)
{
    EXPECT_TRUE(
        failsWith(runTool("rgb2ycbcr", {imagePath(kRgb),
                                        "tool_rgb2ycbcr_no_such_dir/out.tif"}),
                  1, "tool_rgb2ycbcr_no_such_dir/out.tif"));
}

/* --------------------------- rgb2ycbcr convert --------------------------- */

TEST(Rgb2YCbCrConvert, RgbBecomesYCbCr)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_default_out.tif");
    runRgb2YCbCrOk({imagePath(kRgb), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_YCBCR);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 3);
    EXPECT_EQ(subsampling(out), Subsampling(2, 2));
    EXPECT_TRUE(tifftest::structurallySound(out));
}

TEST(Rgb2YCbCrConvert, SubsamplingOptions)
{
    ScratchFiles scratch;
    const std::string none = scratch.add("tool_rgb2ycbcr_h1v1_out.tif");
    const std::string wide = scratch.add("tool_rgb2ycbcr_h4v2_out.tif");
    runRgb2YCbCrOk({"-h", "1", "-v", "1", imagePath(kRgb), none});
    runRgb2YCbCrOk({"-h", "4", "-v", "2", imagePath(kRgb), wide});
    EXPECT_EQ(subsampling(none), Subsampling(1, 1));
    EXPECT_EQ(subsampling(wide), Subsampling(4, 2));
    EXPECT_TRUE(tifftest::structurallySound(none));
    EXPECT_TRUE(tifftest::structurallySound(wide));
}

TEST(Rgb2YCbCrConvert, HeadroomOption)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_z_out.tif");
    runRgb2YCbCrOk({"-z", imagePath(kRgb), out});
    const std::vector<float> expected = {16, 235, 128, 240, 128, 240};
    EXPECT_EQ(referenceBlackWhite(out), expected);
}

TEST(Rgb2YCbCrConvert, CompressionOption)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW support is not configured";
    }
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_lzw_out.tif");
    runRgb2YCbCrOk({"-c", "lzw", imagePath(kRgb), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_LZW);
    EXPECT_TRUE(tifftest::structurallySound(out));
}

TEST(Rgb2YCbCrConvert, WithoutSubsamplingDecodesCloseToSource)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_close_out.tif");
    runRgb2YCbCrOk({"-h", "1", "-v", "1", imagePath(kRgb), out});
    std::string error;
    const std::optional<DecodedImage> source =
        decodeRGBA(imagePath(kRgb), 0, &error);
    ASSERT_TRUE(source.has_value()) << error;
    const std::optional<DecodedImage> converted = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(converted.has_value()) << error;
    /* Rounding through 8-bit YCbCr and back costs a few levels. */
    EXPECT_TRUE(imagesClose(*source, *converted, 3));
}

TEST(Rgb2YCbCrConvert, MultipleInputsAppendDirectories)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_rgb2ycbcr_multi_out.tif");
    runRgb2YCbCrOk({imagePath(kRgb), imagePath("minisblack-1c-8b.tiff"), out});
    EXPECT_EQ(directoryCount(out), 2u);
    EXPECT_TRUE(tifftest::structurallySound(out));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Rgb2YCbCrCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-h", "2x"}, {"-v", "65538"}, {"-r", "abc"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("rgb2ycbcr", argv), 1,
                                         tifftest::Stream::Err, kUsage))
            << args[0] << " " << args[1];
    }
}
