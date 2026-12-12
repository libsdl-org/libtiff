/*
 * Black-box tests of the tiffmedian command-line tool
 * (tools/tiffmedian.c), run as a child process through tool_runner.h.
 *
 * Port of test_tiffmedian_samples.c (regression test for input sample
 * layout handling): tiffmedian accepts RGB images with BitsPerSample 8
 * or 16 and SamplesPerPixel >= 3, but its scanline loops read exactly
 * three bytes per pixel, so extra samples (RGBA) must be skipped by
 * stride, and 16-bit input must be refused rather than silently
 * mis-converted.
 *
 * Each case writes a 16x16 image with four quadrant colours, runs
 * tiffmedian, and requires the palette output to reproduce the quadrant
 * colours (the first row only under -f: error diffusion keeps just the
 * first row exact).
 *
 * The quadrant colours 0 and 255 have identical high and low five bits,
 * so a second colour set with mid-range components checks that the
 * histogram bins each colour by its high bits, like the quantiser does
 * (issue #976).
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::runTool;
using tifftest::ToolResult;

namespace
{

constexpr uint32_t kSize = 16;

typedef unsigned char QuadColors[4][3];

const QuadColors kQuadColors = {
    {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}};

/* Components whose low five bits differ from their high five bits. */
const QuadColors kMidQuadColors = {
    {200, 100, 50}, {50, 200, 100}, {100, 50, 200}, {180, 180, 60}};

const unsigned char *quadColor(const QuadColors &colors, uint32_t x, uint32_t y)
{
    return colors[(y >= kSize / 2 ? 2 : 0) + (x >= kSize / 2 ? 1 : 0)];
}

bool writeQuadInput(const std::string &path, unsigned bps, unsigned spp,
                    const QuadColors &colors = kQuadColors)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    if (tif == nullptr)
    {
        return false;
    }
    const unsigned bytes = bps / 8;
    const uint16_t extra = EXTRASAMPLE_UNASSALPHA;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kSize);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kSize);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kSize);
    if (spp > 3)
    {
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra);
    }
    std::vector<unsigned char> row(static_cast<size_t>(kSize) * spp * bytes);
    for (uint32_t y = 0; y < kSize; y++)
    {
        for (uint32_t x = 0; x < kSize; x++)
        {
            const unsigned char *c = quadColor(colors, x, y);
            for (unsigned s = 0; s < spp; s++)
            {
                const unsigned char v = s < 3 ? c[s] : 128;
                unsigned char *p =
                    &row[(static_cast<size_t>(x) * spp + s) * bytes];
                p[0] = v;
                if (bytes == 2)
                {
                    p[1] = v;
                }
            }
        }
        if (TIFFWriteScanline(tif, row.data(), y, 0) < 0)
        {
            TIFFClose(tif);
            return false;
        }
    }
    TIFFClose(tif);
    return true;
}

bool nearColor(unsigned colormap16, unsigned expected8)
{
    const unsigned v = (colormap16 * 255u) / 65535u;
    const unsigned d = v > expected8 ? v - expected8 : expected8 - v;
    return d <= 16;
}

/* Verify the first nrows rows of the palette image reproduce the
 * quadrant colours. */
testing::AssertionResult reproducesQuadrants(const std::string &path,
                                             uint32_t nrows,
                                             const QuadColors &colors)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return testing::AssertionFailure()
               << "can not open tiffmedian output " << path;
    }
    uint16_t photo = 0;
    uint16_t bps = 0;
    uint16_t *cr = nullptr;
    uint16_t *cg = nullptr;
    uint16_t *cb = nullptr;
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo);
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    if (photo != PHOTOMETRIC_PALETTE || bps != 8 ||
        !TIFFGetField(tif, TIFFTAG_COLORMAP, &cr, &cg, &cb))
    {
        TIFFClose(tif);
        return testing::AssertionFailure()
               << path << " is not an 8-bit palette image";
    }
    std::vector<unsigned char> row(static_cast<size_t>(TIFFScanlineSize(tif)));
    for (uint32_t y = 0; y < nrows; y++)
    {
        if (TIFFReadScanline(tif, row.data(), y, 0) < 0)
        {
            TIFFClose(tif);
            return testing::AssertionFailure()
                   << "can not read row " << y << " of " << path;
        }
        for (uint32_t x = 0; x < kSize; x++)
        {
            const unsigned char *c = quadColor(colors, x, y);
            const unsigned i = row[x];
            if (!nearColor(cr[i], c[0]) || !nearColor(cg[i], c[1]) ||
                !nearColor(cb[i], c[2]))
            {
                TIFFClose(tif);
                return testing::AssertionFailure()
                       << "pixel (" << x << "," << y << ") palette index " << i
                       << " does not reproduce input colour (" << int(c[0])
                       << "," << int(c[1]) << "," << int(c[2]) << ")";
            }
        }
    }
    TIFFClose(tif);
    return testing::AssertionSuccess();
}

/* One conversion case: write the quad image with the given samples per
 * pixel, run tiffmedian (dithered with -f, where error diffusion keeps
 * only the first row exact), and check the palette output. */
void expectConverted(const char *name, unsigned spp, bool dither,
                     const QuadColors &colors = kQuadColors)
{
    const std::string in = std::string("tool_tiffmedian_") + name + "_in.tif";
    const std::string out = std::string("tool_tiffmedian_") + name + "_out.tif";
    ASSERT_TRUE(writeQuadInput(in, 8, spp, colors));

    std::vector<std::string> args;
    if (dither)
    {
        args.push_back("-f");
    }
    args.push_back(in);
    args.push_back(out);
    ToolResult result = runTool("tiffmedian", args);
    ASSERT_EQ(result.exitCode, 0) << "tiffmedian failed; stderr:\n"
                                  << result.errors;
    EXPECT_TRUE(reproducesQuadrants(out, dither ? 1 : kSize, colors));

    (void)std::remove(in.c_str());
    (void)std::remove(out.c_str());
}

TEST(TiffmedianSamples, Control8BitRgb) { expectConverted("rgb", 3, false); }

TEST(TiffmedianSamples, Control8BitRgbDithered)
{
    expectConverted("rgb_f", 3, true);
}

TEST(TiffmedianSamples, MidRangeColoursAreReproduced)
{
    expectConverted("mid", 3, false, kMidQuadColors);
}

TEST(TiffmedianSamples, MidRangeColoursAreReproducedDithered)
{
    expectConverted("mid_f", 3, true, kMidQuadColors);
}

TEST(TiffmedianSamples, RgbaExtraSampleIsSkipped)
{
    expectConverted("rgba", 4, false);
}

TEST(TiffmedianSamples, RgbaExtraSampleIsSkippedDithered)
{
    expectConverted("rgba_f", 4, true);
}

TEST(TiffmedianSamples, SixteenBitInputIsRefused)
{
    const std::string in = "tool_tiffmedian_16b_in.tif";
    const std::string out = "tool_tiffmedian_16b_out.tif";
    ASSERT_TRUE(writeQuadInput(in, 16, 3));

    /* 16-bit input must be refused, not silently mis-converted. */
    ToolResult result = runTool("tiffmedian", {in, out});
    EXPECT_EQ(result.exitCode, EXIT_FAILURE) << "stderr:\n" << result.errors;
    EXPECT_FALSE(result.signalled);

    (void)std::remove(in.c_str());
    (void)std::remove(out.c_str());
}

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiffmedian. */

namespace
{
const char *const kCliUsage =
    "usage: tiffmedian [options] input.tif output.tif";
} // namespace

TEST(TiffmedianCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffmedian", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffmedianCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffmedian", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(TiffmedianCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(
        tifftest::showsUsage(runTool("tiffmedian", {"-Q", "in.tif", "out.tif"}),
                             1, tifftest::Stream::Err, kCliUsage));
}

TEST(TiffmedianCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffmedian", {"-c"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffmedianCli, InvalidOptionValuesShowUsageAndFail)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffmedian", {"-c", "bogus", "in.tif", "out.tif"}), 1,
        tifftest::Stream::Err, kCliUsage));
    const ToolResult zeroColours =
        runTool("tiffmedian", {"-C", "0", "in.tif", "out.tif"});
    EXPECT_EQ(zeroColours.exitCode, 1);
    EXPECT_FALSE(zeroColours.signalled);
    EXPECT_TRUE(tifftest::contains(zeroColours.errors, kCliUsage))
        << zeroColours.errors;
}

TEST(TiffmedianCli, WrongOperandCountsShowUsageAndFail)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffmedian", {"in.tif"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(
        tifftest::showsUsage(runTool("tiffmedian", {"a.tif", "b.tif", "c.tif"}),
                             1, tifftest::Stream::Err, kCliUsage));
}

TEST(TiffmedianCli, MissingInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffmedian_cli_missing_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffmedian", {"tool_tiffmedian_cli_no_such.tif", out}), 1,
        "tool_tiffmedian_cli_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffmedianCli, NonTiffInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiffmedian_cli_junk.tif");
    const std::string out = scratch.add("tool_tiffmedian_cli_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(tifftest::failsWith(runTool("tiffmedian", {junk, out}), 1,
                                    "Not a TIFF"));
}

TEST(TiffmedianCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffmedian", {tifftest::imagePath("rgb-3c-8b.tiff"),
                               "tool_tiffmedian_cli_no_such_dir/out.tif"}),
        1, "tool_tiffmedian_cli_no_such_dir/out.tif"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(TiffmedianCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-r", "abc"}, {"-C", "256x"}, {"-c", "zip:2.5"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiffmedian", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}
