/*
 * Black-box tests of the tiff2bw command-line tool (tools/tiff2bw.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the tiff2bw shell scripts, and extend them: where
 * the scripts checked only the exit status plus a `tiffinfo -D` walk,
 * these tests verify the output's structure and tags and compute the
 * expected greyscale pixels from the source with the tool's own integer
 * luminance arithmetic.  They also pin the diagnostics for the input
 * classes the tool rejects, which is why most of the generated scripts
 * could never be enabled.
 *
 * Replaced scripts (Autotools) and CMake test definitions:
 *  - tiff2bw-palette-1c-8b.sh, tiff2bw-quad-lzw-compat.sh,
 *    tiff2bw-rgb-3c-8b.sh / add_convert_tests(tiff2bw ... RGBIMAGES)
 *                                             -> Tiff2BwConvert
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
#include "tool_cli.h"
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

/* Read an ASCII tag; empty when absent. */
std::string readTagAscii(const std::string &path, uint32_t tag)
{
    std::string value;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        char *text = nullptr;
        if (TIFFGetField(tif, tag, &text) && text != nullptr)
        {
            value = text;
        }
        TIFFClose(tif);
    }
    return value;
}

/* The tool's luminance arithmetic (tools/tiff2bw.c): the default 30/59/11
 * percentages become fixed-point weights PCT(x) = (x*256 + 50)/100, i.e.
 * 77/151/28, and each pixel is (77*R + 151*G + 28*B) >> 8. */
DecodedImage expectedGreyscale(const DecodedImage &src)
{
    DecodedImage expected = src;
    for (uint32_t &pixel : expected.pixels)
    {
        const uint32_t grey = (77 * TIFFGetR(pixel) + 151 * TIFFGetG(pixel) +
                               28 * TIFFGetB(pixel)) >>
                              8;
        pixel = grey | (grey << 8) | (grey << 16) | (0xFFu << 24);
    }
    return expected;
}

/* Run tiff2bw and require success; failures show the captured stderr. */
void runTiff2BwOk(const std::vector<std::string> &args)
{
    ToolResult result = runTool("tiff2bw", args);
    ASSERT_EQ(result.exitCode, 0) << "tiff2bw failed; stderr:\n"
                                  << result.errors << "\nstdout:\n"
                                  << result.output;
}

/* ------------------------- conversion matrix ------------------------- */

class Tiff2BwConvert : public testing::TestWithParam<ToolImage>
{
};

TEST_P(Tiff2BwConvert, OutputIsTheWeightedLuminanceOfTheSource)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    const std::string source = imagePath(param.name);
    const std::string out = std::string("tool_tiff2bw_") + param.name;

    runTiff2BwOk({source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_MINISBLACK);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 8);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 1);
    EXPECT_EQ(readTagAscii(out, TIFFTAG_SOFTWARE), "tiff2bw");

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    const DecodedImage expected = expectedGreyscale(*sourceImage);
    if (std::string(param.name).rfind("palette", 0) == 0)
    {
        /* The tool converts a 16-bit colormap with CVT(x) = x*255/65535
         * (truncating) while the RGBA decode shifts (x >> 8), so the
         * palette entries it weighs can sit one below the decoded ones:
         * the result is within 1 of the computed luminance, not equal. */
        EXPECT_TRUE(imagesClose(expected, *outImage, 1));
    }
    else
    {
        EXPECT_TRUE(imagesIdentical(expected, *outImage));
    }

    (void)std::remove(out.c_str());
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

/* The three images tiff2bw accepts (8-bit RGB or palette): the RGBIMAGES
 * list the CMake matrix and the three registered scripts used. */
INSTANTIATE_TEST_SUITE_P(Images, Tiff2BwConvert,
                         testing::Values(ToolImage{"palette-1c-8b.tiff", 0},
                                         ToolImage{"rgb-3c-8b.tiff", 0},
                                         ToolImage{"quad-lzw-compat.tiff",
                                                   COMPRESSION_LZW}),
                         convertName);

/* ------------------------- rejected inputs --------------------------- */

TEST(Tiff2BwUsage, NonRgbInputIsRejected)
{
    ToolResult result = runTool("tiff2bw", {imagePath("minisblack-1c-8b.tiff"),
                                            "tool_tiff2bw_rejected_grey.tiff"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.errors.find("Bad photometric"), std::string::npos)
        << result.errors;
}

TEST(Tiff2BwUsage, SixteenBitInputIsRejected)
{
    ToolResult result = runTool("tiff2bw", {imagePath("rgb-3c-16b.tiff"),
                                            "tool_tiff2bw_rejected_16b.tiff"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.errors.find("only handle 8-bit samples"),
              std::string::npos)
        << result.errors;
}

/* ----------------------------- options ------------------------------- */

TEST(Tiff2BwOptions, CompressionOptionSetsTheTag)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");

    const std::string source = imagePath("rgb-3c-8b.tiff");
    const std::string out = "tool_tiff2bw_lzw.tiff";

    runTiff2BwOk({"-c", "lzw", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_LZW);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(expectedGreyscale(*sourceImage), *outImage));

    (void)std::remove(out.c_str());
}

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiff2bw. */

namespace
{
const char *const kCliUsage = "usage: tiff2bw [options] input.tif output.tif";
} // namespace

TEST(Tiff2BwCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2bw", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2BwCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2bw", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(Tiff2BwCli, UnknownOptionShowsUsageAndFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2bw_cli_unknown_out.tif");
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2bw", {"-Q", imagePath("rgb-3c-8b.tiff"), out}), 1,
        tifftest::Stream::Err, kCliUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Tiff2BwCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2bw", {"-R"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2BwCli, InvalidOptionValuesShowUsageAndFail)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2bw", {"-c", "bogus", "in.tif", "out.tif"}), 1,
        tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2bw", {"-R", "200", "in.tif", "out.tif"}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2BwCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2bw", {"in.tif"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2BwCli, ExtraOperandShowsUsage)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2bw_cli_extra_out.tif");
    const std::string extra = scratch.add("tool_tiff2bw_cli_extra_unused.tif");
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2bw", {imagePath("rgb-3c-8b.tiff"), out, extra}), 1,
        tifftest::Stream::Err, kCliUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
    EXPECT_FALSE(tifftest::fileExists(extra));
}

TEST(Tiff2BwCli, MissingInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2bw_cli_missing_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiff2bw", {"tool_tiff2bw_cli_no_such.tif", out}), 1,
        "tool_tiff2bw_cli_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Tiff2BwCli, NonTiffInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiff2bw_cli_junk.tif");
    const std::string out = scratch.add("tool_tiff2bw_cli_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(
        tifftest::failsWith(runTool("tiff2bw", {junk, out}), 1, "Not a TIFF"));
}

TEST(Tiff2BwCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiff2bw", {imagePath("rgb-3c-8b.tiff"),
                            "tool_tiff2bw_cli_no_such_dir/out.tif"}),
        1, "tool_tiff2bw_cli_no_such_dir/out.tif"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Tiff2BwCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-r", "abc"}, {"-R", "50%"},    {"-G", "101"},
        {"-B", "-1"},  {"-c", "jpeg:q"}, {"-c", "lzw:2x"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2bw", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}
