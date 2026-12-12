/*
 * Black-box tests of the ppm2tiff command-line tool (tools/ppm2tiff.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the ppm2tiff shell scripts and their CMake twins
 * (ppm2tiff_pbm.sh, ppm2tiff_pgm.sh, ppm2tiff_ppm.sh;
 * add_convert_test(ppm2tiff ...)), and extend them: where the scripts
 * checked only the exit status plus a tiffinfo walk, these tests parse
 * the PNM input themselves and require the TIFF output to decode to the
 * same pixels, alongside tag pins per input class.
 */

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::imagesIdentical;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolResult;

namespace
{

/* Read a binary PNM file (P4/P5/P6, maxval 255 or 65535, 16-bit samples
 * big-endian) as the RGBA rendering decodeRGBA would give for the same
 * raster: PBM 1-bits are black, greys expand to (g,g,g), and 16-bit
 * samples are squashed to their high byte. */
std::optional<DecodedImage> readPnm(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        return std::nullopt;
    }

    std::string magic;
    in >> magic;
    if (magic != "P4" && magic != "P5" && magic != "P6")
    {
        return std::nullopt;
    }

    /* Header tokens with '#' comments running to end of line. */
    auto nextValue = [&in]() -> long
    {
        std::string token;
        while (in >> token)
        {
            if (token[0] == '#')
            {
                std::string rest;
                std::getline(in, rest);
                continue;
            }
            return std::stol(token);
        }
        return -1;
    };

    const long width = nextValue();
    const long height = nextValue();
    const long maxval = magic == "P4" ? 1 : nextValue();
    if (width <= 0 || height <= 0 || maxval <= 0)
    {
        return std::nullopt;
    }
    in.get(); /* the single whitespace byte before the raster */

    DecodedImage image;
    image.width = static_cast<uint32_t>(width);
    image.height = static_cast<uint32_t>(height);
    image.pixels.resize(static_cast<size_t>(width) * height);

    auto packGrey = [](unsigned g)
    { return static_cast<uint32_t>(g | (g << 8) | (g << 16) | 0xFF000000u); };

    if (magic == "P4")
    {
        const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
        std::vector<unsigned char> row(rowBytes);
        for (long y = 0; y < height; y++)
        {
            in.read(reinterpret_cast<char *>(row.data()),
                    static_cast<std::streamsize>(rowBytes));
            for (long x = 0; x < width; x++)
            {
                const bool black = (row[x / 8] >> (7 - x % 8)) & 1;
                image.pixels[static_cast<size_t>(y) * width + x] =
                    packGrey(black ? 0 : 255);
            }
        }
    }
    else
    {
        const int samples = magic == "P6" ? 3 : 1;
        const int bytesPerSample = maxval > 255 ? 2 : 1;
        std::vector<unsigned char> row(static_cast<size_t>(width) * samples *
                                       bytesPerSample);
        for (long y = 0; y < height; y++)
        {
            in.read(reinterpret_cast<char *>(row.data()),
                    static_cast<std::streamsize>(row.size()));
            for (long x = 0; x < width; x++)
            {
                unsigned channel[3];
                for (int s = 0; s < samples; s++)
                {
                    const unsigned char *at =
                        &row[(static_cast<size_t>(x) * samples + s) *
                             bytesPerSample];
                    if (bytesPerSample == 2)
                    {
                        /* 16-bit PNM samples are big-endian; the RGBA
                         * engine converts them with the rounding table
                         * (v + 128) / 257 (tif_getimage.c
                         * BuildMapBitdepth16To8). */
                        const unsigned v =
                            (static_cast<unsigned>(at[0]) << 8) | at[1];
                        channel[s] = (v + 128) / 257;
                    }
                    else
                    {
                        channel[s] = at[0];
                    }
                }
                if (samples == 1)
                {
                    image.pixels[static_cast<size_t>(y) * width + x] =
                        packGrey(channel[0]);
                }
                else
                {
                    image.pixels[static_cast<size_t>(y) * width + x] =
                        channel[0] | (channel[1] << 8) | (channel[2] << 16) |
                        0xFF000000u;
                }
            }
        }
    }
    if (!in)
    {
        return std::nullopt;
    }
    return image;
}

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

struct PnmCase
{
    const char *name;  /* test case name */
    const char *image; /* file under test/images */
    uint16_t photometric;
    uint16_t bitsPerSample;
    uint16_t samplesPerPixel;
};

class Ppm2TiffConvert : public testing::TestWithParam<PnmCase>
{
};

TEST_P(Ppm2TiffConvert, OutputDecodesToThePnmPixels)
{
    const PnmCase &param = GetParam();
    const std::string source = imagePath(param.image);
    const std::string out =
        std::string("tool_ppm2tiff_") + param.name + ".tiff";

    ToolResult result = runTool("ppm2tiff", {source, out});
    ASSERT_EQ(result.exitCode, 0) << "ppm2tiff failed; stderr:\n"
                                  << result.errors;

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), param.photometric);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), param.bitsPerSample);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), param.samplesPerPixel);

    std::optional<DecodedImage> expected = readPnm(source);
    ASSERT_TRUE(expected.has_value()) << "cannot parse " << source;
    std::string error;
    std::optional<DecodedImage> actual = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(actual.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(*expected, *actual));

    (void)std::remove(out.c_str());
}

std::string pnmCaseName(const testing::TestParamInfo<PnmCase> &info)
{
    return info.param.name;
}

INSTANTIATE_TEST_SUITE_P(
    Formats, Ppm2TiffConvert,
    testing::Values(
        PnmCase{"pbm", "miniswhite-1c-1b.pbm", PHOTOMETRIC_MINISWHITE, 1, 1},
        PnmCase{"pgm", "minisblack-1c-8b.pgm", PHOTOMETRIC_MINISBLACK, 8, 1},
        PnmCase{"ppm16", "rgb-3c-16b.ppm", PHOTOMETRIC_RGB, 16, 3},
        PnmCase{"ppm8", "rgb-3c-8b.ppm", PHOTOMETRIC_RGB, 8, 3}),
    pnmCaseName);

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to ppm2tiff. */

namespace
{
const char *const kCliUsage = "usage: ppm2tiff [options] input.ppm output.tif";
} // namespace

TEST(Ppm2TiffCli, NoArgumentsReportsTooFewAndFails)
{
    const ToolResult result = runTool("ppm2tiff", {});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "Too few arguments"))
        << result.errors;
}

TEST(Ppm2TiffCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("ppm2tiff", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(Ppm2TiffCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(
        tifftest::showsUsage(runTool("ppm2tiff", {"-Q", "in.ppm", "out.tif"}),
                             1, tifftest::Stream::Err, kCliUsage));
}

TEST(Ppm2TiffCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("ppm2tiff", {"-c"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Ppm2TiffCli, InvalidCompressionShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("ppm2tiff", {"-c", "bogus", "in.ppm", "out.tif"}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(Ppm2TiffCli, ThreeOperandsReportTooManyAndFail)
{
    const ToolResult result = runTool("ppm2tiff", {"a", "b", "c"});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "Too many arguments"))
        << result.errors;
}

TEST(Ppm2TiffCli, MissingInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_ppm2tiff_cli_missing_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("ppm2tiff", {"tool_ppm2tiff_cli_no_such.ppm", out}), 1,
        "tool_ppm2tiff_cli_no_such.ppm: Can not open."));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Ppm2TiffCli, NonPpmInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_ppm2tiff_cli_junk.ppm");
    const std::string out = scratch.add("tool_ppm2tiff_cli_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a PPM file"));
    EXPECT_TRUE(tifftest::failsWith(runTool("ppm2tiff", {junk, out}), 1,
                                    "Not a PPM file."));
}

TEST(Ppm2TiffCli, EmptyStdinFails)
{
    /* With one operand the input is standard input (the null device). */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_ppm2tiff_cli_stdin_out.tif");
    EXPECT_TRUE(tifftest::failsWith(runTool("ppm2tiff", {out}), 1,
                                    "<stdin>: Not a PPM file."));
}

TEST(Ppm2TiffCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("ppm2tiff", {imagePath("rgb-3c-8b.ppm"),
                             "tool_ppm2tiff_cli_no_such_dir/out.tif"}),
        1, "tool_ppm2tiff_cli_no_such_dir/out.tif"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Ppm2TiffCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-r", "abc"}, {"-R", "72dpi"}, {"-c", "lzw:2x"}, {"-c", "jpeg:1e2"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("ppm2tiff", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}

/* Header values must be unsigned decimal numbers that fit; fscanf("%u")
 * accepted a sign and overflowed silently. */
TEST(Ppm2TiffCli, InvalidHeaderValuesFail)
{
    tifftest::ScratchFiles scratch;
    const std::string in = scratch.add("tool_ppm2tiff_cli_header.ppm");
    const std::string out = scratch.add("tool_ppm2tiff_cli_header_out.tif");
    for (const char *header : {"P5\n-2 2\n255\n", "P5\n2 +2\n255\n",
                               "P5\n4294967296 2\n255\n", "P4\n2 x\n"})
    {
        ASSERT_TRUE(tifftest::writeTextFile(in, header));
        EXPECT_TRUE(tifftest::failsWith(runTool("ppm2tiff", {in, out}), 1,
                                        "Not a PPM file."))
            << header;
    }
}
