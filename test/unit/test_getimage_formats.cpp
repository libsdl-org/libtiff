/*
 * Black-box tests for the photometric interpretations and sample layouts
 * handled by the RGBA image interface (tif_getimage.c): YCbCr (every
 * subsampling with a dedicated put routine, and one without), CIELab,
 * LogLuv and LogL (via the SGILog codec), Separated (CMYK), min-is-white
 * and sub-byte greyscale, separate-planar layouts, and the ExtraSamples
 * alpha variants.  The basic RGB/greyscale/palette layouts, 16-bit
 * scaling and the strip/tile entry points are covered by test_rgba.cpp;
 * the raw conversion mathematics by test_color.cpp.  This suite pins the
 * conversions as seen *through* TIFFReadRGBAImage.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be
 * preferable.
 *
 * Uncompressed subsampled YCbCr files cannot be produced by the library's
 * writer, so they are hand-assembled with RawTiff: the data is stored in
 * subsampling blocks of SubsamplingHor x SubsamplingVer Y samples
 * followed by one Cb and one Cr sample.  The expected RGB triples reuse
 * the exact fixed-point values pinned in test_color.cpp, which hold here
 * because the get path initialises the conversion from the same
 * YCbCrCoefficients/ReferenceBlackWhite tags (or their defaults).
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle
 * is opened with an ErrorCapture so that no diagnostic reaches stderr.
 * No Orientation tag is written, so rasters are bottom-up (the
 * TIFFReadRGBAImage default): image row r is raster row height-1-r.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"
#include <cstdlib>

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* The emsg buffer size in the TIFFRGBAImageOK/Begin prototypes. */
constexpr size_t kEmsgSize = 1024;

/* The value raster entries hold before a read. */
constexpr uint32_t kPoison = 0xDEADBEEFu;

constexpr uint32_t divRoundUp(uint32_t a, uint32_t b)
{
    return (a + b - 1) / b;
}

struct Rgba
{
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

/* Compare one packed raster entry with the expected components. */
::testing::AssertionResult isPixel(uint32_t v, const Rgba &e)
{
    const unsigned r = TIFFGetR(v);
    const unsigned g = TIFFGetG(v);
    const unsigned b = TIFFGetB(v);
    const unsigned a = TIFFGetA(v);
    if (r == e.r && g == e.g && b == e.b && a == e.a)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "got (" << r << ", " << g << ", " << b << ", " << a
           << "), expected (" << unsigned{e.r} << ", " << unsigned{e.g} << ", "
           << unsigned{e.b} << ", " << unsigned{e.a} << ")";
}

/* The raster entry of image pixel (row, col) in the bottom-up layout. */
uint32_t rasterAt(const std::vector<uint32_t> &raster, uint32_t width,
                  uint32_t height, uint32_t row, uint32_t col)
{
    return raster[(size_t)(height - 1 - row) * width + col];
}

/* ===================================================================
 * Writing test images with the ordinary writer
 * =================================================================== */

struct Spec
{
    uint32_t width;
    uint32_t length;
    uint16_t spp;
    uint16_t bps;
    uint16_t photometric;
    uint32_t rowsPerStrip; /* 0 means one strip of all rows */
    uint16_t planarconfig = PLANARCONFIG_CONTIG;
    std::vector<uint16_t> extra{}; /* ExtraSamples values */
    std::optional<uint16_t> inkset{};
};

void setTags(TIFF *tif, const Spec &s)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, s.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, s.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, s.spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, s.bps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, s.photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, s.planarconfig), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
    const uint32_t rps = s.rowsPerStrip != 0 ? s.rowsPerStrip : s.length;
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rps), 1);
    if (!s.extra.empty())
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_EXTRASAMPLES,
                               static_cast<uint16_t>(s.extra.size()),
                               s.extra.data()),
                  1);
    }
    if (s.inkset)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_INKSET, *s.inkset), 1);
    }
}

/* Write a contiguous stripped image from its packed scanlines. */
void writeContigStrips(MemoryTiff &mt, const Spec &s,
                       const std::vector<uint8_t> &bytes)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), s));
    const size_t scanline = (size_t{s.width} * s.spp * s.bps + 7) / 8;
    const uint32_t rps = s.rowsPerStrip != 0 ? s.rowsPerStrip : s.length;
    const uint32_t nstrips = divRoundUp(s.length, rps);
    ASSERT_EQ(bytes.size(), scanline * s.length);
    for (uint32_t strip = 0; strip < nstrips; strip++)
    {
        const uint32_t row0 = strip * rps;
        const uint32_t rows = std::min(rps, s.length - row0);
        std::vector<uint8_t> buf(
            bytes.begin() + static_cast<std::ptrdiff_t>(row0 * scanline),
            bytes.begin() +
                static_cast<std::ptrdiff_t>((row0 + rows) * scanline));
        const tmsize_t size = static_cast<tmsize_t>(buf.size());
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), strip, buf.data(), size),
                  size)
            << "strip " << strip;
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Write a separate-planar stripped image.  The data is given plane-major:
 * all scanlines of sample 0, then of sample 1, and so on.
 */
void writeSeparateStrips(MemoryTiff &mt, const Spec &s,
                         const std::vector<uint8_t> &planes)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    Spec sep = s;
    sep.planarconfig = PLANARCONFIG_SEPARATE;
    ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), sep));
    const size_t scanline = (size_t{s.width} * s.bps + 7) / 8;
    const size_t planeBytes = scanline * s.length;
    const uint32_t rps = s.rowsPerStrip != 0 ? s.rowsPerStrip : s.length;
    const uint32_t stripsPerPlane = divRoundUp(s.length, rps);
    ASSERT_EQ(planes.size(), planeBytes * s.spp);
    for (uint16_t sample = 0; sample < s.spp; sample++)
    {
        for (uint32_t strip = 0; strip < stripsPerPlane; strip++)
        {
            const uint32_t row0 = strip * rps;
            const uint32_t rows = std::min(rps, s.length - row0);
            std::vector<uint8_t> buf(
                planes.begin() + static_cast<std::ptrdiff_t>(
                                     sample * planeBytes + row0 * scanline),
                planes.begin() +
                    static_cast<std::ptrdiff_t>(sample * planeBytes +
                                                (row0 + rows) * scanline));
            const tmsize_t size = static_cast<tmsize_t>(buf.size());
            ASSERT_EQ(TIFFWriteEncodedStrip(
                          tif.get(), TIFFComputeStrip(tif.get(), row0, sample),
                          buf.data(), size),
                      size)
                << "sample " << sample << " strip " << strip;
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * YCbCr files (hand-assembled: the writer cannot produce them)
 * =================================================================== */

/* One image pixel of a YCbCr test plan: its stored samples (the chroma
 * is that of the pixel's subsampling block) and the exact RGBA quad the
 * get path must produce for it. */
struct YCbCrPixel
{
    uint8_t y;
    uint8_t cb;
    uint8_t cr;
    Rgba rgb;
};

using YCbCrPlan = std::function<YCbCrPixel(uint32_t row, uint32_t col)>;

/* Exact outputs of the default (full-range CCIR 601-1) conversion, as
 * pinned in test_color.cpp (YCbCrDefault.SaturatedColours). */
constexpr YCbCrPixel kRed601 = {81, 90, 240, {238, 14, 14, 255}};
constexpr YCbCrPixel kGreen601 = {145, 54, 34, {13, 238, 14, 255}};
constexpr YCbCrPixel kBlue601 = {41, 240, 110, {16, 15, 239, 255}};

/* A distinct Y code per pixel; with neutral chroma and the full-range
 * default ReferenceBlackWhite the conversion is the identity, so the
 * raster pins the exact placement of every luma sample. */
uint8_t neutralY(uint32_t row, uint32_t col)
{
    return static_cast<uint8_t>((row * 53u + col * 19u + 31u) & 0xFFu);
}

YCbCrPixel neutralPixel(uint8_t y) { return {y, 128, 128, {y, y, y, 255}}; }

/*
 * The standard plan used by the subsampling tests, in units of
 * subsampling blocks: block columns 0 and 1 are neutral chroma with a
 * distinct Y per pixel, block column 2 alternates the saturated red and
 * green codes by block row, block column 3 is the blue code, and any
 * further block column is neutral again.
 */
YCbCrPlan standardPlan(uint16_t hor, uint16_t ver)
{
    return [hor, ver](uint32_t row, uint32_t col) -> YCbCrPixel
    {
        const uint32_t bc = col / hor;
        const uint32_t br = row / ver;
        if (bc == 2)
        {
            return (br % 2) ? kGreen601 : kRed601;
        }
        if (bc == 3)
        {
            return kBlue601;
        }
        return neutralPixel(neutralY(row, col));
    };
}

/*
 * The bytes of one subsampling block whose top-left pixel is at
 * (rowBase, colBase): hor x ver Y samples in row-major order (positions
 * outside the image hold padding), then Cb and Cr taken from the plan's
 * top-left in-image pixel of the block.
 */
void appendBlock(std::vector<uint8_t> &out, const YCbCrPlan &plan, uint32_t w,
                 uint32_t h, uint16_t hor, uint16_t ver, uint32_t rowBase,
                 uint32_t colBase)
{
    for (uint16_t j = 0; j < ver; j++)
    {
        for (uint16_t i = 0; i < hor; i++)
        {
            const uint32_t r = rowBase + j;
            const uint32_t c = colBase + i;
            out.push_back(r < h && c < w ? plan(r, c).y : uint8_t{0});
        }
    }
    if (rowBase < h && colBase < w)
    {
        const YCbCrPixel p = plan(rowBase, colBase);
        out.push_back(p.cb);
        out.push_back(p.cr);
    }
    else
    {
        /* Block entirely outside the image (tile padding). */
        out.push_back(128);
        out.push_back(128);
    }
}

/* The bytes of one strip of `rows` rows starting at image row row0. */
std::vector<uint8_t> ycbcrStripBytes(const YCbCrPlan &plan, uint32_t w,
                                     uint32_t h, uint16_t hor, uint16_t ver,
                                     uint32_t row0, uint32_t rows)
{
    std::vector<uint8_t> out;
    const uint32_t blocksAcross = divRoundUp(w, hor);
    for (uint32_t br = row0 / ver; br < divRoundUp(row0 + rows, ver); br++)
    {
        for (uint32_t bc = 0; bc < blocksAcross; bc++)
        {
            appendBlock(out, plan, w, h, hor, ver, br * ver, bc * hor);
        }
    }
    return out;
}

/* The bytes of a single tile of tw x th pixels anchored at (0, 0). */
std::vector<uint8_t> ycbcrTileBytes(const YCbCrPlan &plan, uint32_t w,
                                    uint32_t h, uint16_t hor, uint16_t ver,
                                    uint32_t tw, uint32_t th)
{
    std::vector<uint8_t> out;
    for (uint32_t br = 0; br < th / ver; br++)
    {
        for (uint32_t bc = 0; bc < tw / hor; bc++)
        {
            appendBlock(out, plan, w, h, hor, ver, br * ver, bc * hor);
        }
    }
    return out;
}

/* A RATIONAL-array entry, encoded for a little-endian classic file. */
RawTiff::Entry rationalsLE(uint16_t tag,
                           std::initializer_list<uint32_t> numDenPairs)
{
    std::vector<uint8_t> bytes;
    for (uint32_t v : numDenPairs)
    {
        for (int i = 0; i < 4; i++)
        {
            bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
        }
    }
    return RawTiff::entryRaw(tag, TIFF_RATIONAL, numDenPairs.size() / 2,
                             std::move(bytes));
}

/*
 * Assemble an uncompressed contiguous YCbCr file: little-endian classic,
 * strips of rowsPerStrip rows (a multiple of the vertical subsampling),
 * with any extra IFD entries appended (sorted by RawTiff).
 */
void buildYCbCrStripFile(MemoryTiff &mt, const YCbCrPlan &plan, uint32_t w,
                         uint32_t h, uint16_t hor, uint16_t ver,
                         uint32_t rowsPerStrip,
                         std::vector<RawTiff::Entry> extraEntries = {})
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint32_t nstrips = divRoundUp(h, rowsPerStrip);
    std::vector<uint32_t> offsets;
    std::vector<uint32_t> counts;
    for (uint32_t s = 0; s < nstrips; s++)
    {
        const uint32_t row0 = s * rowsPerStrip;
        const uint32_t rows = std::min(rowsPerStrip, h - row0);
        const std::vector<uint8_t> bytes =
            ycbcrStripBytes(plan, w, h, hor, ver, row0, rows);
        offsets.push_back(
            static_cast<uint32_t>(raw.addData(bytes.data(), bytes.size())));
        counts.push_back(static_cast<uint32_t>(bytes.size()));
    }
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {w}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {h}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_YCBCR}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {3}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryShort(TIFFTAG_PLANARCONFIG, {PLANARCONFIG_CONTIG}),
        raw.entryShort(TIFFTAG_YCBCRSUBSAMPLING, {hor, ver}),
    };
    {
        RawTiff::Entry so{TIFFTAG_STRIPOFFSETS, TIFF_LONG, nstrips, {}};
        RawTiff::Entry sc{TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG, nstrips, {}};
        for (uint32_t s = 0; s < nstrips; s++)
        {
            for (int i = 0; i < 4; i++)
            {
                so.value.push_back(static_cast<uint8_t>(offsets[s] >> (8 * i)));
                sc.value.push_back(static_cast<uint8_t>(counts[s] >> (8 * i)));
            }
        }
        entries.push_back(std::move(so));
        entries.push_back(std::move(sc));
    }
    for (auto &e : extraEntries)
    {
        entries.push_back(std::move(e));
    }
    raw.addIfd(std::move(entries));
    mt.data() = raw.bytes();
}

/* Read the whole image and require every pixel to match the plan. */
void expectWholeImageMatchesPlan(MemoryTiff &mt, const YCbCrPlan &plan,
                                 uint32_t w, uint32_t h)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    for (uint32_t row = 0; row < h; row++)
    {
        for (uint32_t col = 0; col < w; col++)
        {
            EXPECT_TRUE(
                isPixel(rasterAt(raster, w, h, row, col), plan(row, col).rgb))
                << "image row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * YCbCr through TIFFReadRGBAImage
 * =================================================================== */

struct Subsampling
{
    const char *name;
    uint16_t hor;
    uint16_t ver;
};

class YCbCrSubsampled : public ::testing::TestWithParam<Subsampling>
{
};

/*
 * Every subsampling with a dedicated put routine in tif_getimage.c
 * (putcontig8bitYCbCrXYtile for 44, 42, 41, 22, 21, 12 and 11).  The
 * width is several complete blocks plus one extra pixel column, so that
 * the partial final block exercises each routine's edge handling, and
 * the two block rows are split across two strips of one block row each.
 *
 * The block count is chosen so that the strip's size in bytes is a
 * multiple of the vertical subsampling; strips without that property
 * used to lose their tail on reading (upstream #945, fixed by
 * 51cae3ff1) and are covered by OddSizedStripReadsCompletely below.
 */
TEST_P(YCbCrSubsampled, ReadRGBAImagePinsConversionAndLayout)
{
    const Subsampling &p = GetParam();
    uint32_t blocks = 5; /* four complete blocks plus one partial block */
    while ((blocks * (uint32_t{p.hor} * p.ver + 2u)) % p.ver != 0)
    {
        blocks++;
    }
    const uint32_t w = (blocks - 1u) * p.hor + 1u;
    const uint32_t h = 2u * p.ver;
    const YCbCrPlan plan = standardPlan(p.hor, p.ver);
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        buildYCbCrStripFile(mt, plan, w, h, p.hor, p.ver, p.ver));
    ASSERT_NO_FATAL_FAILURE(expectWholeImageMatchesPlan(mt, plan, w, h));
}

INSTANTIATE_TEST_SUITE_P(
    AllDedicatedPutRoutines, YCbCrSubsampled,
    ::testing::Values(Subsampling{"S11", 1, 1}, Subsampling{"S21", 2, 1},
                      Subsampling{"S22", 2, 2}, Subsampling{"S41", 4, 1},
                      Subsampling{"S42", 4, 2}, Subsampling{"S44", 4, 4},
                      Subsampling{"S12", 1, 2}),
    [](const ::testing::TestParamInfo<Subsampling> &info)
    { return std::string(info.param.name); });

/*
 * Regression coverage for the packed-YCbCr strip read size (upstream
 * issue #945, fixed by commit 51cae3ff1): for subsampled YCbCr,
 * TIFFScanlineSize64 (tif_strip.c) is the sampling-row size divided by
 * the vertical subsampling with truncation -- a 4x4 image 17 pixels
 * wide has 5 blocks of 18 bytes per sampling row (90 bytes) and a
 * 22-byte "scanline" -- and gtStripContig used to size its strip read
 * as rows * scanline (88 bytes), silently dropping the final block's
 * chroma.  It now sizes the read with TIFFVStripSize, so the whole
 * strip is read and every pixel of the partial final block converts
 * with its stored chroma.
 */
TEST(YCbCrFormats, OddSizedStripReadsCompletely)
{
    const uint16_t hor = 4, ver = 4;
    const uint32_t w = 17, h = 8; /* 5 blocks x 18 bytes: 90 % 4 != 0 */
    const YCbCrPlan plan = standardPlan(hor, ver);
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(buildYCbCrStripFile(mt, plan, w, h, hor, ver, ver));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    for (uint32_t row = 0; row < h; row++)
    {
        for (uint32_t col = 0; col < w; col++)
        {
            EXPECT_TRUE(
                isPixel(rasterAt(raster, w, h, row, col), plan(row, col).rgb))
                << "image row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    /* TIFFReadEncodedStrip agrees: all 90 bytes, chroma included. */
    std::vector<uint8_t> strip(90);
    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, strip.data(), 90), 90);
    const std::vector<uint8_t> written =
        ycbcrStripBytes(plan, w, h, hor, ver, 0, ver);
    EXPECT_EQ(strip, written);
}

/*
 * A subsampling without a dedicated put routine.  (2, 4) is accepted by
 * the size computations (both factors are in {1, 2, 4}) but has no entry
 * in the contiguous put routine table, and there is no generic fallback
 * routine.
 *
 * Regression test for #1029: TIFFRGBAImageOK used to answer 1 for this
 * image (its YCbCr case checked nothing) while TIFFRGBAImageBegin failed.
 * Both now reject it with the same specific message, and
 * TIFFReadRGBAImage reports that message without writing the raster.
 */
TEST(YCbCrFormats, UnsupportedSubsamplingRejectedByOkAndBegin)
{
    const uint16_t hor = 2, ver = 4;
    const uint32_t w = 4, h = 4;
    const YCbCrPlan plan = standardPlan(hor, ver);
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(buildYCbCrStripFile(mt, plan, w, h, hor, ver, h));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    const char *const kMsg = "Sorry, can not handle YCbCr image with "
                             "subsampling (2,4) and Planarconfiguration=1";
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
    EXPECT_STREQ(emsg, kMsg);

    char bmsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    EXPECT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, bmsg), 0);
    EXPECT_STREQ(bmsg, kMsg);
    EXPECT_TRUE(cap.errors().empty());

    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 0), 0);
    EXPECT_EQ(raster, std::vector<uint32_t>(size_t{w} * h, kPoison));
    ASSERT_EQ(cap.errors().size(), 1u);
    EXPECT_TRUE(isDiag(cap.errors()[0], "memory.tif", {kMsg}));
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Open the image and require TIFFRGBAImageOK, TIFFRGBAImageBegin and
 * TIFFReadRGBAImage to agree on whether it can be read (#1029).  When it
 * cannot, OK and Begin must give the same reason, containing `reason`.
 */
void expectOkAndBeginAgree(MemoryTiff &mt, uint32_t w, uint32_t h,
                           bool supported, const char *reason)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), supported ? 1 : 0) << emsg;

    char bmsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    const int begun = TIFFRGBAImageBegin(&img, tif.get(), 0, bmsg);
    EXPECT_EQ(begun, supported ? 1 : 0) << bmsg;
    if (begun)
    {
        TIFFRGBAImageEnd(&img);
    }
    if (supported)
    {
        EXPECT_STREQ(emsg, "");
        EXPECT_STREQ(bmsg, "");
    }
    else
    {
        EXPECT_STREQ(emsg, bmsg);
        EXPECT_NE(std::strstr(emsg, reason), nullptr) << emsg;
    }

    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1),
              supported ? 1 : 0);
    if (supported)
    {
        EXPECT_TRUE(cap.errors().empty());
    }
    else
    {
        EXPECT_EQ(raster, std::vector<uint32_t>(size_t{w} * h, kPoison));
        ASSERT_EQ(cap.errors().size(), 1u);
        EXPECT_TRUE(isDiag(cap.errors()[0], "memory.tif", {reason}));
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Every pair of subsampling factors in {1, 2, 4} on contiguous data.  The
 * pairs with a put routine (all except those whose vertical factor exceeds
 * the horizontal one, other than (1, 2)) are accepted and read; (1, 4) and
 * (2, 4) are rejected by both OK and Begin.
 */
TEST(YCbCrFormats, OkAndBeginAgreeOnContigSubsampling)
{
    for (uint16_t hor : {uint16_t{1}, uint16_t{2}, uint16_t{4}})
    {
        for (uint16_t ver : {uint16_t{1}, uint16_t{2}, uint16_t{4}})
        {
            SCOPED_TRACE(testing::Message() << hor << "x" << ver);
            const bool supported = !(ver == 4 && hor < 4);
            const uint32_t w = 8, h = 8;
            const YCbCrPlan plan = standardPlan(hor, ver);
            MemoryTiff mt;
            ASSERT_NO_FATAL_FAILURE(
                buildYCbCrStripFile(mt, plan, w, h, hor, ver, h));
            ASSERT_NO_FATAL_FAILURE(expectOkAndBeginAgree(
                mt, w, h, supported, "can not handle YCbCr image"));
            if (supported)
            {
                ASSERT_NO_FATAL_FAILURE(
                    expectWholeImageMatchesPlan(mt, plan, w, h));
            }
        }
    }
}

/*
 * A supported contiguous subsampling on an image smaller than one block in
 * either direction is rejected by both OK and Begin (the put routines
 * assume at least one whole block); images at least one block in size are
 * accepted.
 */
TEST(YCbCrFormats, OkAndBeginAgreeOnImageSmallerThanBlock)
{
    struct Case
    {
        uint16_t hor;
        uint16_t ver;
    };
    for (const Case &c : {Case{4, 4}, Case{4, 2}, Case{4, 1}, Case{2, 2},
                          Case{2, 1}, Case{1, 2}, Case{1, 1}})
    {
        for (uint32_t w = 1; w <= 4; w++)
        {
            for (uint32_t h = 1; h <= 4; h++)
            {
                SCOPED_TRACE(testing::Message() << c.hor << "x" << c.ver
                                                << " on " << w << "x" << h);
                const bool supported = w >= c.hor && h >= c.ver;
                const YCbCrPlan plan = standardPlan(c.hor, c.ver);
                MemoryTiff mt;
                ASSERT_NO_FATAL_FAILURE(
                    buildYCbCrStripFile(mt, plan, w, h, c.hor, c.ver, h));
                ASSERT_NO_FATAL_FAILURE(expectOkAndBeginAgree(
                    mt, w, h, supported, "incompatible with image size"));
            }
        }
    }
}

/*
 * Write a separate-planar 8-bit YCbCr image of zero samples with the given
 * subsampling tag, through the ordinary writer.
 */
void writeSeparateYCbCr(MemoryTiff &mt, uint32_t w, uint32_t h, uint16_t hor,
                        uint16_t ver)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setTags(tif.get(),
                Spec{w, h, 3, 8, PHOTOMETRIC_YCBCR, 0, PLANARCONFIG_SEPARATE}));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, hor, ver), 1);
    const tmsize_t size = TIFFStripSize(tif.get());
    ASSERT_GT(size, 0);
    std::vector<uint8_t> zeros(static_cast<size_t>(size), 0);
    for (uint32_t strip = 0; strip < TIFFNumberOfStrips(tif.get()); strip++)
    {
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), strip, zeros.data(), size),
                  size)
            << "strip " << strip;
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Separate-planar YCbCr has a put routine only for (1, 1); every other
 * subsampling is rejected by both OK and Begin.
 */
TEST(YCbCrFormats, OkAndBeginAgreeOnSeparateSubsampling)
{
    for (uint16_t hor : {uint16_t{1}, uint16_t{2}, uint16_t{4}})
    {
        for (uint16_t ver : {uint16_t{1}, uint16_t{2}, uint16_t{4}})
        {
            SCOPED_TRACE(testing::Message() << hor << "x" << ver);
            const bool supported = hor == 1 && ver == 1;
            const uint32_t w = 8, h = 8;
            MemoryTiff mt;
            ASSERT_NO_FATAL_FAILURE(writeSeparateYCbCr(mt, w, h, hor, ver));
            ASSERT_NO_FATAL_FAILURE(expectOkAndBeginAgree(
                mt, w, h, supported, "Planarconfiguration=2"));
        }
    }
}

/*
 * YCbCr conversion needs 8-bit samples; other depths are rejected by both
 * OK and Begin.  (Contiguous YCbCr with other than three samples per pixel
 * has no valid strip size, so the library cannot write or read it.)
 */
TEST(YCbCrFormats, OkAndBeginAgreeOnSampleDepth)
{
    for (uint16_t bps : {uint16_t{4}, uint16_t{16}})
    {
        SCOPED_TRACE(testing::Message() << "bps " << bps);
        const uint32_t w = 2, h = 2;
        const Spec spec{w, h, 3, bps, PHOTOMETRIC_YCBCR, 0};
        MemoryTiff mt;
        {
            ErrorCapture cap;
            auto tif = adopt(mt.open("wl", cap.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), spec));
            ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING,
                                   uint16_t{1}, uint16_t{1}),
                      1);
            const tmsize_t size = TIFFStripSize(tif.get());
            ASSERT_GT(size, 0);
            std::vector<uint8_t> zeros(static_cast<size_t>(size), 0);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, zeros.data(), size),
                      size);
        }
        ASSERT_NO_FATAL_FAILURE(
            expectOkAndBeginAgree(mt, w, h, false, "Bits/sample"));
    }
}

/*
 * The get path honours a non-default ReferenceBlackWhite: with the CCIR
 * 601 studio-range {16, 235, 128, 240, 128, 240} the codes map to the
 * exact values pinned in test_color.cpp (YCbCrStudioRange).
 */
TEST(YCbCrFormats, StudioRangeReferenceBlackWhiteIsHonoured)
{
    const uint16_t hor = 2, ver = 2;
    const uint32_t w = 8, h = 4;
    /* One constant block per pinned code: block (row, col) holds... */
    struct Block
    {
        YCbCrPixel px;
    };
    static const YCbCrPixel kBlocks[2][4] = {
        {{16, 128, 128, {0, 0, 0, 255}},
         {235, 128, 128, {255, 255, 255, 255}},
         {126, 128, 128, {128, 128, 128, 255}},
         {81, 90, 240, {253, 0, 0, 255}}},
        {{145, 54, 34, {1, 254, 3, 255}},
         {41, 240, 110, {1, 0, 254, 255}},
         {16, 128, 128, {0, 0, 0, 255}},
         {235, 128, 128, {255, 255, 255, 255}}},
    };
    const YCbCrPlan plan = [](uint32_t row, uint32_t col)
    { return kBlocks[row / 2][col / 2]; };
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(buildYCbCrStripFile(
        mt, plan, w, h, hor, ver, ver,
        {rationalsLE(TIFFTAG_REFERENCEBLACKWHITE,
                     {16, 1, 235, 1, 128, 1, 240, 1, 128, 1, 240, 1})}));
    ASSERT_NO_FATAL_FAILURE(expectWholeImageMatchesPlan(mt, plan, w, h));
}

/*
 * The tile path agrees with the strip path for 2x2-subsampled YCbCr.
 * The tile is 64x32 so that its size (3072 bytes) is a multiple of 1024;
 * a smaller uncompressed tile cannot be read at all through the RGBA
 * interface (see ReadRGBATile.UncompressedTileSizeQuirk in test_rgba.cpp).
 */
TEST(YCbCrFormats, TiledImageMatchesStrippedImage)
{
    const uint16_t hor = 2, ver = 2;
    const uint32_t w = 8, h = 4;
    const uint32_t tw = 64, th = 32;
    const YCbCrPlan plan = standardPlan(hor, ver);

    MemoryTiff tiled;
    {
        RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
        const std::vector<uint8_t> tile =
            ycbcrTileBytes(plan, w, h, hor, ver, tw, th);
        ASSERT_EQ(tile.size(), size_t{tw / hor} * (th / ver) * (hor * ver + 2));
        const uint32_t off =
            static_cast<uint32_t>(raw.addData(tile.data(), tile.size()));
        raw.addIfd({
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {w}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {h}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8}),
            raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_YCBCR}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {3}),
            raw.entryShort(TIFFTAG_PLANARCONFIG, {PLANARCONFIG_CONTIG}),
            raw.entryShort(TIFFTAG_YCBCRSUBSAMPLING, {hor, ver}),
            raw.entryLong(TIFFTAG_TILEWIDTH, {tw}),
            raw.entryLong(TIFFTAG_TILELENGTH, {th}),
            raw.entryLong(TIFFTAG_TILEOFFSETS, {off}),
            raw.entryLong(TIFFTAG_TILEBYTECOUNTS,
                          {static_cast<uint32_t>(tile.size())}),
        });
        tiled.data() = raw.bytes();
    }
    ASSERT_NO_FATAL_FAILURE(expectWholeImageMatchesPlan(tiled, plan, w, h));

    MemoryTiff stripped;
    ASSERT_NO_FATAL_FAILURE(
        buildYCbCrStripFile(stripped, plan, w, h, hor, ver, ver));
    std::vector<uint32_t> fromTiles(size_t{w} * h, kPoison);
    std::vector<uint32_t> fromStrips(size_t{w} * h, kPoison);
    for (auto [mt, raster] :
         {std::pair{&tiled, &fromTiles}, std::pair{&stripped, &fromStrips}})
    {
        ErrorCapture cap;
        auto tif = adopt(mt->open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster->data(), 1), 1);
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    EXPECT_EQ(fromTiles, fromStrips);
}

/*
 * Separate-planar YCbCr is supported only without subsampling (the lone
 * putseparate8bitYCbCr11tile case in PickSeparateCase); the file holds a
 * Y plane, a Cb plane and a Cr plane, and converts exactly as the
 * contiguous 1x1 layout does.
 */
TEST(YCbCrFormats, SeparatePlanarNoSubsampling)
{
    const uint32_t w = 4, h = 2;
    const YCbCrPlan plan = standardPlan(1, 1);
    MemoryTiff mt;
    {
        RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
        std::vector<uint8_t> planes[3];
        for (uint32_t r = 0; r < h; r++)
        {
            for (uint32_t c = 0; c < w; c++)
            {
                const YCbCrPixel p = plan(r, c);
                planes[0].push_back(p.y);
                planes[1].push_back(p.cb);
                planes[2].push_back(p.cr);
            }
        }
        uint32_t offsets[3];
        for (int s = 0; s < 3; s++)
        {
            offsets[s] = static_cast<uint32_t>(
                raw.addData(planes[s].data(), planes[s].size()));
        }
        raw.addIfd({
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {w}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {h}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8}),
            raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_YCBCR}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {3}),
            raw.entryLong(TIFFTAG_ROWSPERSTRIP, {h}),
            raw.entryShort(TIFFTAG_PLANARCONFIG, {PLANARCONFIG_SEPARATE}),
            raw.entryShort(TIFFTAG_YCBCRSUBSAMPLING, {1, 1}),
            raw.entryLong(TIFFTAG_STRIPOFFSETS,
                          {offsets[0], offsets[1], offsets[2]}),
            raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {w * h, w * h, w * h}),
        });
        mt.data() = raw.bytes();
    }
    ASSERT_NO_FATAL_FAILURE(expectWholeImageMatchesPlan(mt, plan, w, h));
}

/* ===================================================================
 * CIELab through TIFFReadRGBAImage
 * =================================================================== */

/*
 * The 2x2 8-bit CIELab test image: L is the full 0..255 range of the
 * 8-bit encoding (L* = L / 2.55) and a*, b* are signed bytes.
 */
struct LabPixel
{
    uint8_t L;
    int8_t a;
    int8_t b;
    Rgba rgb; /* pinned current output */
};

/*
 * Expected values pinned from the current implementation.  The get path
 * initialises TIFFCIELabToRGB with the sRGB display description but with
 * the *D50* reference white (the WhitePoint tag default), so even the
 * neutral axis does not come out neutral: Lab white maps to the D50
 * white point pushed through the sRGB (D65) matrix, giving a warm
 * (255, 252, 222), and mid grey (L = 128) gives (133, 123, 107).
 * Surprise: "white" and "grey" CIELab pixels are not R = G = B.
 */
const LabPixel kLabPixels[4] = {
    {255, 0, 0, {255, 252, 222, 255}},   /* L* = 100 (white) */
    {0, 0, 0, {0, 0, 0, 255}},           /* L* = 0 (black) */
    {128, 0, 0, {133, 123, 107, 255}},   /* L* = 50.2 (mid grey) */
    {128, 64, -64, {188, 69, 205, 255}}, /* chromatic: +a*, -b* */
};

std::vector<uint8_t> labBytes()
{
    std::vector<uint8_t> bytes;
    for (const LabPixel &p : kLabPixels)
    {
        bytes.push_back(p.L);
        bytes.push_back(static_cast<uint8_t>(p.a));
        bytes.push_back(static_cast<uint8_t>(p.b));
    }
    return bytes;
}

void expectLabRaster(const std::vector<uint32_t> &raster)
{
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, row, col),
                                kLabPixels[row * 2 + col].rgb))
                << "row " << row << " col " << col;
        }
    }
}

TEST(CIELabFormats, Lab8PinsKnownColours)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        writeContigStrips(mt, {2, 2, 3, 8, PHOTOMETRIC_CIELAB, 0}, labBytes()));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectLabRaster(raster));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The tile path produces the same CIELab conversion as the strip path.
 * (32x32 tiles: 3072 bytes, a multiple of 1024; see the tile size quirk
 * noted above.) */
TEST(CIELabFormats, Lab8TiledMatchesStripped)
{
    constexpr uint32_t tw = 32, th = 32;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 2), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 2), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_CIELAB)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                               static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_NONE)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, tw), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, th), 1);
        std::vector<uint8_t> tile(size_t{tw} * th * 3, 0);
        const std::vector<uint8_t> px = labBytes();
        for (uint32_t row = 0; row < 2; row++)
        {
            std::memcpy(&tile[(size_t{row} * tw) * 3], &px[size_t{row} * 2 * 3],
                        2 * 3);
        }
        const tmsize_t size = static_cast<tmsize_t>(tile.size());
        ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), 0, tile.data(), size), size);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectLabRaster(raster));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * LogLuv and LogL (SGILog codec) through TIFFReadRGBAImage
 * =================================================================== */

constexpr double kLn2 = 0.69314718055994530942;

/* The 16-bit LogL encoding of a luminance (tif_luv.c LogL16fromY,
 * NODITHER) and its decode (LogL16toY). */
int logL16FromY(double Y)
{
    return Y <= 0 ? 0 : static_cast<int>(256.0 * (std::log2(Y) + 64.0));
}

double logL16ToY(int le)
{
    return le == 0 ? 0.0 : std::exp(kLn2 / 256.0 * (le + 0.5) - kLn2 * 64.0);
}

/* The 8-bit grey the codec produces for a decoded luminance
 * (tif_luv.c L16toGry / XYZtoRGB24: 256 * sqrt(Y), clamped). */
int greyFromY(double Y)
{
    return Y <= 0.0 ? 0
                    : (Y >= 1.0 ? 255 : static_cast<int>(256.0 * std::sqrt(Y)));
}

/* The test luminances, in increasing order; 1.0 and above clamp to 255. */
const double kLuminances[8] = {0.0, 1e-6, 0.0625, 0.25, 0.5, 0.95, 1.0, 4.0};

/*
 * LogL (greyscale) through the RGBA interface: TIFFRGBAImageBegin
 * switches the codec to SGILOGDATAFMT_8BIT and reads the image as 8-bit
 * min-is-black data, so every pixel is an exact neutral grey of
 * 256 * sqrt(Y) (clamped), monotone in the luminance.  The decode is
 * deterministic, so the values are pinned within +/-1 for floating-point
 * variation across platforms.
 */
TEST(SGILogFormats, LogLGreysAreNeutralAndMonotone)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        GTEST_SKIP() << "SGILog codec not configured";
    }
    constexpr uint32_t w = 4, h = 2;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, w), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, h), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 16), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_LOGL)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_SGILOG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, h), 1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_16BIT),
            1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SGILOGENCODE,
                               SGILOGENCODE_NODITHER),
                  1);
        for (uint32_t row = 0; row < h; row++)
        {
            int16_t line[w];
            for (uint32_t col = 0; col < w; col++)
            {
                line[col] = static_cast<int16_t>(
                    logL16FromY(kLuminances[row * w + col]));
            }
            ASSERT_EQ(TIFFWriteScanline(tif.get(), line, row, 0), 1);
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    int previous = -1;
    for (uint32_t i = 0; i < w * h; i++)
    {
        const uint32_t v = rasterAt(raster, w, h, i / w, i % w);
        const int r = static_cast<int>(TIFFGetR(v));
        EXPECT_EQ(TIFFGetG(v), static_cast<uint32_t>(r)) << "pixel " << i;
        EXPECT_EQ(TIFFGetB(v), static_cast<uint32_t>(r)) << "pixel " << i;
        EXPECT_EQ(TIFFGetA(v), 255u) << "pixel " << i;
        const int expected = greyFromY(logL16ToY(logL16FromY(kLuminances[i])));
        EXPECT_NEAR(r, expected, 1) << "pixel " << i;
        EXPECT_GE(r, previous) << "pixel " << i;
        previous = r;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * LogLuv colour through the RGBA interface, written as 16-bit (Le, ue,
 * ve) triples with the neutral (equal-energy) chromaticity.  Begin
 * switches the codec to 8-bit RGB output and reads the image as plain
 * RGB.  The decode quantises the chromaticity (u and v are stored as
 * floor(410 * u')), so neutrality is approximate: the channels are
 * required to agree within +/-3 codes, to track 256 * sqrt(Y) within
 * +/-4, and to be monotone in luminance.
 */
TEST(SGILogFormats, LogLuvGreysAreNearNeutralAndMonotone)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        GTEST_SKIP() << "SGILog codec not configured";
    }
    constexpr uint32_t w = 4, h = 2;
    /* The 16-bit Luv data format stores u' and v' as 15-bit fixed point
     * (tif_luv.c Luv32fromLuv48): floor(u' * 2^15) for the neutral
     * (equal-energy) chromaticity (u', v') = (4/19, 9/19) of tif_luv.c's
     * CCIR-709 conversion. */
    constexpr int16_t kNeutralU = 6898;
    constexpr int16_t kNeutralV = 15521;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, w), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, h), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 16), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_LOGLUV)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_SGILOG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                               static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, h), 1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_16BIT),
            1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SGILOGENCODE,
                               SGILOGENCODE_NODITHER),
                  1);
        for (uint32_t row = 0; row < h; row++)
        {
            int16_t line[w * 3];
            for (uint32_t col = 0; col < w; col++)
            {
                line[col * 3 + 0] = static_cast<int16_t>(
                    logL16FromY(kLuminances[row * w + col]));
                line[col * 3 + 1] = kNeutralU;
                line[col * 3 + 2] = kNeutralV;
            }
            ASSERT_EQ(TIFFWriteScanline(tif.get(), line, row, 0), 1);
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    int previous = -1;
    for (uint32_t i = 0; i < w * h; i++)
    {
        const uint32_t v = rasterAt(raster, w, h, i / w, i % w);
        const int r = static_cast<int>(TIFFGetR(v));
        const int g = static_cast<int>(TIFFGetG(v));
        const int b = static_cast<int>(TIFFGetB(v));
        EXPECT_EQ(TIFFGetA(v), 255u) << "pixel " << i;
        EXPECT_NEAR(r, g, 3) << "pixel " << i;
        EXPECT_NEAR(g, b, 3) << "pixel " << i;
        const int expected = greyFromY(logL16ToY(logL16FromY(kLuminances[i])));
        EXPECT_NEAR(g, expected, 4) << "pixel " << i;
        EXPECT_GE(g, previous - 3) << "pixel " << i;
        previous = std::max(previous, g);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A LogLuv file written from IEEE float XYZ data (SGILOGDATAFMT_FLOAT)
 * reads back through the RGBA interface exactly like the 16-bit one:
 * although the pseudo-tag temporarily rewrites BitsPerSample to 32 and
 * SampleFormat to IEEEFP for the application buffers, LogLuvClose
 * normalises the directory to 16-bit SAMPLEFORMAT_INT before it is
 * written, which is what TIFFRGBAImageOK requires.  Equal-component XYZ
 * is the neutral chromaticity of the codec's CCIR-709 conversion, so
 * greys written as (Y, Y, Y) come back near neutral and monotone.
 */
TEST(SGILogFormats, FloatXyzWrittenLogLuvReadsAsNeutralGreys)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        GTEST_SKIP() << "SGILog codec not configured";
    }
    constexpr uint32_t w = 4, h = 2;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, w), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, h), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_LOGLUV)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_SGILOG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                               static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, h), 1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT),
            1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SGILOGENCODE,
                               SGILOGENCODE_NODITHER),
                  1);
        for (uint32_t row = 0; row < h; row++)
        {
            float line[w * 3];
            for (uint32_t col = 0; col < w; col++)
            {
                const float Y = static_cast<float>(kLuminances[row * w + col]);
                line[col * 3 + 0] = Y;
                line[col * 3 + 1] = Y;
                line[col * 3 + 2] = Y;
            }
            ASSERT_EQ(TIFFWriteScanline(tif.get(), line, row, 0), 1);
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t bps = 0, fmt = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_BITSPERSAMPLE, &bps), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SAMPLEFORMAT, &fmt), 1);
    EXPECT_EQ(bps, 16);
    EXPECT_EQ(fmt, SAMPLEFORMAT_INT);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    int previous = -1;
    for (uint32_t i = 0; i < w * h; i++)
    {
        const uint32_t v = rasterAt(raster, w, h, i / w, i % w);
        const int r = static_cast<int>(TIFFGetR(v));
        const int g = static_cast<int>(TIFFGetG(v));
        const int b = static_cast<int>(TIFFGetB(v));
        EXPECT_EQ(TIFFGetA(v), 255u) << "pixel " << i;
        EXPECT_NEAR(r, g, 3) << "pixel " << i;
        EXPECT_NEAR(g, b, 3) << "pixel " << i;
        const int expected = greyFromY(logL16ToY(logL16FromY(kLuminances[i])));
        EXPECT_NEAR(g, expected, 4) << "pixel " << i;
        EXPECT_GE(g, previous - 3) << "pixel " << i;
        previous = std::max(previous, g);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Separated (CMYK)
 * =================================================================== */

/* The CMYK test pixels and the output of the (crude) conversion in
 * putRGBcontig8bitCMYKtile: k = 255 - K; channel = k * (255 - ink) / 255,
 * with alpha always 255. */
struct CmykPixel
{
    uint8_t c, m, y, k;
    Rgba rgb;
};

const CmykPixel kCmykPixels[4] = {
    {0, 0, 0, 0, {255, 255, 255, 255}},      /* no ink: white */
    {0, 0, 0, 255, {0, 0, 0, 255}},          /* full black ink */
    {255, 0, 0, 0, {0, 255, 255, 255}},      /* full cyan */
    {51, 102, 153, 51, {163, 122, 81, 255}}, /* mixed, exercises /255 */
};

std::vector<uint8_t> cmykBytes()
{
    std::vector<uint8_t> bytes;
    for (const CmykPixel &p : kCmykPixels)
    {
        bytes.push_back(p.c);
        bytes.push_back(p.m);
        bytes.push_back(p.y);
        bytes.push_back(p.k);
    }
    return bytes;
}

void expectCmykRaster(const std::vector<uint32_t> &raster)
{
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, row, col),
                                kCmykPixels[row * 2 + col].rgb))
                << "row " << row << " col " << col;
        }
    }
}

/* A CMYK image without an InkSet tag (the default is INKSET_CMYK). */
TEST(SeparatedFormats, CmykWithoutInkSetTag)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeContigStrips(
        mt, {2, 2, 4, 8, PHOTOMETRIC_SEPARATED, 0}, cmykBytes()));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectCmykRaster(raster));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An explicit InkSet=CMYK converts identically; any other InkSet is
 * rejected by both TIFFRGBAImageOK (message in emsg, no diagnostic) and
 * TIFFReadRGBAImage (one error, raster untouched).
 */
TEST(SeparatedFormats, InkSetTagGatesSupport)
{
    {
        MemoryTiff mt;
        Spec s = {2, 2, 4, 8, PHOTOMETRIC_SEPARATED, 0};
        s.inkset = INKSET_CMYK;
        ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, cmykBytes()));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(4, kPoison);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectCmykRaster(raster));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    {
        MemoryTiff mt;
        Spec s = {2, 2, 4, 8, PHOTOMETRIC_SEPARATED, 0};
        s.inkset = INKSET_MULTIINK;
        ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, cmykBytes()));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
        EXPECT_STREQ(emsg,
                     "Sorry, can not handle separated image with InkSet=2");
        EXPECT_TRUE(cap.errors().empty());
        std::vector<uint32_t> raster(4, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 0), 0);
        EXPECT_EQ(raster, std::vector<uint32_t>(4, kPoison));
        ASSERT_EQ(cap.errors().size(), 1u);
        EXPECT_TRUE(isDiag(cap.errors()[0], "memory.tif", {"InkSet=2"}));
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/* Separate-planar CMYK converts exactly as contiguous CMYK does. */
TEST(SeparatedFormats, CmykSeparatePlanarMatchesContig)
{
    MemoryTiff contig;
    ASSERT_NO_FATAL_FAILURE(writeContigStrips(
        contig, {2, 2, 4, 8, PHOTOMETRIC_SEPARATED, 0}, cmykBytes()));
    MemoryTiff separate;
    {
        std::vector<uint8_t> planes;
        for (int s = 0; s < 4; s++)
        {
            for (const CmykPixel &p : kCmykPixels)
            {
                planes.push_back(s == 0   ? p.c
                                 : s == 1 ? p.m
                                 : s == 2 ? p.y
                                          : p.k);
            }
        }
        ASSERT_NO_FATAL_FAILURE(writeSeparateStrips(
            separate, {2, 2, 4, 8, PHOTOMETRIC_SEPARATED, 0}, planes));
    }
    std::vector<uint32_t> fromContig(4, kPoison);
    std::vector<uint32_t> fromSeparate(4, kPoison);
    for (auto [mt, raster] :
         {std::pair{&contig, &fromContig}, std::pair{&separate, &fromSeparate}})
    {
        ErrorCapture cap;
        auto tif = adopt(mt->open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster->data(), 1), 1);
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    EXPECT_EQ(fromSeparate, fromContig);
    ASSERT_NO_FATAL_FAILURE(expectCmykRaster(fromSeparate));
}

/* ===================================================================
 * Min-is-white and sub-byte greyscale
 * =================================================================== */

/* 8-bit min-is-white greyscale inverts: v maps to 255 - v. */
TEST(GreyscaleFormats, MinIsWhite8BitInverts)
{
    constexpr uint32_t w = 4, h = 2;
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < w * h; i++)
    {
        bytes.push_back(static_cast<uint8_t>(i * 36 + 1));
    }
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        writeContigStrips(mt, {w, h, 1, 8, PHOTOMETRIC_MINISWHITE, 0}, bytes));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(size_t{w} * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    for (uint32_t row = 0; row < h; row++)
    {
        for (uint32_t col = 0; col < w; col++)
        {
            const uint8_t g = static_cast<uint8_t>(255 - bytes[row * w + col]);
            EXPECT_TRUE(
                isPixel(rasterAt(raster, w, h, row, col), {g, g, g, 255}))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Pack sub-byte greyscale samples MSB-first, rows byte-aligned. */
std::vector<uint8_t> packBits(const std::vector<uint8_t> &samples, uint32_t w,
                              uint32_t h, uint16_t bps)
{
    const size_t rowBytes = (size_t{w} * bps + 7) / 8;
    std::vector<uint8_t> out(rowBytes * h, 0);
    for (uint32_t row = 0; row < h; row++)
    {
        for (uint32_t col = 0; col < w; col++)
        {
            const size_t bit = size_t{col} * bps;
            const uint8_t v = samples[row * w + col];
            out[row * rowBytes + bit / 8] |=
                static_cast<uint8_t>(v << (8 - bps - bit % 8));
        }
    }
    return out;
}

/*
 * 1-, 2- and 4-bit greyscale, min-is-black and min-is-white: the samples
 * expand through the BWmap built from Map[x] = x * 255 / range (or its
 * reverse), so the exact palette is 1-bit {0, 255}, 2-bit {0, 85, 170,
 * 255} and 4-bit {0, 17, 34, ..., 255}.  The 5-pixel width leaves a
 * partial final byte in every row.
 */
TEST(GreyscaleFormats, SubByteDepthsPinExactExpansion)
{
    constexpr uint32_t w = 5, h = 4;
    for (uint16_t bps : {uint16_t{1}, uint16_t{2}, uint16_t{4}})
    {
        for (uint16_t photometric : {uint16_t{PHOTOMETRIC_MINISBLACK},
                                     uint16_t{PHOTOMETRIC_MINISWHITE}})
        {
            const unsigned range = (1u << bps) - 1u;
            std::vector<uint8_t> samples;
            for (uint32_t i = 0; i < w * h; i++)
            {
                samples.push_back(static_cast<uint8_t>(i % (range + 1)));
            }
            MemoryTiff mt;
            ASSERT_NO_FATAL_FAILURE(
                writeContigStrips(mt, {w, h, 1, bps, photometric, 0},
                                  packBits(samples, w, h, bps)));
            ErrorCapture cap;
            auto tif = adopt(mt.open("r", cap.options()));
            ASSERT_NE(tif, nullptr);
            std::vector<uint32_t> raster(size_t{w} * h, kPoison);
            ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1)
                << "bps " << bps << " photometric " << photometric;
            for (uint32_t row = 0; row < h; row++)
            {
                for (uint32_t col = 0; col < w; col++)
                {
                    unsigned v = samples[row * w + col];
                    if (photometric == PHOTOMETRIC_MINISWHITE)
                    {
                        v = range - v;
                    }
                    const uint8_t g = static_cast<uint8_t>(v * 255u / range);
                    EXPECT_TRUE(isPixel(rasterAt(raster, w, h, row, col),
                                        {g, g, g, 255}))
                        << "bps " << bps << " photometric " << photometric
                        << " row " << row << " col " << col;
                }
            }
            EXPECT_TRUE(cap.errors().empty());
            EXPECT_TRUE(cap.warnings().empty());
        }
    }
}

/* ===================================================================
 * Separate-planar RGB
 * =================================================================== */

/* PLANARCONFIG_SEPARATE RGB produces the same raster as the equivalent
 * contiguous file, across a strip boundary. */
TEST(SeparatePlanar, RgbMatchesContig)
{
    constexpr uint32_t w = 4, h = 3;
    std::vector<uint8_t> contigBytes;
    for (uint32_t i = 0; i < w * h; i++)
    {
        contigBytes.push_back(static_cast<uint8_t>(i * 7 + 3));
        contigBytes.push_back(static_cast<uint8_t>(i * 11 + 59));
        contigBytes.push_back(static_cast<uint8_t>(i * 13 + 131));
    }
    std::vector<uint8_t> planes;
    for (int s = 0; s < 3; s++)
    {
        for (uint32_t i = 0; i < w * h; i++)
        {
            planes.push_back(contigBytes[i * 3 + s]);
        }
    }

    MemoryTiff contig;
    ASSERT_NO_FATAL_FAILURE(writeContigStrips(
        contig, {w, h, 3, 8, PHOTOMETRIC_RGB, 2}, contigBytes));
    MemoryTiff separate;
    ASSERT_NO_FATAL_FAILURE(writeSeparateStrips(
        separate, {w, h, 3, 8, PHOTOMETRIC_RGB, 2}, planes));

    std::vector<uint32_t> fromContig(size_t{w} * h, kPoison);
    std::vector<uint32_t> fromSeparate(size_t{w} * h, kPoison);
    for (auto [mt, raster] :
         {std::pair{&contig, &fromContig}, std::pair{&separate, &fromSeparate}})
    {
        ErrorCapture cap;
        auto tif = adopt(mt->open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster->data(), 1), 1);
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    EXPECT_EQ(fromSeparate, fromContig);
    EXPECT_TRUE(isPixel(rasterAt(fromSeparate, w, h, 0, 0), {3, 59, 131, 255}));
}

/* ===================================================================
 * Extra samples and alpha
 * =================================================================== */

/* The RGBA test pixels: alpha covers 255, 128, 0 and 64, with colour
 * values exceeding alpha (super-luminous if premultiplied). */
const uint8_t kRgbaBytes[16] = {
    10, 20, 30, 255, 100, 150, 200, 128, 200, 10, 50, 0, 40, 80, 120, 64,
};

std::vector<uint8_t> rgbaBytes()
{
    return {kRgbaBytes, kRgbaBytes + sizeof(kRgbaBytes)};
}

/*
 * EXTRASAMPLE_ASSOCALPHA: the premultiplied samples pass through
 * unchanged (no un-premultiplication), and the raster alpha is the
 * stored alpha, including 0 with non-zero colour.
 */
TEST(ExtraSamples, AssocAlphaIsPassedThrough)
{
    MemoryTiff mt;
    Spec s = {2, 2, 4, 8, PHOTOMETRIC_RGB, 0};
    s.extra = {EXTRASAMPLE_ASSOCALPHA};
    ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, rgbaBytes()));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    for (uint32_t i = 0; i < 4; i++)
    {
        const uint8_t *p = &kRgbaBytes[i * 4];
        EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, i / 2, i % 2),
                            {p[0], p[1], p[2], p[3]}))
            << "pixel " << i;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * EXTRASAMPLE_UNASSALPHA: the colour samples are multiplied by the alpha
 * through the UaToAa table, channel' = (channel * alpha + 127) / 255,
 * and the raster alpha is the stored alpha.
 */
TEST(ExtraSamples, UnassAlphaIsComposited)
{
    MemoryTiff mt;
    Spec s = {2, 2, 4, 8, PHOTOMETRIC_RGB, 0};
    s.extra = {EXTRASAMPLE_UNASSALPHA};
    ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, rgbaBytes()));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    for (uint32_t i = 0; i < 4; i++)
    {
        const uint8_t *p = &kRgbaBytes[i * 4];
        const auto mul = [&](uint8_t v)
        { return static_cast<uint8_t>((v * p[3] + 127) / 255); };
        EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, i / 2, i % 2),
                            {mul(p[0]), mul(p[1]), mul(p[2]), p[3]}))
            << "pixel " << i;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An RGB image with one EXTRASAMPLE_UNSPECIFIED extra sample.
 * Surprise: because SamplesPerPixel > 3, TIFFRGBAImageBegin promotes the
 * unspecified sample to *associated* alpha (a workaround for images with
 * missing alpha information), so the raster is identical to the
 * ASSOCALPHA case: colours pass through and the raster alpha is the
 * extra sample, not 255.  A two-sample greyscale image with an
 * unspecified extra sample is NOT promoted (SamplesPerPixel <= 3): the
 * extra sample is ignored and the raster alpha is 255.
 */
TEST(ExtraSamples, UnspecifiedIsAlphaOnlyForMoreThanThreeSamples)
{
    {
        MemoryTiff mt;
        Spec s = {2, 2, 4, 8, PHOTOMETRIC_RGB, 0};
        s.extra = {EXTRASAMPLE_UNSPECIFIED};
        ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, rgbaBytes()));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(4, kPoison);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
        for (uint32_t i = 0; i < 4; i++)
        {
            const uint8_t *p = &kRgbaBytes[i * 4];
            EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, i / 2, i % 2),
                                {p[0], p[1], p[2], p[3]}))
                << "pixel " << i;
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    {
        /* Greyscale with an unspecified extra sample: alpha stays 255. */
        const uint8_t greys[4] = {0, 85, 170, 255};
        std::vector<uint8_t> bytes;
        for (uint32_t i = 0; i < 4; i++)
        {
            bytes.push_back(greys[i]);
            bytes.push_back(static_cast<uint8_t>(0x80 + i)); /* ignored */
        }
        MemoryTiff mt;
        Spec s = {2, 2, 2, 8, PHOTOMETRIC_MINISBLACK, 0};
        s.extra = {EXTRASAMPLE_UNSPECIFIED};
        ASSERT_NO_FATAL_FAILURE(writeContigStrips(mt, s, bytes));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(4, kPoison);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
        for (uint32_t i = 0; i < 4; i++)
        {
            EXPECT_TRUE(isPixel(rasterAt(raster, 2, 2, i / 2, i % 2),
                                {greys[i], greys[i], greys[i], 255}))
                << "pixel " << i;
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/* Separate-planar RGBA with associated alpha passes through exactly as
 * the contiguous associated-alpha layout does. */
TEST(ExtraSamples, AssocAlphaSeparatePlanarMatchesContig)
{
    MemoryTiff contig;
    {
        Spec s = {2, 2, 4, 8, PHOTOMETRIC_RGB, 0};
        s.extra = {EXTRASAMPLE_ASSOCALPHA};
        ASSERT_NO_FATAL_FAILURE(writeContigStrips(contig, s, rgbaBytes()));
    }
    MemoryTiff separate;
    {
        std::vector<uint8_t> planes;
        for (int s = 0; s < 4; s++)
        {
            for (uint32_t i = 0; i < 4; i++)
            {
                planes.push_back(kRgbaBytes[i * 4 + s]);
            }
        }
        Spec s = {2, 2, 4, 8, PHOTOMETRIC_RGB, 0};
        s.extra = {EXTRASAMPLE_ASSOCALPHA};
        ASSERT_NO_FATAL_FAILURE(writeSeparateStrips(separate, s, planes));
    }
    std::vector<uint32_t> fromContig(4, kPoison);
    std::vector<uint32_t> fromSeparate(4, kPoison);
    for (auto [mt, raster] :
         {std::pair{&contig, &fromContig}, std::pair{&separate, &fromSeparate}})
    {
        ErrorCapture cap;
        auto tif = adopt(mt->open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster->data(), 1), 1);
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    EXPECT_EQ(fromSeparate, fromContig);
    EXPECT_TRUE(isPixel(rasterAt(fromSeparate, 2, 2, 1, 0), {200, 10, 50, 0}));
}

} // namespace

/* ===================================================================== */
/* ported from test/test_RGBAImageYCbCrOffsets.c                         */
/*                                                                       */
/* col_offset handling for packed subsampled YCbCr images in             */
/* TIFFRGBAImageGet(): an offset inside a sampling block cannot be       */
/* represented by the packed put routines (it used to read past the end  */
/* of the decoded buffer, then to return shifted pixels) and must be     */
/* rejected; a block-aligned offset is accepted and returns the same     */
/* pixels as a read without an offset.                                   */
/* ===================================================================== */

namespace
{

constexpr uint32_t kYcoWidth = 240;
constexpr uint32_t kYcoHeight = 224;

void ycoWriteImage(MemoryTiff &mem, bool tiled, uint16_t hsub, uint16_t vsub)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    const uint32_t blocksX = (kYcoWidth + hsub - 1U) / hsub;
    const uint32_t blocksY = (kYcoHeight + vsub - 1U) / vsub;
    const size_t size = (size_t)blocksX * blocksY * (size_t)(hsub * vsub + 2);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kYcoWidth);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kYcoHeight);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
    TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, hsub, vsub);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    if (tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, kYcoWidth);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, kYcoHeight);
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kYcoHeight);
    }
    std::vector<unsigned char> buf(size);
    for (size_t i = 0; i < size; i++)
    {
        buf[i] = (unsigned char)(i * 7 + 3);
    }
    if (tiled)
    {
        ASSERT_EQ(TIFFWriteEncodedTile(tif, 0, buf.data(), (tmsize_t)size),
                  (tmsize_t)size);
    }
    else
    {
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(), (tmsize_t)size),
                  (tmsize_t)size);
    }
    TIFFClose(tif);
}

void ycoCheckImage(MemoryTiff &mem, uint16_t hsub)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    char emsg[1024] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif, 1, emsg), 1) << emsg;
    img.req_orientation = ORIENTATION_TOPLEFT;
    img.row_offset = 0;
    std::vector<uint32_t> ref(size_t{kYcoWidth} * kYcoHeight);
    std::vector<uint32_t> raster(size_t{kYcoWidth} * kYcoHeight);

    /* Reference read without an offset. */
    img.col_offset = 0;
    ASSERT_EQ(TIFFRGBAImageGet(&img, ref.data(), kYcoWidth, kYcoHeight), 1)
        << "read without col_offset failed";

    /* A column offset in the middle of a sampling block is not
     * representable and must be rejected. */
    img.col_offset = 1;
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kYcoWidth, kYcoHeight), 0)
        << "unaligned col_offset was not rejected";

    /* Starting at the next sampling block is fine and must still work. */
    img.col_offset = hsub;
    memset(raster.data(), 0, raster.size() * sizeof(uint32_t));
    ASSERT_EQ(TIFFRGBAImageGet(&img, raster.data(), kYcoWidth, kYcoHeight), 1)
        << "aligned col_offset was rejected";
    for (uint32_t y = 0; y < kYcoHeight; y++)
    {
        for (uint32_t x = 0; x < kYcoWidth - hsub; x++)
        {
            ASSERT_EQ(raster[y * kYcoWidth + x], ref[y * kYcoWidth + x + hsub])
                << "pixel (" << x << ", " << y << ") differs with col_offset "
                << hsub;
        }
    }
    TIFFRGBAImageEnd(&img);
    TIFFClose(tif);
}

} // namespace

TEST(YCbCrFormats, UnalignedColOffsetIsRejectedAlignedWorks)
{
    for (const auto &sub : {std::pair<uint16_t, uint16_t>{2, 2}, {2, 1}})
    {
        for (const bool tiled : {true, false})
        {
            MemoryTiff mem;
            ASSERT_NO_FATAL_FAILURE(
                ycoWriteImage(mem, tiled, sub.first, sub.second));
            ASSERT_NO_FATAL_FAILURE(ycoCheckImage(mem, sub.first))
                << (tiled ? "tiled " : "stripped ") << sub.first << "x"
                << sub.second;
        }
    }
}

/* ===================================================================== */
/* ported from test/test_ycbcr_rgba_strip_read_size.c                    */
/*                                                                       */
/* Packed YCbCr strip reads whose sampling-row byte size is not          */
/* divisible by the vertical subsampling factor: the whole-image decode  */
/* is uniform, and strip-by-strip reads reassemble to the same pixels.   */
/* ===================================================================== */

namespace
{

constexpr uint32_t kSrsWidth = 4;
constexpr uint32_t kSrsHeight = 12;
constexpr uint32_t kSrsRowsPerStrip = 8;
constexpr uint16_t kSrsSubsampling = 4; /* both directions */
constexpr uint8_t kSrsSampleValue = 0x30;
constexpr uint32_t kSrsExpectedPixel = 0xff008500U;

void srsCheck(uint16_t compression)
{
    static float referenceBlackWhite[6] = {0.0F,   255.0F, 128.0F,
                                           255.0F, 128.0F, 255.0F};
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TIFF *tif = mem.open("w", cap.options());
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kSrsWidth), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kSrsHeight), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, compression), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kSrsRowsPerStrip), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, kSrsSubsampling,
                               kSrsSubsampling),
                  1);
        ASSERT_EQ(
            TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, referenceBlackWhite),
            1);
        uint32_t row = 0, strip = 0;
        while (row < kSrsHeight)
        {
            const uint32_t rows = row + kSrsRowsPerStrip > kSrsHeight
                                      ? kSrsHeight - row
                                      : kSrsRowsPerStrip;
            const tmsize_t size = TIFFVStripSize(tif, rows);
            ASSERT_GT(size, 0);
            std::vector<uint8_t> data((size_t)size, kSrsSampleValue);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif, strip, data.data(), size),
                      size)
                << "strip " << strip;
            row += rows;
            ++strip;
        }
        TIFFClose(tif);
    }

    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    uint32_t rowsPerStrip = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsPerStrip);
    ASSERT_EQ(rowsPerStrip, kSrsRowsPerStrip);

    std::vector<uint32_t> whole(size_t{kSrsWidth} * kSrsHeight, 0);
    std::vector<uint32_t> byStrip(size_t{kSrsWidth} * kSrsHeight, 0);
    std::vector<uint32_t> stripRaster(size_t{kSrsWidth} * rowsPerStrip, 0);

    ASSERT_EQ(TIFFReadRGBAImageOriented(tif, kSrsWidth, kSrsHeight,
                                        whole.data(), ORIENTATION_TOPLEFT, 1),
              1);
    for (size_t i = 0; i < whole.size(); ++i)
    {
        ASSERT_EQ(whole[i], kSrsExpectedPixel)
            << "compression " << compression
            << ": whole-image decode is non-uniform at pixel " << i;
    }

    for (uint32_t row = 0; row < kSrsHeight; row += rowsPerStrip)
    {
        const uint32_t rows =
            row + rowsPerStrip > kSrsHeight ? kSrsHeight - row : rowsPerStrip;
        memset(stripRaster.data(), 0, stripRaster.size() * sizeof(uint32_t));
        ASSERT_EQ(TIFFReadRGBAStripExt(tif, row, stripRaster.data(), 1), 1)
            << "strip at row " << row;
        /* TIFFReadRGBAStrip() is bottom-up within the strip. */
        for (uint32_t y = 0; y < rows; ++y)
        {
            memcpy(byStrip.data() + (size_t)(row + rows - 1U - y) * kSrsWidth,
                   stripRaster.data() + (size_t)y * kSrsWidth,
                   (size_t)kSrsWidth * sizeof(uint32_t));
        }
    }
    for (size_t i = 0; i < whole.size(); ++i)
    {
        ASSERT_EQ(byStrip[i], whole[i])
            << "compression " << compression
            << ": whole/strip mismatch at pixel " << i;
        ASSERT_EQ(byStrip[i], kSrsExpectedPixel)
            << "compression " << compression
            << ": strip decode is non-uniform at pixel " << i;
    }
    TIFFClose(tif);
}

} // namespace

TEST(YCbCrFormats, FractionalSamplingRowStripReadsAreUniform)
{
    srsCheck(COMPRESSION_NONE);
    if (TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        srsCheck(COMPRESSION_LZW);
    }
}

/* ===================================================================== */
/* ported from test/test_ycbcr_strip_crop.c and test_ycbcr_tile_crop.c   */
/*                                                                       */
/* Block-aligned crops of uncompressed subsampled YCbCr strips and tiles */
/* read through TIFFRGBAImage with col/row offsets match the same region */
/* of a full-image reference (heap OOB reads in gtStripContig and        */
/* gtTileContig for subsampled data).                                    */
/* ===================================================================== */

namespace
{

constexpr uint32_t kCropDim = 32;
constexpr uint32_t kCropTile = 16;

void cropWriteBlocks(std::vector<unsigned char> &buf, uint32_t blocksPerRow,
                     uint32_t blockRows, uint16_t ssH, uint16_t ssV,
                     uint32_t seed)
{
    const uint32_t bsz = (uint32_t)ssH * ssV + 2;
    unsigned char *p = buf.data();
    for (uint32_t by = 0; by < blockRows; by++)
    {
        for (uint32_t bx = 0; bx < blocksPerRow; bx++)
        {
            const uint8_t yVal =
                (uint8_t)((seed * 37 + (by * blocksPerRow + bx) * 7) & 0xFF);
            for (uint32_t i = 0; i < (uint32_t)ssH * ssV; i++)
            {
                p[i] = yVal;
            }
            p[ssH * ssV] = 128;     /* Cb */
            p[ssH * ssV + 1] = 128; /* Cr */
            p += bsz;
        }
    }
}

void cropCreateImage(MemoryTiff &mem, bool tiled, uint16_t ssH, uint16_t ssV)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    const uint32_t rps = (uint32_t)ssV * 2;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kCropDim);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kCropDim);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    if (tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, kCropTile);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, kCropTile);
        TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, ssH, ssV);
        const tmsize_t tsz = TIFFTileSize(tif);
        ASSERT_GT(tsz, 0);
        std::vector<unsigned char> buf((size_t)tsz);
        const uint32_t ntX = (kCropDim + kCropTile - 1) / kCropTile;
        const uint32_t ntY = (kCropDim + kCropTile - 1) / kCropTile;
        for (uint32_t ty = 0; ty < ntY; ty++)
        {
            for (uint32_t tx = 0; tx < ntX; tx++)
            {
                memset(buf.data(), 0, buf.size());
                cropWriteBlocks(buf, kCropTile / ssH, kCropTile / ssV, ssH, ssV,
                                ty * ntX + tx);
                ASSERT_GE(
                    TIFFWriteEncodedTile(tif, ty * ntX + tx, buf.data(), tsz),
                    0)
                    << "tile " << ty * ntX + tx;
            }
        }
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rps);
        TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, ssH, ssV);
        const tmsize_t ssz = TIFFStripSize(tif);
        ASSERT_GT(ssz, 0);
        std::vector<unsigned char> buf((size_t)ssz);
        const uint32_t nstrips = (kCropDim + rps - 1) / rps;
        for (uint32_t s = 0; s < nstrips; s++)
        {
            memset(buf.data(), 0, buf.size());
            cropWriteBlocks(buf, kCropDim / ssH, rps / ssV, ssH, ssV, s);
            ASSERT_GE(TIFFWriteEncodedStrip(tif, s, buf.data(), ssz), 0)
                << "strip " << s;
        }
    }
    TIFFClose(tif);
}

void cropRead(MemoryTiff &mem, uint32_t rw, uint32_t rh, uint32_t x, uint32_t y,
              std::vector<uint32_t> &out)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    char emsg[1024] = {0};
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif, 0, emsg), 1) << emsg;
    img.col_offset = (int)x;
    img.row_offset = (int)y;
    out.assign(size_t{rw} * rh, 0);
    const int ok = TIFFRGBAImageGet(&img, out.data(), rw, rh);
    TIFFRGBAImageEnd(&img);
    TIFFClose(tif);
    ASSERT_EQ(ok, 1) << "crop (" << x << ", " << y << ") " << rw << "x" << rh;
}

/* Compare a crop against the same region of the full-image reference,
 * allowing +/-1 rounding differences in the YCbCr->RGB conversion.  Both
 * rasters are bottom-up, and the crop spans to the bottom-right corner,
 * so crop row r corresponds to full row r with only a column shift. */
void cropCompare(const std::vector<uint32_t> &crop,
                 const std::vector<uint32_t> &full, uint32_t cw, uint32_t ch,
                 uint32_t ox)
{
    for (uint32_t r = 0; r < ch; r++)
    {
        for (uint32_t c = 0; c < cw; c++)
        {
            const uint32_t cropPx = crop[r * cw + c];
            const uint32_t fullPx = full[r * kCropDim + c + ox];
            const int dr = abs((int)(cropPx & 0xFF) - (int)(fullPx & 0xFF));
            const int dg =
                abs((int)((cropPx >> 8) & 0xFF) - (int)((fullPx >> 8) & 0xFF));
            const int db = abs((int)((cropPx >> 16) & 0xFF) -
                               (int)((fullPx >> 16) & 0xFF));
            ASSERT_TRUE(dr <= 1 && dg <= 1 && db <= 1)
                << "pixel (" << c << ", " << r << ") mismatch: crop 0x"
                << std::hex << cropPx << " full 0x" << fullPx;
        }
    }
}

void cropCheckSubsampling(bool tiled, uint16_t ssH, uint16_t ssV)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(cropCreateImage(mem, tiled, ssH, ssV));
    std::vector<uint32_t> full;
    ASSERT_NO_FATAL_FAILURE(cropRead(mem, kCropDim, kCropDim, 0, 0, full));
    const uint32_t offX[2] = {0, tiled ? kCropTile : (uint32_t)ssH * 2};
    const uint32_t offY[2] = {0, tiled ? kCropTile : (uint32_t)ssV * 2};
    for (int iy = 0; iy < 2; iy++)
    {
        for (int ix = 0; ix < 2; ix++)
        {
            const uint32_t ox = offX[ix];
            const uint32_t oy = offY[iy];
            const uint32_t cw = kCropDim - ox;
            const uint32_t ch = kCropDim - oy;
            std::vector<uint32_t> crop;
            ASSERT_NO_FATAL_FAILURE(cropRead(mem, cw, ch, ox, oy, crop));
            ASSERT_NO_FATAL_FAILURE(cropCompare(crop, full, cw, ch, ox))
                << "crop (" << ox << ", " << oy << ") " << cw << "x" << ch;
        }
    }
}

} // namespace

TEST(YCbCrFormats, BlockAlignedStripCropsMatchTheFullImage)
{
    for (const auto &sub : {std::pair<uint16_t, uint16_t>{1, 1},
                            {1, 2},
                            {2, 1},
                            {2, 2},
                            {4, 1},
                            {4, 2},
                            {4, 4}})
    {
        ASSERT_NO_FATAL_FAILURE(
            cropCheckSubsampling(false, sub.first, sub.second))
            << sub.first << "x" << sub.second;
    }
}

TEST(YCbCrFormats, BlockAlignedTileCropsMatchTheFullImage)
{
    for (const auto &sub : {std::pair<uint16_t, uint16_t>{1, 1},
                            {1, 2},
                            {2, 1},
                            {2, 2},
                            {4, 1},
                            {4, 2},
                            {4, 4}})
    {
        ASSERT_NO_FATAL_FAILURE(
            cropCheckSubsampling(true, sub.first, sub.second))
            << sub.first << "x" << sub.second;
    }
}
