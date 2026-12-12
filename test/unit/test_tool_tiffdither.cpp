/*
 * Black-box tests of the tiffdither command-line tool
 * (tools/tiffdither.c), run as a child process through tool_runner.h.
 *
 * tiffdither converts an 8-bit greyscale image to bilevel with
 * Floyd-Steinberg error diffusion: a sample is set when its value plus the
 * diffused error exceeds the threshold (-t, clamped to 0..255).  The
 * tests use uniform inputs, whose result does not depend on the details of
 * the error diffusion, and one mid-grey input whose density must be close
 * to one half.
 *
 * Files are named "tool_tiffdither_<test>_*" in the working directory and
 * removed before and after each test.
 */

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::failsWith;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: tiffdither [options] input.tif output.tif";

constexpr uint32_t kWidth = 16;
constexpr uint32_t kLength = 4;

/* Write a kWidth x kLength 8-bit greyscale image with every sample
 * equal to @p value. */
void writeUniformGrey(const std::string &path, uint8_t value)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr) << path;
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kLength), 1);
    std::vector<uint8_t> data(static_cast<size_t>(kWidth) * kLength, value);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, data.data(),
                                    static_cast<tmsize_t>(data.size())),
              static_cast<tmsize_t>(data.size()));
    TIFFClose(tif);
}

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

/* The number of set samples in the bilevel image at @p path, or -1 when
 * it cannot be read. */
long countSetSamples(const std::string &path)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return -1;
    }
    uint32_t width = 0;
    uint32_t length = 0;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length);
    std::vector<uint8_t> line(static_cast<size_t>(TIFFScanlineSize(tif)));
    long count = 0;
    for (uint32_t row = 0; row < length; row++)
    {
        if (TIFFReadScanline(tif, line.data(), row, 0) < 0)
        {
            TIFFClose(tif);
            return -1;
        }
        for (uint32_t x = 0; x < width; x++)
        {
            if (line[x / 8] & (0x80 >> (x % 8)))
            {
                count++;
            }
        }
    }
    TIFFClose(tif);
    return count;
}

/* Run tiffdither and require success. */
void runDitherOk(const std::vector<std::string> &args)
{
    const ToolResult result = runTool("tiffdither", args);
    ASSERT_EQ(result.exitCode, 0) << "tiffdither failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
}

} // namespace

/* ---------------------------- tiffdither CLI ---------------------------- */

TEST(TiffditherCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffdither", {}), 1, Stream::Err, kUsage));
}

TEST(TiffditherCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffdither", {"-h"}), 0, Stream::Out, kUsage));
}

TEST(TiffditherCli, UnknownOptionShowsUsageAndFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_unknown_out.tif");
    EXPECT_TRUE(showsUsage(
        runTool("tiffdither", {"-Q", imagePath("minisblack-1c-8b.tiff"), out}),
        1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffditherCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffdither", {"-t"}), 1, Stream::Err, kUsage));
}

TEST(TiffditherCli, InvalidCompressionShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffdither", {"-c", "bogus", "in.tif", "out.tif"}),
                   1, Stream::Err, kUsage));
}

TEST(TiffditherCli, InvalidFillOrderShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffdither", {"-f", "bogus", "in.tif", "out.tif"}),
                   1, Stream::Err, kUsage));
}

TEST(TiffditherCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffdither", {"in.tif"}), 1, Stream::Err, kUsage));
}

TEST(TiffditherCli, ExtraOperandShowsUsage)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_extra_out.tif");
    const std::string extra = scratch.add("tool_tiffdither_extra_unused.tif");
    EXPECT_TRUE(showsUsage(
        runTool("tiffdither", {imagePath("minisblack-1c-8b.tiff"), out, extra}),
        1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
    EXPECT_FALSE(tifftest::fileExists(extra));
}

TEST(TiffditherCli, MissingInputFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("tiffdither", {"tool_tiffdither_no_such.tif", out}),
                  1, "tool_tiffdither_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffditherCli, NonTiffInputFails)
{
    ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiffdither_junk.tif");
    const std::string out = scratch.add("tool_tiffdither_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(failsWith(runTool("tiffdither", {junk, out}), 1, "Not a TIFF"));
}

TEST(TiffditherCli, UnwritableOutputFails)
{
    EXPECT_TRUE(failsWith(
        runTool("tiffdither", {imagePath("minisblack-1c-8b.tiff"),
                               "tool_tiffdither_no_such_dir/out.tif"}),
        1, "tool_tiffdither_no_such_dir/out.tif"));
}

TEST(TiffditherCli, RejectsColourInput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_rgb_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("tiffdither", {imagePath("rgb-3c-8b.tiff"), out}), 1,
                  "Not a b&w image."));
}

TEST(TiffditherCli, RejectsNon8BitInput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_16bit_out.tif");
    EXPECT_TRUE(failsWith(
        runTool("tiffdither", {imagePath("minisblack-1c-16b.tiff"), out}), 1,
        "Sorry, only handle 8-bit samples."));
}

/* --------------------------- tiffdither convert --------------------------- */

TEST(TiffditherConvert, GreyBecomesBilevel)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_bilevel_out.tif");
    runDitherOk({imagePath("minisblack-1c-8b.tiff"), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 1);
    TIFF *in = TIFFOpen(imagePath("minisblack-1c-8b.tiff").c_str(), "r");
    TIFF *dithered = TIFFOpen(out.c_str(), "r");
    ASSERT_NE(in, nullptr);
    ASSERT_NE(dithered, nullptr);
    uint32_t inWidth = 0, inLength = 0, outWidth = 0, outLength = 0;
    TIFFGetField(in, TIFFTAG_IMAGEWIDTH, &inWidth);
    TIFFGetField(in, TIFFTAG_IMAGELENGTH, &inLength);
    TIFFGetField(dithered, TIFFTAG_IMAGEWIDTH, &outWidth);
    TIFFGetField(dithered, TIFFTAG_IMAGELENGTH, &outLength);
    EXPECT_EQ(outWidth, inWidth);
    EXPECT_EQ(outLength, inLength);
    TIFFClose(in);
    TIFFClose(dithered);
    EXPECT_TRUE(tifftest::structurallySound(out));
}

TEST(TiffditherConvert, WhiteInputSetsEverySample)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_white_in.tif");
    const std::string out = scratch.add("tool_tiffdither_white_out.tif");
    writeUniformGrey(in, 255);
    runDitherOk({in, out});
    EXPECT_EQ(countSetSamples(out), static_cast<long>(kWidth * kLength));
}

TEST(TiffditherConvert, BlackInputSetsNoSample)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_black_in.tif");
    const std::string out = scratch.add("tool_tiffdither_black_out.tif");
    writeUniformGrey(in, 0);
    runDitherOk({"-t", "0", in, out});
    EXPECT_EQ(countSetSamples(out), 0);
}

TEST(TiffditherConvert, MaximumThresholdSetsNoSample)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_t255_in.tif");
    const std::string out = scratch.add("tool_tiffdither_t255_out.tif");
    writeUniformGrey(in, 255);
    runDitherOk({"-t", "255", in, out});
    EXPECT_EQ(countSetSamples(out), 0);
}

TEST(TiffditherConvert, NegativeThresholdIsClampedToZero)
{
    /* A sample is set when it exceeds the threshold.  Black samples (0)
     * would all exceed an unclamped -5; clamped to 0 none does. */
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_tneg_in.tif");
    const std::string out = scratch.add("tool_tiffdither_tneg_out.tif");
    writeUniformGrey(in, 0);
    runDitherOk({"-t", "-5", in, out});
    EXPECT_EQ(countSetSamples(out), 0);
}

TEST(TiffditherConvert, MidGreyIsAboutHalfSet)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_grey_in.tif");
    const std::string out = scratch.add("tool_tiffdither_grey_out.tif");
    writeUniformGrey(in, 128);
    runDitherOk({in, out});
    const long set = countSetSamples(out);
    const long total = static_cast<long>(kWidth) * kLength;
    EXPECT_GE(set, total * 2 / 5) << set << " of " << total;
    EXPECT_LE(set, total * 3 / 5) << set << " of " << total;
}

TEST(TiffditherConvert, FillOrderOption)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiffdither_fill_in.tif");
    const std::string out = scratch.add("tool_tiffdither_fill_out.tif");
    writeUniformGrey(in, 255);
    runDitherOk({"-f", "lsb2msb", in, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_FILLORDER), FILLORDER_LSB2MSB);
    EXPECT_EQ(countSetSamples(out), static_cast<long>(kWidth * kLength));
}

TEST(TiffditherConvert, CompressionOption)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))
    {
        GTEST_SKIP() << "CCITT Group 4 support is not configured";
    }
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffdither_g4_out.tif");
    runDitherOk({"-c", "g4", imagePath("minisblack-1c-8b.tiff"), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_CCITTFAX4);
    EXPECT_TRUE(tifftest::structurallySound(out));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(TiffditherCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-r", "abc"}, {"-t", "128x"}, {"-c", "lzw:x"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiffdither", argv), 1,
                                         tifftest::Stream::Err, kUsage))
            << args[0] << " " << args[1];
    }
}
