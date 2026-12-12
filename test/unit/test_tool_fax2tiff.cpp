/*
 * Black-box test of the fax2tiff command-line tool (tools/fax2tiff.c),
 * run as a child process through tool_runner.h.
 *
 * Replaces fax2tiff.sh (Autotools-only; this suite also gives the CMake
 * harness its first fax2tiff coverage).  The script ran the conversion
 * and a tiffinfo walk; this test additionally pins the decoded page's
 * geometry and ink coverage, so a decoder regression that shifts or
 * drops rows fails loudly.
 */

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#include <gtest/gtest.h>
#include <vector>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolResult;

namespace
{

/* GTEST_SKIP() only returns from the function it appears in, so the
 * guard must be a macro used directly in the test body. */
#define SKIP_WITHOUT_CODEC(compression, name)                                  \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(compression))                               \
            GTEST_SKIP() << (name) << " support is not configured";            \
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

TEST(Fax2Tiff, G3RawDecodesToTheExpectedPage)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");

    const std::string source = imagePath("miniswhite-1c-1b.g3");
    const std::string out = "tool_fax2tiff_g3.tiff";

    /* The script's exact invocation: -M marks the raw input as
     * MSB-first bit order. */
    ToolResult result = runTool("fax2tiff", {"-M", "-o", out, source});
    ASSERT_EQ(result.exitCode, 0) << "fax2tiff failed; stderr:\n"
                                  << result.errors;

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_MINISWHITE);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_CCITTFAX3);

    std::string error;
    std::optional<DecodedImage> page = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(page.has_value()) << out << ": " << error;
    /* The raw G3 file is a full fax page, not the small
     * miniswhite-1c-1b.tiff raster its name suggests. */
    EXPECT_EQ(page->width, 1728u);
    EXPECT_EQ(page->height, 1734u);

    /* Ink coverage of the decoded page: a deterministic content pin
     * (every black pixel decodes to 0xff000000).  The page carries one
     * full-width black row; 1728 is the observed decode of the
     * distributed file. */
    size_t black = 0;
    for (uint32_t pixel : page->pixels)
    {
        if ((pixel & 0x00FFFFFFu) == 0)
        {
            black++;
        }
    }
    EXPECT_EQ(black, 1728u);

    (void)std::remove(out.c_str());
}

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to fax2tiff. */

namespace
{
const char *const kCliUsage = "usage: fax2tiff [options] input.raw...";
} // namespace

TEST(Fax2TiffCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("fax2tiff", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Fax2TiffCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("fax2tiff", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(Fax2TiffCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("fax2tiff", {"-Q", "in.g3"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Fax2TiffCli, MissingOptionValueShowsUsageAndFails)
{
    for (const char *option : {"-o", "-R"})
    {
        EXPECT_TRUE(tifftest::showsUsage(runTool("fax2tiff", {option}), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << option;
    }
}

TEST(Fax2TiffCli, MissingInputFailsWithoutOutput)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_fax2tiff_cli_missing_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("fax2tiff", {"-o", out, "tool_fax2tiff_cli_no_such.g3"}), 1,
        "tool_fax2tiff_cli_no_such.g3: Can not open"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Fax2TiffCli, MissingInputKeepsAFifoOutput)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_fax2tiff_cli_fifo_out");
    if (!tifftest::makeFifo(out))
    {
        GTEST_SKIP() << "cannot create a FIFO";
    }
    EXPECT_TRUE(tifftest::failsWith(
        runTool("fax2tiff", {"-o", out, "tool_fax2tiff_cli_no_such.g3"}), 1,
        "tool_fax2tiff_cli_no_such.g3: Can not open"));
    EXPECT_TRUE(tifftest::isFifo(out));
}

TEST(Fax2TiffCli, UsageErrorAfterOutputOptionCreatesNothing)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_fax2tiff_cli_usage_out.tif");
    const ToolResult result =
        runTool("fax2tiff", {"-o", out, "-Q", "tool_fax2tiff_cli_in.g3"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Fax2TiffCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("fax2tiff", {"-o", "tool_fax2tiff_cli_no_such_dir/out.tif",
                             imagePath("miniswhite-1c-1b.g3")}),
        1, "Can not create or open tool_fax2tiff_cli_no_such_dir/out.tif"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Fax2TiffCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-R", "abc"}, {"-r", "16x"}, {"-r", "-2"}, {"-r", "4294967296"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("fax2tiff", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}

TEST(Fax2TiffCli, NonNumericWidthFails)
{
    EXPECT_TRUE(
        tifftest::failsWith(runTool("fax2tiff", {"-X", "1728x", "in.g3"}), 1,
                            "The input width 1728x is not reasonable"));
}
