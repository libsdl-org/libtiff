/*
 * Black-box tests of the addtiffo contrib tool (contrib/addtiffo), run
 * as a child process through tool_runner.h.
 *
 * addtiffo opens a TIFF file for update and appends one reduced-resolution
 * directory (SubFileType FILETYPE_REDUCEDIMAGE) per requested reduction
 * factor, each ceil(width / factor) by ceil(height / factor) with the
 * same sample layout and block organisation as the full-resolution image.
 *
 * The cases write a small image whose pixel values encode their
 * coordinates and sample index, run addtiffo on it, and check the
 * directories it appended: their count, dimensions and layout, and their
 * pixels (each nearest-resampled overview pixel must be the top-left
 * source pixel of the factor x factor cell it covers, and each
 * average-resampled pixel the mean of the cell's pixels).  The
 * failure cases check that bad arguments, unreadable files, unsupported
 * images and image data that fails to read give a non-zero exit status.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_runner.h"

using tifftest::directoryCount;
using tifftest::RawTiff;
using tifftest::runTool;
using tifftest::ToolResult;

namespace
{

/* The layout of a generated input image. */
struct Layout
{
    uint32_t width = 64;
    uint32_t height = 48;
    uint16_t spp = 1;
    uint16_t planar = PLANARCONFIG_CONTIG;
    bool tiled = false;
    uint32_t rowsPerStrip = 8;
    uint32_t tileSize = 16;
};

/* The value of sample s of source pixel (x, y). */
unsigned char sourceValue(uint32_t x, uint32_t y, uint32_t s)
{
    return static_cast<unsigned char>((x * 3 + y * 7 + s * 85) & 0xff);
}

/* Decoded 8-bit samples, indexed [(s * height + y) * width + x]. */
struct Samples
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t spp = 0;
    std::vector<unsigned char> data;

    unsigned char at(uint32_t x, uint32_t y, uint32_t s) const
    {
        return data[(static_cast<size_t>(s) * height + y) * width + x];
    }
};

bool writeInput(const std::string &path, const Layout &l)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    if (tif == nullptr)
    {
        return false;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, l.width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, l.height);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, l.spp);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, l.planar);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                 l.spp == 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    bool ok = true;
    const bool separate = l.planar == PLANARCONFIG_SEPARATE;
    const uint32_t planes = separate ? l.spp : 1;
    const uint32_t perPixel = separate ? 1 : l.spp;
    if (l.tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, l.tileSize);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, l.tileSize);
        std::vector<unsigned char> tile(static_cast<size_t>(TIFFTileSize(tif)));
        for (uint32_t p = 0; ok && p < planes; p++)
        {
            for (uint32_t ty = 0; ok && ty < l.height; ty += l.tileSize)
            {
                for (uint32_t tx = 0; ok && tx < l.width; tx += l.tileSize)
                {
                    std::fill(tile.begin(), tile.end(), 0);
                    for (uint32_t y = ty; y < ty + l.tileSize && y < l.height;
                         y++)
                    {
                        for (uint32_t x = tx;
                             x < tx + l.tileSize && x < l.width; x++)
                        {
                            for (uint32_t s = 0; s < perPixel; s++)
                            {
                                tile[((static_cast<size_t>(y - ty) *
                                           l.tileSize +
                                       (x - tx)) *
                                      perPixel) +
                                     s] = sourceValue(x, y, p + s);
                            }
                        }
                    }
                    ok = TIFFWriteTile(tif, tile.data(), tx, ty, 0,
                                       static_cast<tsample_t>(p)) >= 0;
                }
            }
        }
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, l.rowsPerStrip);
        std::vector<unsigned char> row(static_cast<size_t>(l.width) * perPixel);
        for (uint32_t p = 0; ok && p < planes; p++)
        {
            for (uint32_t y = 0; ok && y < l.height; y++)
            {
                for (uint32_t x = 0; x < l.width; x++)
                {
                    for (uint32_t s = 0; s < perPixel; s++)
                    {
                        row[static_cast<size_t>(x) * perPixel + s] =
                            sourceValue(x, y, p + s);
                    }
                }
                ok = TIFFWriteScanline(tif, row.data(), y,
                                       static_cast<tsample_t>(p)) >= 0;
            }
        }
    }
    TIFFClose(tif);
    return ok;
}

/* Decode the current directory of tif, a strip or tile organised image
 * with 8-bit samples, into s. */
testing::AssertionResult readSamples(TIFF *tif, Samples &out)
{
    uint16_t bps = 0;
    uint16_t planar = PLANARCONFIG_CONTIG;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &out.width);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &out.height);
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &out.spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
    if (bps != 8)
    {
        return testing::AssertionFailure() << "BitsPerSample " << bps;
    }
    out.data.assign(static_cast<size_t>(out.width) * out.height * out.spp, 0);
    const bool separate = planar == PLANARCONFIG_SEPARATE;
    const uint32_t planes = separate ? out.spp : 1;
    const uint32_t perPixel = separate ? 1 : out.spp;

    uint32_t bw = out.width;
    uint32_t bh = 0;
    tmsize_t blockSize = 0;
    if (TIFFIsTiled(tif))
    {
        TIFFGetField(tif, TIFFTAG_TILEWIDTH, &bw);
        TIFFGetField(tif, TIFFTAG_TILELENGTH, &bh);
        blockSize = TIFFTileSize(tif);
    }
    else
    {
        TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &bh);
        if (bh > out.height)
        {
            bh = out.height;
        }
        blockSize = TIFFStripSize(tif);
    }
    if (bw == 0 || bh == 0 || blockSize <= 0)
    {
        return testing::AssertionFailure() << "invalid block size";
    }
    std::vector<unsigned char> block(static_cast<size_t>(blockSize));
    for (uint32_t p = 0; p < planes; p++)
    {
        for (uint32_t by = 0; by < out.height; by += bh)
        {
            for (uint32_t bx = 0; bx < out.width; bx += bw)
            {
                tmsize_t got;
                if (TIFFIsTiled(tif))
                {
                    got = TIFFReadEncodedTile(
                        tif,
                        TIFFComputeTile(tif, bx, by, 0,
                                        static_cast<tsample_t>(p)),
                        block.data(), blockSize);
                }
                else
                {
                    got = TIFFReadEncodedStrip(
                        tif,
                        TIFFComputeStrip(tif, by, static_cast<tsample_t>(p)),
                        block.data(), blockSize);
                }
                if (got < 0)
                {
                    return testing::AssertionFailure()
                           << "can not read block at (" << bx << "," << by
                           << ") plane " << p;
                }
                for (uint32_t y = by; y < by + bh && y < out.height; y++)
                {
                    for (uint32_t x = bx; x < bx + bw && x < out.width; x++)
                    {
                        for (uint32_t s = 0; s < perPixel; s++)
                        {
                            out.data[(static_cast<size_t>(p + s) * out.height +
                                      y) *
                                         out.width +
                                     x] =
                                block[(static_cast<size_t>(y - by) * bw +
                                       (x - bx)) *
                                          perPixel +
                                      s];
                        }
                    }
                }
            }
        }
    }
    return testing::AssertionSuccess();
}

enum class Resampling
{
    nearest,
    average
};

/* The expected value of sample s of overview pixel (x, y) at factor f.
 * Nearest resampling takes the top-left source pixel of the f x f cell
 * that the overview pixel covers.  Average resampling takes the mean of
 * the cell's source pixels that lie within the image, truncated.  Both
 * hold whether or not the cell spans several source strips or tiles
 * (issue #1054). */
unsigned char expectedValue(uint32_t x, uint32_t y, uint32_t s, uint32_t f,
                            const Layout &l, Resampling r)
{
    if (r == Resampling::nearest)
    {
        return sourceValue(x * f, y * f, s);
    }
    unsigned sum = 0;
    unsigned count = 0;
    for (uint32_t sy = y * f; sy < (y + 1) * f && sy < l.height; sy++)
    {
        for (uint32_t sx = x * f; sx < (x + 1) * f && sx < l.width; sx++)
        {
            sum += sourceValue(sx, sy, s);
            count++;
        }
    }
    return static_cast<unsigned char>(sum / count);
}

/* Check that path holds the full-resolution image described by l,
 * unchanged, followed by one overview directory per factor, with the
 * pixels that resampling r gives (see expectedValue()). */
testing::AssertionResult hasOverviews(const std::string &path, const Layout &l,
                                      const std::vector<uint32_t> &factors,
                                      Resampling r = Resampling::nearest)
{
    const unsigned dirs = directoryCount(path);
    if (dirs != factors.size() + 1)
    {
        return testing::AssertionFailure()
               << path << " has " << dirs << " directories, expected "
               << factors.size() + 1;
    }
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return testing::AssertionFailure() << "can not open " << path;
    }
    for (size_t i = 0; i <= factors.size(); i++)
    {
        const uint32_t f = i == 0 ? 1 : factors[i - 1];
        if (!TIFFSetDirectory(tif, static_cast<tdir_t>(i)))
        {
            TIFFClose(tif);
            return testing::AssertionFailure()
                   << "can not read directory " << i;
        }
        uint32_t subfiletype = 0;
        uint16_t planar = 0;
        TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &subfiletype);
        TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
        Samples got;
        testing::AssertionResult read = readSamples(tif, got);
        const bool tiled = TIFFIsTiled(tif) != 0;
        if (!read)
        {
            TIFFClose(tif);
            return read << " (directory " << i << ")";
        }
        const uint32_t ew = (l.width + f - 1) / f;
        const uint32_t eh = (l.height + f - 1) / f;
        const uint32_t et = i == 0 ? 0 : FILETYPE_REDUCEDIMAGE;
        if (got.width != ew || got.height != eh || got.spp != l.spp ||
            subfiletype != et || tiled != l.tiled ||
            (l.spp > 1 && planar != l.planar))
        {
            TIFFClose(tif);
            return testing::AssertionFailure()
                   << "directory " << i << " (factor " << f << ") is "
                   << got.width << "x" << got.height << " spp " << got.spp
                   << " planar " << planar << " tiled " << tiled
                   << " subfiletype " << subfiletype << ", expected " << ew
                   << "x" << eh << " spp " << l.spp << " planar " << l.planar
                   << " tiled " << l.tiled << " subfiletype " << et;
        }
        for (uint32_t s = 0; s < got.spp; s++)
        {
            for (uint32_t y = 0; y < got.height; y++)
            {
                for (uint32_t x = 0; x < got.width; x++)
                {
                    const unsigned char want = expectedValue(
                        x, y, s, f, l, i == 0 ? Resampling::nearest : r);
                    if (got.at(x, y, s) != want)
                    {
                        TIFFClose(tif);
                        return testing::AssertionFailure()
                               << "directory " << i << " (factor " << f
                               << ") sample " << s << " at (" << x << "," << y
                               << ") is " << int(got.at(x, y, s))
                               << ", expected " << int(want);
                    }
                }
            }
        }
    }
    TIFFClose(tif);
    return testing::AssertionSuccess();
}

std::vector<std::string> overviewArgs(const std::string &path,
                                      const std::vector<uint32_t> &factors)
{
    std::vector<std::string> args{path};
    for (uint32_t f : factors)
    {
        args.push_back(std::to_string(f));
    }
    return args;
}

/* Write an image with layout l, add overviews at the given factors with
 * resampling r, and check the result. */
void expectOverviews(const char *name, const Layout &l,
                     const std::vector<uint32_t> &factors,
                     Resampling r = Resampling::nearest)
{
    const std::string path = std::string("tool_addtiffo_") + name + ".tif";
    ASSERT_TRUE(writeInput(path, l));

    std::vector<std::string> args;
    if (r == Resampling::average)
    {
        args = {"-r", "average"};
    }
    const std::vector<std::string> rest = overviewArgs(path, factors);
    args.insert(args.end(), rest.begin(), rest.end());
    ToolResult result = runTool("addtiffo", args);
    EXPECT_EQ(result.exitCode, 0) << "addtiffo failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(hasOverviews(path, l, factors, r));

    std::remove(path.c_str());
}

TEST(AddtiffoOverviews, StripGray)
{
    Layout l;
    expectOverviews("strip_gray", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, StripGrayOddSize)
{
    /* Dimensions that are not multiples of the factors or the strip
     * height give partial overview pixels and a partial last strip.  With
     * 7-row strips, factor cells span two source strips; they used to be
     * sampled from the wrong rows, and the last overview rows were left
     * unwritten (issue #1054). */
    Layout l;
    l.width = 67;
    l.height = 45;
    l.rowsPerStrip = 7;
    expectOverviews("strip_gray_odd", l, {2, 4, 8});
}

/* Issue #1054: the reproducer, 67x45 with 7-row strips, checked against
 * exact pixel values.  Before the fix, factor 2 row 3 held source row 7
 * rather than 6, and factor 4 row 11 held a value of source row 39. */
TEST(AddtiffoOverviews, StripCellsSpanStripsExactPixels)
{
    Layout l;
    l.width = 67;
    l.height = 45;
    l.rowsPerStrip = 7;
    const std::string path = "tool_addtiffo_span_exact.tif";
    ASSERT_TRUE(writeInput(path, l));
    ToolResult result = runTool("addtiffo", {path, "2", "4", "8"});
    ASSERT_EQ(result.exitCode, 0) << "stderr:\n" << result.errors;

    TIFF *tif = TIFFOpen(path.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    Samples got;
    ASSERT_TRUE(TIFFSetDirectory(tif, 1));
    ASSERT_TRUE(readSamples(tif, got));
    EXPECT_EQ(got.at(0, 3, 0), sourceValue(0, 6, 0));
    EXPECT_EQ(got.at(5, 22, 0), sourceValue(10, 44, 0));
    ASSERT_TRUE(TIFFSetDirectory(tif, 2));
    ASSERT_TRUE(readSamples(tif, got));
    EXPECT_EQ(got.height, 12u);
    EXPECT_EQ(got.at(0, 11, 0), sourceValue(0, 44, 0));
    EXPECT_EQ(got.at(16, 11, 0), sourceValue(64, 44, 0));
    ASSERT_TRUE(TIFFSetDirectory(tif, 3));
    ASSERT_TRUE(readSamples(tif, got));
    EXPECT_EQ(got.at(8, 5, 0), sourceValue(64, 40, 0));
    TIFFClose(tif);
    std::remove(path.c_str());
}

TEST(AddtiffoOverviews, StripCellsSpanStripsAverage)
{
    Layout l;
    l.width = 67;
    l.height = 45;
    l.rowsPerStrip = 7;
    expectOverviews("strip_span_avg", l, {2, 4, 8}, Resampling::average);
}

TEST(AddtiffoOverviews, StripCellsSpanStripsRgbSeparate)
{
    Layout l;
    l.width = 67;
    l.height = 45;
    l.rowsPerStrip = 7;
    l.spp = 3;
    l.planar = PLANARCONFIG_SEPARATE;
    expectOverviews("strip_span_rgb_sep", l, {3, 5});
    expectOverviews("strip_span_rgb_sep_avg", l, {3, 5}, Resampling::average);
}

TEST(AddtiffoOverviews, StripFactorLargerThanStrip)
{
    /* Cells taller than a strip, and a factor larger than the image. */
    Layout l;
    l.width = 37;
    l.height = 29;
    l.rowsPerStrip = 3;
    expectOverviews("strip_tall_cells", l, {5, 16, 64});
    expectOverviews("strip_tall_cells_avg", l, {5, 16, 64},
                    Resampling::average);
}

TEST(AddtiffoOverviews, StripSingleStrip)
{
    Layout l;
    l.rowsPerStrip = l.height;
    expectOverviews("strip_single", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, TiledGray)
{
    Layout l;
    l.tiled = true;
    expectOverviews("tiled_gray", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, TiledGrayOddSize)
{
    Layout l;
    l.tiled = true;
    l.width = 75;
    l.height = 53;
    expectOverviews("tiled_gray_odd", l, {2, 4, 8});
}

/* Issue #1054: with factors that do not divide the 16x16 tile size, cells
 * span tiles horizontally and vertically. */
TEST(AddtiffoOverviews, TiledCellsSpanTiles)
{
    Layout l;
    l.tiled = true;
    l.width = 75;
    l.height = 53;
    expectOverviews("tiled_span", l, {3, 5, 6, 24});
    expectOverviews("tiled_span_avg", l, {3, 5, 6, 24}, Resampling::average);
}

TEST(AddtiffoOverviews, TiledCellsSpanTilesRgb)
{
    Layout l;
    l.tiled = true;
    l.width = 75;
    l.height = 53;
    l.spp = 3;
    expectOverviews("tiled_span_rgb", l, {3, 5});
    expectOverviews("tiled_span_rgb_avg", l, {3, 5}, Resampling::average);
    l.planar = PLANARCONFIG_SEPARATE;
    expectOverviews("tiled_span_rgb_sep", l, {3, 5});
}

TEST(AddtiffoOverviews, StripRgbContig)
{
    Layout l;
    l.spp = 3;
    expectOverviews("strip_rgb", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, StripRgbSeparate)
{
    Layout l;
    l.spp = 3;
    l.planar = PLANARCONFIG_SEPARATE;
    expectOverviews("strip_rgb_sep", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, TiledRgbContig)
{
    Layout l;
    l.spp = 3;
    l.tiled = true;
    expectOverviews("tiled_rgb", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, TiledRgbSeparate)
{
    Layout l;
    l.spp = 3;
    l.planar = PLANARCONFIG_SEPARATE;
    l.tiled = true;
    expectOverviews("tiled_rgb_sep", l, {2, 4, 8});
}

TEST(AddtiffoOverviews, DefaultFactors)
{
    /* With no factors given, addtiffo builds 2, 4, 8 and 16. */
    const std::string path = "tool_addtiffo_default.tif";
    Layout l;
    ASSERT_TRUE(writeInput(path, l));

    ToolResult result = runTool("addtiffo", {path});
    EXPECT_EQ(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_TRUE(hasOverviews(path, l, {2, 4, 8, 16}));

    std::remove(path.c_str());
}

/* Issue #1054: -subifd is accepted, but overviews are still appended to
 * the main IFD chain, and addtiffo says so. */
TEST(AddtiffoOverviews, SubifdIsIgnoredWithWarning)
{
    const std::string path = "tool_addtiffo_subifd.tif";
    Layout l;
    ASSERT_TRUE(writeInput(path, l));

    ToolResult result = runTool("addtiffo", {"-subifd", path, "2", "4"});
    EXPECT_EQ(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_NE(result.errors.find("-subifd is not supported"), std::string::npos)
        << "stderr:\n"
        << result.errors;
    EXPECT_TRUE(hasOverviews(path, l, {2, 4}));

    std::remove(path.c_str());
}

TEST(AddtiffoOverviews, AverageResampling)
{
    /* Averaging over cells of identical pixels must reproduce them: use
     * an image of uniform 8x8 cells, which every factor up to 8 tiles
     * exactly, and compare against the nearest-resampled values. */
    const std::string path = "tool_addtiffo_average.tif";
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr);
    const uint32_t w = 64;
    const uint32_t h = 48;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, w);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, h);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 8);
    std::vector<unsigned char> row(w);
    for (uint32_t y = 0; y < h; y++)
    {
        for (uint32_t x = 0; x < w; x++)
        {
            row[x] = static_cast<unsigned char>((x / 8) * 20 + (y / 8) * 15);
        }
        ASSERT_GE(TIFFWriteScanline(tif, row.data(), y, 0), 0);
    }
    TIFFClose(tif);

    ToolResult result =
        runTool("addtiffo", {"-r", "average", path, "2", "4", "8"});
    EXPECT_EQ(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_EQ(directoryCount(path), 4u);

    tif = TIFFOpen(path.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    const uint32_t factors[] = {2, 4, 8};
    for (tdir_t d = 1; d <= 3; d++)
    {
        const uint32_t f = factors[d - 1];
        ASSERT_TRUE(TIFFSetDirectory(tif, d));
        Samples got;
        ASSERT_TRUE(readSamples(tif, got));
        ASSERT_EQ(got.width, w / f);
        ASSERT_EQ(got.height, h / f);
        for (uint32_t y = 0; y < got.height; y++)
        {
            for (uint32_t x = 0; x < got.width; x++)
            {
                const unsigned want = (x * f / 8) * 20 + (y * f / 8) * 15;
                ASSERT_EQ(got.at(x, y, 0), want)
                    << "factor " << f << " at (" << x << "," << y << ")";
            }
        }
    }
    TIFFClose(tif);
    std::remove(path.c_str());
}

TEST(AddtiffoErrors, NoArguments)
{
    ToolResult result = runTool("addtiffo", {});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.output.find("Usage"), std::string::npos) << "stdout:\n"
                                                              << result.output;
}

TEST(AddtiffoErrors, MissingFile)
{
    ToolResult result =
        runTool("addtiffo", {"tool_addtiffo_does_not_exist.tif", "2"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
}

TEST(AddtiffoErrors, NotATiffFile)
{
    const std::string path = "tool_addtiffo_not_tiff.tif";
    {
        std::FILE *fp = std::fopen(path.c_str(), "wb");
        ASSERT_NE(fp, nullptr);
        std::fputs("this is not a TIFF file\n", fp);
        std::fclose(fp);
    }
    ToolResult result = runTool("addtiffo", {path, "2"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    std::remove(path.c_str());
}

/* Invalid arguments must be refused before the file is modified. */
void expectRefused(const char *name, const std::vector<std::string> &before,
                   const std::vector<std::string> &after)
{
    const std::string path = std::string("tool_addtiffo_") + name + ".tif";
    Layout l;
    ASSERT_TRUE(writeInput(path, l));
    std::vector<std::string> args = before;
    args.push_back(path);
    args.insert(args.end(), after.begin(), after.end());

    ToolResult result = runTool("addtiffo", args);
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_EQ(directoryCount(path), 1u);

    std::remove(path.c_str());
}

TEST(AddtiffoErrors, UnknownOption) { expectRefused("badopt", {"-x"}, {"2"}); }

/* Issue #1054: options with nothing after them read past the end of argv
 * (a crash, or an environment string used as the file name). */
void expectArgvRefused(const std::vector<std::string> &args)
{
    ToolResult result = runTool("addtiffo", args);
    EXPECT_NE(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_EQ(result.errors.find("TIFFOpen"), std::string::npos)
        << "stderr:\n"
        << result.errors;
}

TEST(AddtiffoErrors, SubifdWithoutFile) { expectArgvRefused({"-subifd"}); }

TEST(AddtiffoErrors, ResamplingWithoutMethod) { expectArgvRefused({"-r"}); }

TEST(AddtiffoErrors, ResamplingWithoutFile)
{
    expectArgvRefused({"-r", "nearest"});
}

TEST(AddtiffoErrors, SubifdAndResamplingWithoutFile)
{
    expectArgvRefused({"-subifd", "-r", "average"});
}

TEST(AddtiffoErrors, ZeroFactor) { expectRefused("zero", {}, {"2", "0"}); }

TEST(AddtiffoErrors, NegativeFactor) { expectRefused("negative", {}, {"-2"}); }

TEST(AddtiffoErrors, NonNumericFactor)
{
    expectRefused("nonnumeric", {}, {"two"});
}

TEST(AddtiffoErrors, FactorTooLarge)
{
    expectRefused("toolarge", {}, {"1025"});
}

TEST(AddtiffoErrors, UnsupportedBitsPerSample)
{
    /* Samples of less than 8 bits are refused by TIFFBuildOverviews(),
     * which must be reported as a failure. */
    const std::string path = "tool_addtiffo_bilevel.tif";
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 16);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 16);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 16);
    std::vector<unsigned char> row(2, 0x5a);
    for (uint32_t y = 0; y < 16; y++)
    {
        ASSERT_GE(TIFFWriteScanline(tif, row.data(), y, 0), 0);
    }
    TIFFClose(tif);

    ToolResult result = runTool("addtiffo", {path, "2"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.errors.find("not supported"), std::string::npos)
        << "stderr:\n"
        << result.errors;

    std::remove(path.c_str());
}

/* Write a 32x32 8-bit grey image of four 8-row strips, or four 16x16
 * tiles, whose third block's offset points past the end of the file, so
 * that reading it fails part way through the image. */
bool writeTruncatedInput(const std::string &path, bool tiled)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint32_t blockBytes = tiled ? 16 * 16 : 32 * 8;
    std::vector<unsigned char> block(blockBytes, 0x40);
    std::vector<uint32_t> offsets;
    for (int i = 0; i < 4; i++)
    {
        offsets.push_back(
            static_cast<uint32_t>(raw.addData(block.data(), block.size())));
    }
    offsets[2] = 0x7ff00000;
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {32}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {32}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryShort(TIFFTAG_PLANARCONFIG, {PLANARCONFIG_CONTIG}),
    };
    if (tiled)
    {
        entries.push_back(raw.entryLong(TIFFTAG_TILEWIDTH, {16}));
        entries.push_back(raw.entryLong(TIFFTAG_TILELENGTH, {16}));
        entries.push_back(
            raw.entryLong(TIFFTAG_TILEOFFSETS,
                          {offsets[0], offsets[1], offsets[2], offsets[3]}));
        entries.push_back(
            raw.entryLong(TIFFTAG_TILEBYTECOUNTS,
                          {blockBytes, blockBytes, blockBytes, blockBytes}));
    }
    else
    {
        entries.push_back(raw.entryLong(TIFFTAG_ROWSPERSTRIP, {8}));
        entries.push_back(
            raw.entryLong(TIFFTAG_STRIPOFFSETS,
                          {offsets[0], offsets[1], offsets[2], offsets[3]}));
        entries.push_back(
            raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                          {blockBytes, blockBytes, blockBytes, blockBytes}));
    }
    raw.addIfd(entries);

    std::FILE *fp = std::fopen(path.c_str(), "wb");
    if (fp == nullptr)
    {
        return false;
    }
    const std::vector<uint8_t> &bytes = raw.bytes();
    const bool ok =
        std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size();
    return std::fclose(fp) == 0 && ok;
}

/* A block that fails to read must stop addtiffo with a non-zero exit
 * status, rather than building the overviews from stale buffer
 * contents. */
void expectReadFailure(const char *name, bool tiled)
{
    const std::string path = std::string("tool_addtiffo_") + name + ".tif";
    ASSERT_TRUE(writeTruncatedInput(path, tiled));

    ToolResult result = runTool("addtiffo", {path, "2", "4"});
    EXPECT_NE(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_NE(result.errors.find("Read error"), std::string::npos)
        << "stderr:\n"
        << result.errors;

    std::remove(path.c_str());
}

TEST(AddtiffoErrors, StripReadFailure)
{
    expectReadFailure("bad_strip", false);
}

TEST(AddtiffoErrors, TileReadFailure) { expectReadFailure("bad_tile", true); }

} /* namespace */
