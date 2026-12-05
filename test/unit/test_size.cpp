/*
 * Black-box tests for the size and geometry computations (tif_strip.c,
 * tif_tile.c): TIFFScanlineSize, TIFFScanlineSize64, TIFFRasterScanlineSize,
 * TIFFRasterScanlineSize64, TIFFStripSize, TIFFStripSize64, TIFFVStripSize,
 * TIFFVStripSize64, TIFFRawStripSize, TIFFRawStripSize64, TIFFTileSize,
 * TIFFTileSize64, TIFFVTileSize, TIFFVTileSize64, TIFFTileRowSize,
 * TIFFTileRowSize64, TIFFDefaultStripSize, TIFFDefaultTileSize,
 * TIFFComputeStrip, TIFFComputeTile, TIFFNumberOfStrips, TIFFNumberOfTiles
 * and TIFFCheckTile.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every expected size is a named constant, with the arithmetic in a
 * comment.  The tmsize_t variants are checked against their uint64_t
 * counterparts with expectNarrowAgrees(): the narrow variant returns the
 * same value when it fits in tmsize_t, and 0 with an "Integer overflow"
 * error when it does not.  That rule covers both 32- and 64-bit hosts.
 *
 * The size functions only read the directory, so most tests set the
 * geometry tags on a write handle and compute without writing any pixel
 * data; huge geometries are never allocated.  Before such a handle is
 * closed (which writes the directory), the geometry is shrunk so that the
 * close does not set up huge strip arrays.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

constexpr uint64_t kTmsizeMax =
    static_cast<uint64_t>(std::numeric_limits<tmsize_t>::max());

/*
 * The default strip size target (STRIP_SIZE_DEFAULT).  The build systems
 * pass the configured value (--with-default-strip-size,
 * TIFF_DEFAULT_STRIP_SIZE) in TIFFTEST_STRIP_SIZE_DEFAULT; the fallback
 * matches the library's own fallback in tiffiop.h.
 */
#ifndef TIFFTEST_STRIP_SIZE_DEFAULT
#define TIFFTEST_STRIP_SIZE_DEFAULT 8192
#endif
constexpr uint32_t kStripSizeDefault = TIFFTEST_STRIP_SIZE_DEFAULT;

/*
 * The rows-per-strip heuristic of TIFFDefaultStripSize: as many whole
 * scanlines as fit in the default strip size, and at least one.
 */
constexpr uint32_t defaultRowsFor(uint32_t scanlineBytes)
{
    return kStripSizeDefault / scanlineBytes > 0
               ? kStripSizeDefault / scanlineBytes
               : 1;
}

/* A position in the captured diagnostics, to look only at newer ones. */
struct Mark
{
    size_t errors;
    size_t warnings;
};

Mark mark(ErrorCapture &cap)
{
    return {cap.errors().size(), cap.warnings().size()};
}

std::vector<std::string> errorsSince(ErrorCapture &cap, const Mark &m)
{
    return {cap.errors().begin() + static_cast<std::ptrdiff_t>(m.errors),
            cap.errors().end()};
}

size_t warningsSince(ErrorCapture &cap, const Mark &m)
{
    return cap.warnings().size() - m.warnings;
}

/* The discriminating text of the integer overflow diagnostics. */
const char *const kOverflow = "Integer overflow";

/* Whether `msgs` is exactly one diagnostic, as checked by isDiag(). */
::testing::AssertionResult
isOnlyDiag(const std::vector<std::string> &msgs, const std::string &module,
           std::initializer_list<std::string> phrases)
{
    if (msgs.size() != 1)
    {
        return ::testing::AssertionFailure()
               << msgs.size() << " diagnostics, expected 1";
    }
    return isDiag(msgs[0], module, phrases);
}

bool anyContains(const std::vector<std::string> &v, const char *substr)
{
    for (const auto &s : v)
    {
        if (s.find(substr) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

/*
 * Check a tmsize_t variant against the uint64_t value of its 64-bit
 * counterpart: equal when the value fits, else 0 with an "Integer overflow"
 * error.  `errors` are the diagnostics emitted by the narrow call alone.
 */
void expectNarrowAgrees(tmsize_t narrow, uint64_t wide,
                        const std::vector<std::string> &errors)
{
    if (wide <= kTmsizeMax)
    {
        EXPECT_EQ(narrow, static_cast<tmsize_t>(wide));
    }
    else
    {
        EXPECT_EQ(narrow, 0);
        EXPECT_TRUE(anyContains(errors, "Integer overflow"));
    }
}

/*
 * Round-trip variants: classic and BigTIFF, little- and big-endian.  The
 * size functions do not depend on the file format, so for compute-only
 * tests the variant shows that the format makes no difference.
 */
struct Variant
{
    const char *name;
    const char *mode;
};

const Variant kVariants[] = {
    {"ClassicLE", "wl"},
    {"ClassicBE", "wb"},
    {"BigTiffLE", "w8l"},
    {"BigTiffBE", "w8b"},
};

void PrintTo(const Variant &v, std::ostream *os) { *os << v.name; }

/* ===================================================================
 * Image configurations
 * =================================================================== */

struct Config
{
    uint16_t bitsPerSample;
    uint16_t samplesPerPixel;
    uint16_t planar;
    uint16_t photometric;
};

constexpr Config kGrey8 = {8, 1, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
constexpr Config kGrey16 = {16, 1, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
constexpr Config kBilevel = {1, 1, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISWHITE};
constexpr Config kRgbContig = {8, 3, PLANARCONFIG_CONTIG, PHOTOMETRIC_RGB};
constexpr Config kRgbSeparate = {8, 3, PLANARCONFIG_SEPARATE, PHOTOMETRIC_RGB};
/* YCbCr with YCbCrSubsampling 2x2 (set by setConfig()). */
constexpr Config kYCbCr22 = {8, 3, PLANARCONFIG_CONTIG, PHOTOMETRIC_YCBCR};

/* Set the layout tags for an image in the current directory. */
void setConfig(TIFF *tif, const Config &c, uint32_t width, uint32_t length)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, c.bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c.samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, c.planar), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, c.photometric), 1);
    if (c.photometric == PHOTOMETRIC_YCBCR)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING,
                               static_cast<uint16_t>(2),
                               static_cast<uint16_t>(2)),
                  1);
    }
}

void setRowsPerStrip(TIFF *tif, uint32_t rps)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rps), 1);
}

void setTileSize(TIFF *tif, uint32_t tw, uint32_t th)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, tw), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, th), 1);
}

/*
 * A write handle used only for computing sizes.  On destruction the
 * geometry is shrunk to a single 1x1 pixel, so that the directory written
 * by TIFFClose() does not need huge strip or tile arrays.  Diagnostics from
 * the close go to the capture; tests check theirs before then.
 */
class ScratchTiff
{
  public:
    ScratchTiff(MemoryTiff &mem, ErrorCapture &cap, const char *mode)
        : tif_(mem.open(mode, cap.options()))
    {
    }
    ~ScratchTiff()
    {
        if (tif_ == nullptr)
        {
            return;
        }
        TIFFSetField(tif_, TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(1));
        TIFFSetField(tif_, TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(1));
        TIFFSetField(tif_, TIFFTAG_IMAGEDEPTH, static_cast<uint32_t>(1));
        TIFFSetField(tif_, TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(8));
        TIFFSetField(tif_, TIFFTAG_SAMPLESPERPIXEL, static_cast<uint16_t>(1));
        TIFFSetField(tif_, TIFFTAG_PLANARCONFIG,
                     static_cast<uint16_t>(PLANARCONFIG_CONTIG));
        TIFFSetField(tif_, TIFFTAG_PHOTOMETRIC,
                     static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK));
        if (TIFFIsTiled(tif_))
        {
            TIFFSetField(tif_, TIFFTAG_TILEWIDTH, static_cast<uint32_t>(16));
            TIFFSetField(tif_, TIFFTAG_TILELENGTH, static_cast<uint32_t>(16));
            TIFFSetField(tif_, TIFFTAG_TILEDEPTH, static_cast<uint32_t>(1));
        }
        else
        {
            TIFFSetField(tif_, TIFFTAG_ROWSPERSTRIP, static_cast<uint32_t>(1));
        }
        TIFFClose(tif_);
    }
    ScratchTiff(const ScratchTiff &) = delete;
    ScratchTiff &operator=(const ScratchTiff &) = delete;

    TIFF *get() const { return tif_; }

  private:
    TIFF *tif_;
};

/* ===================================================================
 * Strip matrix: scanline, raster scanline, strip sizes and strip counts
 * for each configuration, with RowsPerStrip 1, several (3), all (7) and
 * unset.  The image is 10 pixels wide and 7 rows long.
 * =================================================================== */

constexpr uint32_t kStripWidth = 10;
constexpr uint32_t kStripLength = 7;
/* Rows passed to TIFFVStripSize(). */
constexpr uint32_t kVRows = 5;
/* RowsPerStrip value meaning "leave the tag unset" (default 2**32-1). */
constexpr uint32_t kRpsUnset = 0;

struct StripCase
{
    const char *label;
    Config config;
    uint32_t rowsPerStrip;
    uint64_t scanline;       /* TIFFScanlineSize */
    uint64_t rasterScanline; /* TIFFRasterScanlineSize */
    uint64_t strip;          /* TIFFStripSize */
    uint64_t vstrip;         /* TIFFVStripSize(kVRows) */
    uint32_t strips;         /* TIFFNumberOfStrips */
};

/*
 * Scanline = ceil(10 * spp * bps / 8) for contiguous data, ceil(10 * bps /
 * 8) for one plane of separate data.  Raster scanline is always the whole
 * pixel row: ceil(10 * spp * bps / 8) contiguous, ceil(10 * bps / 8) * spp
 * separate.  Strip = min(rps, 7) * scanline; VStrip(5) = 5 * scanline.
 * Strips = ceil(7 / rps), times spp for separate planes; an unset
 * RowsPerStrip gives one strip per plane.
 *
 * YCbCr 2x2: a sampling block of 2x2 pixels holds 4 Y + Cb + Cr = 6
 * samples.  A sampling row (2 pixel rows) of a 10 pixel wide image is
 * ceil(10 / 2) = 5 blocks = 30 samples = 30 bytes.  The scanline size is
 * defined as the sampling row divided by the vertical subsampling, 30 / 2 =
 * 15.  A strip of n rows is ceil(n / 2) sampling rows: 1 row -> 30, 3 rows
 * -> 60, 5 rows -> 90, 7 rows -> 120.  The raster scanline ignores
 * subsampling: 10 * 3 = 30.
 */
const StripCase kStripCases[] = {
    /* 8-bit grey: scanline 10. */
    {"Grey8_Rps1", kGrey8, 1, 10, 10, 10, 50, 7},
    {"Grey8_Rps3", kGrey8, 3, 10, 10, 30, 50, 3},
    {"Grey8_RpsAll", kGrey8, 7, 10, 10, 70, 50, 1},
    {"Grey8_RpsUnset", kGrey8, kRpsUnset, 10, 10, 70, 50, 1},
    /* 16-bit grey: scanline 10 * 2 = 20. */
    {"Grey16_Rps1", kGrey16, 1, 20, 20, 20, 100, 7},
    {"Grey16_Rps3", kGrey16, 3, 20, 20, 60, 100, 3},
    {"Grey16_RpsAll", kGrey16, 7, 20, 20, 140, 100, 1},
    {"Grey16_RpsUnset", kGrey16, kRpsUnset, 20, 20, 140, 100, 1},
    /* 1-bit bilevel: scanline (10 + 7) / 8 = 2, rounded up to a byte. */
    {"Bilevel_Rps1", kBilevel, 1, 2, 2, 2, 10, 7},
    {"Bilevel_Rps3", kBilevel, 3, 2, 2, 6, 10, 3},
    {"Bilevel_RpsAll", kBilevel, 7, 2, 2, 14, 10, 1},
    {"Bilevel_RpsUnset", kBilevel, kRpsUnset, 2, 2, 14, 10, 1},
    /* RGB contiguous: scanline 10 * 3 = 30. */
    {"RgbContig_Rps1", kRgbContig, 1, 30, 30, 30, 150, 7},
    {"RgbContig_Rps3", kRgbContig, 3, 30, 30, 90, 150, 3},
    {"RgbContig_RpsAll", kRgbContig, 7, 30, 30, 210, 150, 1},
    {"RgbContig_RpsUnset", kRgbContig, kRpsUnset, 30, 30, 210, 150, 1},
    /* RGB separate: scanline is one plane, 10; raster 10 * 3 = 30. */
    {"RgbSeparate_Rps1", kRgbSeparate, 1, 10, 30, 10, 50, 21},
    {"RgbSeparate_Rps3", kRgbSeparate, 3, 10, 30, 30, 50, 9},
    {"RgbSeparate_RpsAll", kRgbSeparate, 7, 10, 30, 70, 50, 3},
    {"RgbSeparate_RpsUnset", kRgbSeparate, kRpsUnset, 10, 30, 70, 50, 3},
    /*
     * YCbCr 2x2.  RowsPerStrip 1 is not a multiple of the vertical
     * subsampling, as the TIFF specification requires; the library
     * accepts it and sizes the strip as a whole 2-row sampling row (30).
     */
    {"YCbCr22_Rps1", kYCbCr22, 1, 15, 30, 30, 90, 7},
    {"YCbCr22_Rps3", kYCbCr22, 3, 15, 30, 60, 90, 3},
    {"YCbCr22_RpsAll", kYCbCr22, 7, 15, 30, 120, 90, 1},
    {"YCbCr22_RpsUnset", kYCbCr22, kRpsUnset, 15, 30, 120, 90, 1},
};

void PrintTo(const StripCase &c, std::ostream *os) { *os << c.label; }

/* Check every strip-family size against the expectations. */
void checkStripSizes(TIFF *tif, ErrorCapture &cap, const StripCase &c)
{
    const Mark m = mark(cap);

    EXPECT_EQ(TIFFScanlineSize64(tif), c.scanline);
    EXPECT_EQ(TIFFScanlineSize(tif), static_cast<tmsize_t>(c.scanline));
    EXPECT_EQ(TIFFRasterScanlineSize64(tif), c.rasterScanline);
    EXPECT_EQ(TIFFRasterScanlineSize(tif),
              static_cast<tmsize_t>(c.rasterScanline));
    EXPECT_EQ(TIFFStripSize64(tif), c.strip);
    EXPECT_EQ(TIFFStripSize(tif), static_cast<tmsize_t>(c.strip));
    EXPECT_EQ(TIFFVStripSize64(tif, kVRows), c.vstrip);
    EXPECT_EQ(TIFFVStripSize(tif, kVRows), static_cast<tmsize_t>(c.vstrip));
    EXPECT_EQ(TIFFNumberOfStrips(tif), c.strips);

    /* nrows (uint32_t)-1 means the whole image: 7 rows. */
    EXPECT_EQ(TIFFVStripSize64(tif, static_cast<uint32_t>(-1)),
              TIFFVStripSize64(tif, kStripLength));

    /* Not a tiled image. */
    EXPECT_EQ(TIFFIsTiled(tif), 0);

    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
}

/* Rows in strip `strip` (counting all planes) of a kStripLength image. */
uint32_t rowsInStrip(const StripCase &c, uint32_t strip)
{
    const uint32_t rps =
        c.rowsPerStrip == kRpsUnset ? kStripLength : c.rowsPerStrip;
    const uint32_t perPlane = (kStripLength + rps - 1) / rps;
    const uint32_t first = (strip % perPlane) * rps;
    return kStripLength - first < rps ? kStripLength - first : rps;
}

class StripMatrix
    : public ::testing::TestWithParam<std::tuple<StripCase, Variant>>
{
  protected:
    MemoryTiff mem_;
    ErrorCapture cap_;
};

/*
 * The sizes are the same on the write handle before any data is written
 * and on the read handle for the written file.  Each strip is written with
 * TIFFVStripSize() of its rows, and TIFFRawStripSize() of the uncompressed
 * file reports the same count.
 */
TEST_P(StripMatrix, SizesAndCounts)
{
    const StripCase &c = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    {
        TiffPtr tif = adopt(mem_.open(v.mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setConfig(tif.get(), c.config, kStripWidth, kStripLength));
        if (c.rowsPerStrip != kRpsUnset)
        {
            ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), c.rowsPerStrip));
        }
        {
            SCOPED_TRACE("write handle");
            ASSERT_NO_FATAL_FAILURE(checkStripSizes(tif.get(), cap_, c));
        }
        for (uint32_t s = 0; s < c.strips; ++s)
        {
            const tmsize_t size = TIFFVStripSize(tif.get(), rowsInStrip(c, s));
            ASSERT_GT(size, 0);
            std::vector<uint8_t> buf(static_cast<size_t>(size), 0);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(), size),
                      size);
        }
    }
    {
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        SCOPED_TRACE("read handle");
        ASSERT_NO_FATAL_FAILURE(checkStripSizes(tif.get(), cap_, c));
        for (uint32_t s = 0; s < c.strips; ++s)
        {
            const uint64_t expected =
                TIFFVStripSize64(tif.get(), rowsInStrip(c, s));
            EXPECT_EQ(TIFFRawStripSize64(tif.get(), s), expected);
            EXPECT_EQ(TIFFRawStripSize(tif.get(), s),
                      static_cast<tmsize_t>(expected));
        }
        /* Strip 0 is a full strip of the expected size. */
        EXPECT_EQ(TIFFRawStripSize64(tif.get(), 0), c.strip);
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(
    Size, StripMatrix,
    ::testing::Combine(::testing::ValuesIn(kStripCases),
                       ::testing::ValuesIn(kVariants)),
    [](const ::testing::TestParamInfo<StripMatrix::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/* ===================================================================
 * Tile matrix: tile row, tile and variable tile sizes, and tile counts
 * for each configuration with 16x16 and 32x32 tiles.  The image is 40
 * pixels wide and 24 rows long: 3x2 tiles of 16, or 2x1 tiles of 32.
 * =================================================================== */

constexpr uint32_t kTileImageWidth = 40;
constexpr uint32_t kTileImageLength = 24;

struct TileCase
{
    const char *label;
    Config config;
    uint32_t tileSize; /* TileWidth = TileLength */
    uint64_t tileRow;  /* TIFFTileRowSize */
    uint64_t tile;     /* TIFFTileSize */
    uint64_t vtile;    /* TIFFVTileSize(kVRows) */
    uint32_t tiles;    /* TIFFNumberOfTiles */
};

/*
 * Tile row = ceil(t * spp * bps / 8) contiguous, ceil(t * bps / 8) for one
 * plane of separate data; tile = t * row; VTile(5) = 5 * row.  Tiles =
 * ceil(40 / t) * ceil(24 / t), times spp for separate planes: 3 * 2 = 6 for
 * t = 16 and 2 * 1 = 2 for t = 32.
 *
 * YCbCr 2x2: sizes count 6-sample blocks.  For t = 16: a sampling row is
 * 16 / 2 = 8 blocks = 48 bytes covering 2 image rows, so the tile row size
 * is 48 / 2 = 24; the tile is 16 / 2 = 8 sampling rows = 384 bytes (half
 * the 16 * 48 = 768 of unsubsampled data), and 5 rows are ceil(5 / 2) = 3
 * sampling rows = 144.  For t = 32: a sampling row is 16 blocks = 96 bytes,
 * the tile row 48, the tile 16 sampling rows = 1536, and 5 rows 3 * 96 =
 * 288.  In every case tile = t * tile row, as documented for
 * TIFFTileRowSize (older releases returned t * 3 for YCbCr, ignoring
 * subsampling, which broke that relationship).
 */
const TileCase kTileCases[] = {
    {"Grey8_Tile16", kGrey8, 16, 16, 256, 80, 6},
    {"Grey8_Tile32", kGrey8, 32, 32, 1024, 160, 2},
    {"Grey16_Tile16", kGrey16, 16, 32, 512, 160, 6},
    {"Grey16_Tile32", kGrey16, 32, 64, 2048, 320, 2},
    /* 1-bit: 16 / 8 = 2 and 32 / 8 = 4 bytes per tile row. */
    {"Bilevel_Tile16", kBilevel, 16, 2, 32, 10, 6},
    {"Bilevel_Tile32", kBilevel, 32, 4, 128, 20, 2},
    {"RgbContig_Tile16", kRgbContig, 16, 48, 768, 240, 6},
    {"RgbContig_Tile32", kRgbContig, 32, 96, 3072, 480, 2},
    {"RgbSeparate_Tile16", kRgbSeparate, 16, 16, 256, 80, 18},
    {"RgbSeparate_Tile32", kRgbSeparate, 32, 32, 1024, 160, 6},
    {"YCbCr22_Tile16", kYCbCr22, 16, 24, 384, 144, 6},
    {"YCbCr22_Tile32", kYCbCr22, 32, 48, 1536, 288, 2},
};

void PrintTo(const TileCase &c, std::ostream *os) { *os << c.label; }

void checkTileSizes(TIFF *tif, ErrorCapture &cap, const TileCase &c)
{
    const Mark m = mark(cap);

    EXPECT_EQ(TIFFIsTiled(tif), 1);
    EXPECT_EQ(TIFFTileRowSize64(tif), c.tileRow);
    EXPECT_EQ(TIFFTileRowSize(tif), static_cast<tmsize_t>(c.tileRow));
    EXPECT_EQ(TIFFTileSize64(tif), c.tile);
    EXPECT_EQ(TIFFTileSize(tif), static_cast<tmsize_t>(c.tile));
    EXPECT_EQ(TIFFVTileSize64(tif, kVRows), c.vtile);
    EXPECT_EQ(TIFFVTileSize(tif, kVRows), static_cast<tmsize_t>(c.vtile));
    EXPECT_EQ(TIFFVTileSize64(tif, c.tileSize), c.tile);
    /* Documented relationship: tile size = tile row size * tile length. */
    EXPECT_EQ(TIFFTileSize64(tif), TIFFTileRowSize64(tif) * c.tileSize);
    EXPECT_EQ(TIFFNumberOfTiles(tif), c.tiles);

    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
}

class TileMatrix
    : public ::testing::TestWithParam<std::tuple<TileCase, Variant>>
{
  protected:
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_P(TileMatrix, SizesAndCounts)
{
    const TileCase &c = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    {
        TiffPtr tif = adopt(mem_.open(v.mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setConfig(tif.get(), c.config, kTileImageWidth, kTileImageLength));
        ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), c.tileSize, c.tileSize));
        {
            SCOPED_TRACE("write handle");
            ASSERT_NO_FATAL_FAILURE(checkTileSizes(tif.get(), cap_, c));
        }
        const tmsize_t size = TIFFTileSize(tif.get());
        std::vector<uint8_t> buf(static_cast<size_t>(size), 0);
        for (uint32_t t = 0; t < c.tiles; ++t)
        {
            ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(), size),
                      size);
        }
    }
    {
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        SCOPED_TRACE("read handle");
        ASSERT_NO_FATAL_FAILURE(checkTileSizes(tif.get(), cap_, c));
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(
    Size, TileMatrix,
    ::testing::Combine(::testing::ValuesIn(kTileCases),
                       ::testing::ValuesIn(kVariants)),
    [](const ::testing::TestParamInfo<TileMatrix::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/* ===================================================================
 * Fixture for compute-only tests, run for every variant.
 * =================================================================== */

class SizeTest : public ::testing::TestWithParam<Variant>
{
  protected:
    MemoryTiff mem_;
    ErrorCapture cap_;
};

INSTANTIATE_TEST_SUITE_P(Size, SizeTest, ::testing::ValuesIn(kVariants),
                         [](const ::testing::TestParamInfo<Variant> &info)
                         { return std::string(info.param.name); });

/* ===================================================================
 * YCbCr rounding
 * =================================================================== */

/*
 * The YCbCr scanline size is the sampling row size divided by the vertical
 * subsampling, rounded down, so it is not always half of a 2-row strip.
 * 4-bit YCbCr 2x2, 2 pixels wide: one block of 6 samples * 4 bits = 24 bits
 * = 3 bytes per sampling row; scanline 3 / 2 = 1, but a 2-row strip is 3.
 */
TEST_P(SizeTest, YCbCrScanlineRoundsDown)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config ycbcr4 = {4, 3, PLANARCONFIG_CONTIG, PHOTOMETRIC_YCBCR};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), ycbcr4, 2, 2));
    constexpr uint64_t kSamplingRow = 3; /* 6 samples * 4 bits / 8 */
    constexpr uint64_t kScanline = 1;    /* 3 / 2, rounded down */
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), kScanline);
    EXPECT_EQ(TIFFStripSize64(tif.get()), kSamplingRow);
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 1), kSamplingRow);
    /* The raster scanline ignores subsampling: ceil(2 * 3 * 4 / 8) = 3. */
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), 3u);
    /* An odd width rounds up to whole blocks: 9 px -> 5 blocks, 30 bytes. */
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(9)),
        1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE,
                           static_cast<uint16_t>(8)),
              1);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 15u);
    EXPECT_EQ(TIFFStripSize64(tif.get()), 30u);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * Unconfigured directory
 * =================================================================== */

/*
 * A new write handle has the default directory: ImageWidth and
 * ImageLength 0, BitsPerSample 1, SamplesPerPixel 1, contiguous,
 * RowsPerStrip 2**32-1 and no tile dimensions.
 */
TEST_P(SizeTest, UnconfiguredDirectory)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);

    /* A zero-width scanline is reported as an error and returns 0. */
    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 0u);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));
    m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize(tif.get()), 0);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));

    /* The raster scanline size is 0 without a diagnostic. */
    m = mark(cap_);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), 0u);
    EXPECT_EQ(TIFFRasterScanlineSize(tif.get()), 0);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /*
     * A strip of the 0 image rows is 0 bytes, but computing it still
     * computes (and reports) the zero scanline size.
     */
    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize64(tif.get()), 0u);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));
    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize(tif.get()), 0);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));

    /* RowsPerStrip 2**32-1 is one strip, even for an empty image. */
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 1u);

    /* No tile dimensions: no tiles, and tile sizes of 0. */
    EXPECT_EQ(TIFFIsTiled(tif.get()), 0);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 0u);
    m = mark(cap_);
    EXPECT_EQ(TIFFTileSize64(tif.get()), 0u);
    EXPECT_EQ(TIFFTileSize(tif.get()), 0);
    EXPECT_EQ(TIFFVTileSize64(tif.get(), 1), 0u);
    EXPECT_EQ(TIFFVTileSize(tif.get(), 1), 0);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    m = mark(cap_);
    EXPECT_EQ(TIFFTileRowSize64(tif.get()), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Tile length is zero"));
    m = mark(cap_);
    EXPECT_EQ(TIFFTileRowSize(tif.get()), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Tile length is zero"));

    /*
     * The default strip size treats the zero scanline as 1 byte (after
     * reporting it), so it returns the whole default strip size in rows.
     */
    m = mark(cap_);
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0), kStripSizeDefault);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/*
 * Setting RowsPerStrip on an image without tile dimensions also sets the
 * (unused) tile geometry to ImageWidth x RowsPerStrip, so the tile
 * functions describe the strips of the stripped image.
 */
TEST_P(SizeTest, TileFunctionsOnStrippedImageDescribeStrips)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, kStripWidth, kStripLength));
    ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 3));
    EXPECT_EQ(TIFFIsTiled(tif.get()), 0);
    /* Tile 10 x 3: row 10 bytes, tile 30, ceil(7 / 3) = 3 "tiles". */
    EXPECT_EQ(TIFFTileRowSize64(tif.get()), 10u);
    EXPECT_EQ(TIFFTileSize64(tif.get()), 30u);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 3u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 6, 0, 0), 2u);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * TIFFDefaultStripSize / TIFFDefaultTileSize
 * =================================================================== */

TEST_P(SizeTest, DefaultStripSizeTargetsDefaultStripBytes)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);

    struct Case
    {
        const char *label;
        Config config;
        uint32_t width;
        uint32_t rows;
    };
    const Case cases[] = {
        /* 1-byte scanline (8 px bilevel): the whole target in rows. */
        {"bilevel 8 px", kBilevel, 8, defaultRowsFor(1)},
        /* 10-byte scanline: the rows that fit, rounded down. */
        {"grey8 10 px", kGrey8, 10, defaultRowsFor(10)},
        /* 300-byte scanline (100 px RGB). */
        {"rgb 100 px", kRgbContig, 100, defaultRowsFor(300)},
        /* Separate planes use the one-plane scanline. */
        {"rgb separate 100 px", kRgbSeparate, 100, defaultRowsFor(100)},
        /* Exactly the target bytes per row: 1 row. */
        {"grey8 target px", kGrey8, kStripSizeDefault, 1},
        /* A scanline larger than the target still gives 1 row, not 0. */
        {"grey8 target+1 px", kGrey8, kStripSizeDefault + 1, 1},
    };
    for (const auto &c : cases)
    {
        SCOPED_TRACE(c.label);
        ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), c.config, c.width, 1));
        EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0), c.rows);
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, DefaultStripSizeRequest)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kGrey8, 10, 1));

    /* A positive request is returned unchanged (no compression). */
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 1), 1u);
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 5), 5u);
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 100000), 100000u);
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0x7FFFFFFFu), 0x7FFFFFFFu);

    /*
     * Surprise: the request is tested as a signed int32, so a request of
     * 2**31 or more counts as "less than 1" and is replaced by the
     * heuristic (the default rows for the 10-byte scanline), rather than
     * returned unchanged.
     */
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0x80000000u), defaultRowsFor(10));
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0xFFFFFFFFu), defaultRowsFor(10));
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, DefaultTileSize)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kGrey8, 1000, 1000));

    struct Case
    {
        const char *label;
        uint32_t tw, th;
        uint32_t expectTw, expectTh;
    };
    const Case cases[] = {
        /* 0 selects the default of 256 x 256. */
        {"zero", 0, 0, 256, 256},
        {"zero width", 0, 48, 256, 48},
        {"zero length", 48, 0, 48, 256},
        /* Multiples of 16 are unchanged. */
        {"multiples", 16, 32, 16, 32},
        {"large multiple", 4096, 0x7FFFFFF0u, 4096, 0x7FFFFFF0u},
        /* Others round up to the next multiple of 16. */
        {"round 1", 1, 1, 16, 16},
        {"round 100", 100, 200, 112, 208},
        {"round 17", 17, 31, 32, 32},
        {"round to 2**31", 0x7FFFFFF1u, 0x7FFFFFFFu, 0x80000000u, 0x80000000u},
        /*
         * Surprise: like TIFFDefaultStripSize(), values of 2**31 or more
         * are tested as negative int32 and replaced by the default 256.
         */
        {"2**31", 0x80000000u, 0x80000000u, 256, 256},
        {"2**32-1", 0xFFFFFFFFu, 0xFFFFFFF0u, 256, 256},
    };
    for (const auto &c : cases)
    {
        SCOPED_TRACE(c.label);
        uint32_t tw = c.tw;
        uint32_t th = c.th;
        TIFFDefaultTileSize(tif.get(), &tw, &th);
        EXPECT_EQ(tw, c.expectTw);
        EXPECT_EQ(th, c.expectTh);
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * TIFFComputeStrip / TIFFNumberOfStrips
 * =================================================================== */

TEST_P(SizeTest, ComputeStripContiguous)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbContig, kStripWidth, kStripLength));

    /* RowsPerStrip unset (2**32-1): every row is in strip 0. */
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 0, 0), 0u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 6, 0), 0u);

    /* RowsPerStrip 3: strip = row / 3. */
    ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 3));
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 0, 0), 0u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 2, 0), 0u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 3, 0), 1u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 6, 0), 2u);
    /* The sample is ignored for contiguous data, even if out of range. */
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 2), 1u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 7), 1u);
    /*
     * Surprise: TIFFstrip(3tiff) says out-of-range coordinates are clamped
     * to the image, but rows beyond ImageLength give strips beyond
     * TIFFNumberOfStrips() (3), without a diagnostic.
     */
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 3u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 9, 0), 3u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 300, 0), 100u);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

/*
 * Separate planes: strip = row / RowsPerStrip + sample * strips per plane.
 * The strips per plane are only known once the strips are set up (on the
 * first write, or when a file is read).
 */
TEST_P(SizeTest, ComputeStripSeparate)
{
    /* RGB separate, RowsPerStrip 3: 3 strips per plane, 9 in all. */
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setConfig(tif.get(), kRgbSeparate, kStripWidth, kStripLength));
        ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 3));
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 9u);

        /*
         * Surprise: before any data is written, the strips per plane are
         * not yet known (0), so the sample does not contribute and every
         * plane maps to the strips of plane 0.
         */
        EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 0), 1u);
        EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 1), 1u);
        EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 2), 1u);
        EXPECT_TRUE(cap_.errors().empty());

        const tmsize_t size = TIFFStripSize(tif.get());
        std::vector<uint8_t> buf(static_cast<size_t>(size), 0);
        for (uint32_t s = 0; s < 9; ++s)
        {
            const tmsize_t n =
                (s % 3 == 2) ? TIFFVStripSize(tif.get(), 1) : size;
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(), n), n);
        }
        /* Once the strips are set up, the planes are distinguished. */
        EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 2), 7u);
    }
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 9u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 0, 0), 0u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 6, 0), 2u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 0, 1), 3u);
    /* 4 / 3 + 2 * 3 = 7 */
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 2), 7u);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 6, 2), 8u);
    EXPECT_TRUE(cap_.errors().empty());

    /* A sample out of range is an error, and returns strip 0. */
    const Mark m = mark(cap_);
    EXPECT_EQ(TIFFComputeStrip(tif.get(), 4, 3), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Sample out of range"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * TIFFComputeTile / TIFFNumberOfTiles / TIFFCheckTile
 * =================================================================== */

TEST_P(SizeTest, ComputeTileContiguous)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbContig, kTileImageWidth, kTileImageLength));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));

    /* 3 tiles across, 2 down: tile = (y / 16) * 3 + x / 16. */
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 6u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 0), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 15, 15, 0, 0), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 16, 0, 0, 0), 1u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 39, 0, 0, 0), 2u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 16, 0, 0), 3u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 39, 23, 0, 0), 5u);
    /* z is ignored when ImageDepth is 1; s is ignored when contiguous. */
    EXPECT_EQ(TIFFComputeTile(tif.get(), 17, 0, 5, 0), 1u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 17, 0, 0, 9), 1u);
    /*
     * The coordinates are not checked against the image (as documented):
     * x = 48 is past the 3 columns and aliases tile 3 at (0, 16).
     */
    EXPECT_EQ(TIFFComputeTile(tif.get(), 48, 0, 0, 0), 3u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 32, 0, 0), 6u);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, ComputeTileSeparate)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbSeparate, kTileImageWidth, kTileImageLength));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));

    /*
     * 6 tiles per plane, 18 in all: tile = s * 6 + (y / 16) * 3 + x / 16.
     * Unlike TIFFComputeStrip(), this does not need the strips set up.
     */
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 18u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 0), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 1), 6u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 17, 16, 0, 2), 16u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 39, 23, 0, 2), 17u);
    EXPECT_TRUE(cap_.errors().empty());

    const Mark m = mark(cap_);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 17, 16, 0, 3), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Sample out of range"));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, ComputeTileVolume)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, kTileImageWidth, kTileImageLength));
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_IMAGEDEPTH, static_cast<uint32_t>(32)),
        1);
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_TILEDEPTH, static_cast<uint32_t>(16)),
        1);

    /* 3 x 2 x 2 tiles: tile = (z / 16) * 6 + (y / 16) * 3 + x / 16. */
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 12u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 15, 0), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 16, 0), 6u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 17, 16, 31, 0), 10u);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 0, 0, 31, 0), 1);
    EXPECT_TRUE(cap_.errors().empty());

    /*
     * The tile size covers one depth slice: TIFFTileSize() is
     * TIFFVTileSize(TileLength), 16 * 16 = 256, not 16 * 16 * 16.
     */
    EXPECT_EQ(TIFFTileSize64(tif.get()), 256u);

    const Mark m = mark(cap_);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 0, 0, 32, 0), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Depth out of range"));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, CheckTile)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbContig, kTileImageWidth, kTileImageLength));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));

    /* In range, including the last pixel; s is ignored when contiguous. */
    EXPECT_EQ(TIFFCheckTile(tif.get(), 0, 0, 0, 0), 1);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 39, 23, 0, 0), 1);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 39, 23, 0, 5), 1);
    EXPECT_TRUE(cap_.errors().empty());

    struct Case
    {
        const char *label;
        uint32_t x, y, z;
        uint16_t s;
        const char *message;
    };
    const Case rejected[] = {
        {"x", 40, 0, 0, 0, "Col out of range, max 39"},
        {"y", 0, 24, 0, 0, "Row out of range, max 23"},
        /* ImageDepth defaults to 1, so z must be 0. */
        {"z", 0, 0, 1, 0, "Depth out of range, max 0"},
    };
    for (const auto &c : rejected)
    {
        SCOPED_TRACE(c.label);
        const Mark m = mark(cap_);
        EXPECT_EQ(TIFFCheckTile(tif.get(), c.x, c.y, c.z, c.s), 0);
        EXPECT_TRUE(anyContains(errorsSince(cap_, m), c.message));
    }

    /* With separate planes, s is checked too. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_SEPARATE)),
              1);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 0, 0, 0, 2), 1);
    const Mark m = mark(cap_);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 0, 0, 0, 3), 0);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Sample out of range, max 2"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* TIFFCheckTile() checks only the image bounds, so it works when stripped. */
TEST_P(SizeTest, CheckTileOnStrippedImage)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, kStripWidth, kStripLength));
    EXPECT_EQ(TIFFCheckTile(tif.get(), 9, 6, 0, 0), 1);
    const Mark m = mark(cap_);
    EXPECT_EQ(TIFFCheckTile(tif.get(), 10, 0, 0, 0), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Col out of range"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * TIFFRawStripSize errors
 * =================================================================== */

/*
 * TIFFRawStripSize() reports a missing or zero byte count as an error and
 * returns (tmsize_t)-1, or (uint64_t)-1 for TIFFRawStripSize64(), as
 * documented in TIFFstrip(3tiff).
 */
TEST_P(SizeTest, RawStripSizeWithoutData)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, kStripWidth, kStripLength));

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFRawStripSize64(tif.get(), 0), UINT64_MAX);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Invalid strip byte count"));
    m = mark(cap_);
    EXPECT_EQ(TIFFRawStripSize(tif.get(), 0), static_cast<tmsize_t>(-1));
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Invalid strip byte count"));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, RawStripSizeOutOfRange)
{
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setConfig(tif.get(), kGrey8, kStripWidth, kStripLength));
        ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 7));
        std::vector<uint8_t> buf(70, 0);
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf.data(), 70), 70);
    }
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFRawStripSize64(tif.get(), 0), 70u);
    EXPECT_TRUE(cap_.errors().empty());

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFRawStripSize64(tif.get(), 1), UINT64_MAX);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Invalid strip byte count"));
    m = mark(cap_);
    EXPECT_EQ(TIFFRawStripSize(tif.get(), 1), static_cast<tmsize_t>(-1));
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Invalid strip byte count"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * Overflow: scanline and raster scanline
 *
 * ImageWidth, BitsPerSample and SamplesPerPixel are at most 32, 16 and 16
 * bits wide, so their product is less than 2**64 and the 64-bit scanline
 * functions cannot overflow.  The tests pin that they return the exact
 * value rather than a value wrapped at 32 bits.
 * =================================================================== */

TEST_P(SizeTest, ScanlineBeyondUint32IsNotWrapped)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    /*
     * 2**31 pixels of 3 x 16-bit samples: width * spp = 3 * 2**31 and
     * width * spp * bps = 3 * 2**35 both exceed 32 bits.  Scanline =
     * 3 * 2**35 / 8 = 3 * 2**32 = 12884901888 bytes.
     */
    const Config rgb16 = {16, 3, PLANARCONFIG_CONTIG, PHOTOMETRIC_RGB};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), rgb16, 0x80000000u, 1));
    constexpr uint64_t kScanline = 3ull << 32;

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), kScanline);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), kScanline);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    tmsize_t narrow = TIFFScanlineSize(tif.get());
    expectNarrowAgrees(narrow, kScanline, errorsSince(cap_, m));
    m = mark(cap_);
    narrow = TIFFRasterScanlineSize(tif.get());
    expectNarrowAgrees(narrow, kScanline, errorsSince(cap_, m));

    /* Separate planes: one plane is 2**31 * 16 / 8 = 2**32 bytes. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_SEPARATE)),
              1);
    m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 1ull << 32);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), kScanline);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, ScanlineAtTagMaximaFitsUint64)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config maxed = {0xFFFF, 0xFFFF, PLANARCONFIG_CONTIG,
                          PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), maxed, 0xFFFFFFFFu, 1));
    /*
     * (2**32-1) * (2**16-1) * (2**16-1) bits < 2**64, so the contiguous
     * scanline is exact: ceil(that / 8), about 2**61 bytes.  That is also
     * below INT64_MAX, so on a 64-bit host the tmsize_t variant agrees.
     */
    constexpr uint64_t kBits = 0xFFFFFFFFull * 0xFFFFull * 0xFFFFull;
    constexpr uint64_t kContig = (kBits + 7) / 8;
    /* One plane: ceil((2**32-1) * (2**16-1) / 8); raster = that * spp. */
    constexpr uint64_t kPlane = (0xFFFFFFFFull * 0xFFFFull + 7) / 8;
    constexpr uint64_t kSeparateRaster = kPlane * 0xFFFFull;

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), kContig);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), kContig);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    m = mark(cap_);
    tmsize_t narrow = TIFFScanlineSize(tif.get());
    expectNarrowAgrees(narrow, kContig, errorsSince(cap_, m));
    m = mark(cap_);
    narrow = TIFFRasterScanlineSize(tif.get());
    expectNarrowAgrees(narrow, kContig, errorsSince(cap_, m));

    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_SEPARATE)),
              1);
    m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), kPlane);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), kSeparateRaster);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    m = mark(cap_);
    narrow = TIFFRasterScanlineSize(tif.get());
    expectNarrowAgrees(narrow, kSeparateRaster, errorsSince(cap_, m));

    /* A huge scanline gives the minimum default strip of 1 row. */
    EXPECT_EQ(TIFFDefaultStripSize(tif.get(), 0), 1u);
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * Overflow: strip sizes
 * =================================================================== */

/*
 * A 2**32-byte scanline (2**29 pixels of 8 x 8-bit samples) and 2**32-2
 * rows: 2**32 * (2**32-2) = 0xFFFFFFFE00000000 fits uint64_t but not
 * tmsize_t on any host.  The 64-bit variants return it exactly; the
 * tmsize_t variants report an overflow and return 0.
 */
TEST_P(SizeTest, StripSizeBeyondTmsize)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config wide = {8, 8, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), wide, 1u << 29, 0xFFFFFFFEu));
    constexpr uint64_t kStrip = 0xFFFFFFFE00000000ull;
    static_assert(kStrip == (1ull << 32) * 0xFFFFFFFEull, "arithmetic");

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 1ull << 32);
    EXPECT_EQ(TIFFStripSize64(tif.get()), kStrip);
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 0xFFFFFFFEu), kStrip);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize(tif.get()), 0);
    EXPECT_TRUE(isOnlyDiag(errorsSince(cap_, m), "TIFFStripSize", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVStripSize(tif.get(), 0xFFFFFFFEu), 0);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "TIFFVStripSize", {kOverflow}));

    /* A smaller strip of the same image fits: 2 rows = 2**33 bytes. */
    m = mark(cap_);
    tmsize_t narrow = TIFFVStripSize(tif.get(), 2);
    expectNarrowAgrees(narrow, 1ull << 33, errorsSince(cap_, m));
    EXPECT_TRUE(cap_.warnings().empty());
}

/*
 * A 2**33-byte scanline and 2**32-2 rows overflow uint64_t: both variants
 * report it and return 0.
 */
TEST_P(SizeTest, StripSizeBeyondUint64)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config wide = {16, 8, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), wide, 1u << 29, 0xFFFFFFFEu));

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 1ull << 33);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize64(tif.get()), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize(tif.get()), 0);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 0xFFFFFFFEu), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVStripSize(tif.get(), 0xFFFFFFFEu), 0);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    EXPECT_TRUE(cap_.warnings().empty());
}

/*
 * YCbCr 2x2 with 65535-bit samples, 2**32-3 pixels square: 2**31-1
 * blocks of 6 samples per sampling row (about 1.05e14 bytes) times 2**31-1
 * sampling rows overflows uint64_t.  The scanline itself fits.  (2**32-3
 * is the largest dimension the block count handles; see
 * NearMaxDimensionsCountAsZero.)
 */
TEST_P(SizeTest, YCbCrStripSizeBeyondUint64)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config ycbcr = {0xFFFF, 3, PLANARCONFIG_CONTIG, PHOTOMETRIC_YCBCR};
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), ycbcr, 0xFFFFFFFDu, 0xFFFFFFFDu));
    /* ceil((2**32-3) / 2) = 2**31-1 blocks * 6 samples * 65535 bits / 8. */
    constexpr uint64_t kSamplingRow = (0x7FFFFFFFull * 6 * 0xFFFF + 7) / 8;

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), kSamplingRow / 2);
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 2), kSamplingRow);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize64(tif.get()), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Integer overflow"));
    m = mark(cap_);
    EXPECT_EQ(TIFFStripSize(tif.get()), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Integer overflow"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * Overflow: tile sizes
 * =================================================================== */

/*
 * A 2**32-byte tile row (2**29 pixels of 8 x 8-bit samples) and 2**32-16
 * rows: 2**32 * (2**32-16) = 0xFFFFFFF000000000 fits uint64_t but not
 * tmsize_t.
 */
TEST_P(SizeTest, TileSizeBeyondTmsize)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config wide = {8, 8, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), wide, 16, 16));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 1u << 29, 0xFFFFFFF0u));
    constexpr uint64_t kTile = 0xFFFFFFF000000000ull;
    static_assert(kTile == (1ull << 32) * 0xFFFFFFF0ull, "arithmetic");

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFTileRowSize64(tif.get()), 1ull << 32);
    EXPECT_EQ(TIFFTileSize64(tif.get()), kTile);
    EXPECT_EQ(TIFFVTileSize64(tif.get(), 0xFFFFFFF0u), kTile);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    tmsize_t narrow = TIFFTileRowSize(tif.get());
    expectNarrowAgrees(narrow, 1ull << 32, errorsSince(cap_, m));
    m = mark(cap_);
    EXPECT_EQ(TIFFTileSize(tif.get()), 0);
    EXPECT_TRUE(isOnlyDiag(errorsSince(cap_, m), "TIFFTileSize", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVTileSize(tif.get(), 0xFFFFFFF0u), 0);
    EXPECT_TRUE(isOnlyDiag(errorsSince(cap_, m), "TIFFVTileSize", {kOverflow}));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, TileSizeBeyondUint64)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config wide = {16, 8, PLANARCONFIG_CONTIG, PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), wide, 16, 16));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 1u << 29, 0xFFFFFFF0u));

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFTileRowSize64(tif.get()), 1ull << 33);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    m = mark(cap_);
    EXPECT_EQ(TIFFTileSize64(tif.get()), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFTileSize(tif.get()), 0);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVTileSize64(tif.get(), 0xFFFFFFF0u), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    m = mark(cap_);
    EXPECT_EQ(TIFFVTileSize(tif.get(), 0xFFFFFFF0u), 0);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "_TIFFStrileSize64", {kOverflow}));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, TileRowSizeAtTagMaximaFitsUint64)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    const Config maxed = {0xFFFF, 0xFFFF, PLANARCONFIG_CONTIG,
                          PHOTOMETRIC_MINISBLACK};
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), maxed, 16, 16));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 0xFFFFFFF0u, 16));
    /* (2**32-16) * (2**16-1)**2 bits < 2**64: exact. */
    constexpr uint64_t kRow = (0xFFFFFFF0ull * 0xFFFFull * 0xFFFFull + 7) / 8;

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFTileRowSize64(tif.get()), kRow);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    m = mark(cap_);
    tmsize_t narrow = TIFFTileRowSize(tif.get());
    expectNarrowAgrees(narrow, kRow, errorsSince(cap_, m));
    /* 16 rows of about 2**61 bytes overflow uint64_t. */
    m = mark(cap_);
    EXPECT_EQ(TIFFTileSize64(tif.get()), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Integer overflow"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================
 * Overflow: strip and tile counts and indices
 * =================================================================== */

TEST_P(SizeTest, NumberOfStripsOverflow)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kRgbContig, 1, 0xFFFFFFFEu));
    ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 1));

    /* 2**32-2 strips of one row fit. */
    Mark m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 0xFFFFFFFEu);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /* Times 3 planes does not: 0 with a diagnostic. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_SEPARATE)),
              1);
    m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "TIFFNumberOfStrips", {kOverflow}));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, NumberOfTilesOverflow)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    /* 2**20 x 2**19 pixels in 16x16 tiles: 2**16 * 2**15 = 2**31 tiles. */
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbContig, 1u << 20, 1u << 19));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));

    Mark m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 1u << 31);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /* Times 3 planes overflows uint32_t. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_SEPARATE)),
              1);
    m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "TIFFNumberOfTiles", {kOverflow}));

    /*
     * (2**32-17) x (2**32-17) pixels: 2**28-1 tiles each way, whose
     * product overflows uint32_t within one plane.
     */
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, 0xFFFFFFEFu, 0xFFFFFFEFu));
    m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "TIFFNumberOfTiles", {kOverflow}));
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_P(SizeTest, ComputeTileOverflow)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);
    /* 2**31 tiles per plane, 3 separate planes. */
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kRgbSeparate, 1u << 20, 1u << 19));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));

    /* Plane 1 starts at tile 2**31, and its last tile is 2**32-1. */
    Mark m = mark(cap_);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 1), 1u << 31);
    EXPECT_EQ(TIFFComputeTile(tif.get(), (1u << 20) - 1, (1u << 19) - 1, 0, 1),
              0xFFFFFFFFu);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /* Plane 2 starts at 2**32: an overflow, reported, returning 0. */
    m = mark(cap_);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 2), 0u);
    EXPECT_TRUE(
        isOnlyDiag(errorsSince(cap_, m), "TIFFComputeTile", {kOverflow}));

    /*
     * With (2**28-1)**2 tiles per plane, the tile count overflows, so
     * every coordinate gives 0 with a diagnostic, even (0, 0) whose tile
     * would be 0 anyway.
     */
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, 0xFFFFFFEFu, 0xFFFFFFEFu));
    m = mark(cap_);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 0), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Integer overflow"));
    m = mark(cap_);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 32, 0, 0, 0), 0u);
    EXPECT_TRUE(anyContains(errorsSince(cap_, m), "Integer overflow"));
    EXPECT_TRUE(cap_.warnings().empty());
}

/*
 * SURPRISE (likely library bug): the library divides dimensions into
 * blocks, strips and tiles with a rounding-up division that returns 0,
 * rather than the true count, when the dimension is within the divisor of
 * 2**32 (2**32-1 rows in strips of 1, 2**32-2 or more pixels in YCbCr
 * blocks of 2, 2**32-16 or more pixels in tiles of 16).  The counts and
 * sizes built from it are then 0, mostly without a diagnostic.  The value
 * is never wrapped, but a valid count is silently replaced by 0.
 */
TEST_P(SizeTest, NearMaxDimensionsCountAsZero)
{
    ScratchTiff tif(mem_, cap_, GetParam().mode);
    ASSERT_NE(tif.get(), nullptr);

    /* 2**32-1 rows in strips of 1 row: 0 strips, not 2**32-1. */
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kGrey8, 1, 0xFFFFFFFFu));
    ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 1));
    Mark m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 0u);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /*
     * YCbCr 2x2, 10 pixels wide and 2**32-1 rows: the 2**31 sampling rows
     * of the whole-image strip count as 0, so the strip size is 0 without
     * a diagnostic (true size 2**31 * 30 bytes).
     */
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kYCbCr22, 10, 0xFFFFFFFFu));
    ASSERT_NO_FATAL_FAILURE(setRowsPerStrip(tif.get(), 0xFFFFFFFFu));
    m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 15u);
    EXPECT_EQ(TIFFStripSize64(tif.get()), 0u);
    EXPECT_EQ(TIFFStripSize(tif.get()), 0);
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 0xFFFFFFFEu), 0u);
    /* One row fewer is counted correctly: 2**31-1 sampling rows. */
    EXPECT_EQ(TIFFVStripSize64(tif.get(), 0xFFFFFFFDu), 0x7FFFFFFFull * 30);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /*
     * YCbCr 2x2, 2**32-1 pixels wide: 0 blocks per row, so the scanline
     * size is 0, which is reported as a zero scanline.
     */
    ASSERT_NO_FATAL_FAILURE(setConfig(tif.get(), kYCbCr22, 0xFFFFFFFFu, 2));
    m = mark(cap_);
    EXPECT_EQ(TIFFScanlineSize64(tif.get()), 0u);
    EXPECT_TRUE(
        anyContains(errorsSince(cap_, m), "Computed scanline size is zero"));
    /* The raster scanline ignores subsampling and is exact. */
    m = mark(cap_);
    EXPECT_EQ(TIFFRasterScanlineSize64(tif.get()), 0xFFFFFFFFull * 3);
    EXPECT_TRUE(errorsSince(cap_, m).empty());

    /*
     * 2**32-1 pixels square in 16x16 tiles: 0 tiles each way, so 0 tiles
     * in all, and TIFFComputeTile() ignores y (x / 16 is still added).
     */
    ASSERT_NO_FATAL_FAILURE(
        setConfig(tif.get(), kGrey8, 0xFFFFFFFFu, 0xFFFFFFFFu));
    ASSERT_NO_FATAL_FAILURE(setTileSize(tif.get(), 16, 16));
    m = mark(cap_);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 0, 0, 0), 0u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 32, 0, 0, 0), 2u);
    EXPECT_EQ(TIFFComputeTile(tif.get(), 0, 32, 0, 0), 0u);
    EXPECT_TRUE(errorsSince(cap_, m).empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================== */
/* ported from test/test_negative_size_args.c                            */
/*                                                                       */
/* Size arguments other than -1 must not be negative in the strip and    */
/* tile read and write APIs, and in TIFFReadFromUserBuffer() for its     */
/* output size: a negative size is refused and the caller buffer is not  */
/* touched.  In the read APIs -1 keeps its whole-strip/-tile meaning;    */
/* the raw writers and the user-buffer output size have no sentinel and  */
/* reject every negative value, -1 included.  (The program's comment     */
/* said it tested -1 and -100 on TIFFWriteRawStrip for classic files,    */
/* but its code only tested -1 there; the port follows the code.)        */
/* ===================================================================== */

namespace
{

constexpr int kNegWidth = 64;
constexpr int kNegLength = 64;
constexpr int kNegDataSize = kNegWidth * kNegLength;
constexpr int kNegSmallSize = 64;
constexpr int kNegGuard = 64;
constexpr uint8_t kNegGuardByte = 0xA5;
constexpr uint8_t kNegPattern = 0x3C;

std::vector<uint8_t> negativeSizeImage()
{
    std::vector<uint8_t> image(kNegDataSize);
    uint32_t x = 12345u;
    for (size_t i = 0; i < image.size(); i++)
    {
        x = x * 1103515245u + 12345u;
        image[i] = (uint8_t)(x >> 16);
    }
    return image;
}

void setNegativeSizeTags(TIFF *tif)
{
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, (uint32_t)kNegWidth);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, (uint32_t)kNegLength);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, (uint16_t)8);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
}

/* Write the image as one strip or one tile. */
void makeNegativeSizeFile(MemoryTiff &mem, ErrorCapture &cap, bool tiled)
{
    const std::vector<uint8_t> image = negativeSizeImage();
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    setNegativeSizeTags(t);
    if (tiled)
    {
        TIFFSetField(t, TIFFTAG_TILEWIDTH, (uint32_t)kNegWidth);
        TIFFSetField(t, TIFFTAG_TILELENGTH, (uint32_t)kNegLength);
        ASSERT_EQ(TIFFWriteEncodedTile(t, 0,
                                       const_cast<uint8_t *>(image.data()),
                                       (tmsize_t)kNegDataSize),
                  (tmsize_t)kNegDataSize);
    }
    else
    {
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, (uint32_t)kNegLength);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0,
                                        const_cast<uint8_t *>(image.data()),
                                        (tmsize_t)kNegDataSize),
                  (tmsize_t)kNegDataSize);
    }
}

/* A small buffer filled with the pattern, followed by guard bytes. */
std::vector<uint8_t> guardedPatternBuffer(size_t size)
{
    std::vector<uint8_t> buf(size + kNegGuard);
    memset(buf.data(), kNegPattern, size);
    memset(buf.data() + size, kNegGuardByte, kNegGuard);
    return buf;
}

::testing::AssertionResult bufferUntouched(const std::vector<uint8_t> &buf,
                                           size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        if (buf[i] != kNegPattern)
        {
            return ::testing::AssertionFailure()
                   << "byte " << i << " of the caller buffer was written";
        }
    }
    for (size_t i = 0; i < kNegGuard; i++)
    {
        if (buf[size + i] != kNegGuardByte)
        {
            return ::testing::AssertionFailure()
                   << "guard byte " << i << " was written";
        }
    }
    return ::testing::AssertionSuccess();
}

} // namespace

TEST(NegativeSizeArgs, EncodedReadsRefuseNegativeSizes)
{
    for (const bool tiled : {false, true})
    {
        SCOPED_TRACE(tiled ? "tiled" : "striped");
        MemoryTiff mem;
        ErrorCapture cap;
        ASSERT_NO_FATAL_FAILURE(makeNegativeSizeFile(mem, cap, tiled));
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        std::vector<uint8_t> small = guardedPatternBuffer(kNegSmallSize);
        const tmsize_t r =
            tiled ? TIFFReadEncodedTile(t, 0, small.data(), (tmsize_t)-2)
                  : TIFFReadEncodedStrip(t, 0, small.data(), (tmsize_t)-2);
        EXPECT_EQ(r, (tmsize_t)-1) << "size -2 was accepted";
        EXPECT_TRUE(bufferUntouched(small, kNegSmallSize));

        std::vector<uint8_t> full = guardedPatternBuffer(kNegDataSize);
        const tmsize_t ctrl =
            tiled ? TIFFReadEncodedTile(t, 0, full.data(), (tmsize_t)-1)
                  : TIFFReadEncodedStrip(t, 0, full.data(), (tmsize_t)-1);
        EXPECT_EQ(ctrl, (tmsize_t)kNegDataSize) << "the size -1 control failed";
    }
}

TEST(NegativeSizeArgs, RawReadsRefuseNegativeSizes)
{
    for (const bool tiled : {false, true})
    {
        SCOPED_TRACE(tiled ? "tiled" : "striped");
        MemoryTiff mem;
        ErrorCapture cap;
        ASSERT_NO_FATAL_FAILURE(makeNegativeSizeFile(mem, cap, tiled));
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        std::vector<uint8_t> small = guardedPatternBuffer(kNegSmallSize);
        const tmsize_t r =
            tiled ? TIFFReadRawTile(t, 0, small.data(), (tmsize_t)-2)
                  : TIFFReadRawStrip(t, 0, small.data(), (tmsize_t)-2);
        EXPECT_EQ(r, (tmsize_t)-1) << "size -2 was accepted";
        EXPECT_TRUE(bufferUntouched(small, kNegSmallSize));

        std::vector<uint8_t> full = guardedPatternBuffer(kNegDataSize);
        const tmsize_t ctrl =
            tiled ? TIFFReadRawTile(t, 0, full.data(), (tmsize_t)-1)
                  : TIFFReadRawStrip(t, 0, full.data(), (tmsize_t)-1);
        EXPECT_EQ(ctrl, (tmsize_t)kNegDataSize) << "the size -1 control failed";
    }
}

TEST(NegativeSizeArgs, UserBufferOutputRefusesEveryNegativeSize)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(makeNegativeSizeFile(mem, cap, false));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    std::vector<uint8_t> in(kNegDataSize);
    ASSERT_EQ(TIFFReadRawStrip(t, 0, in.data(), (tmsize_t)kNegDataSize),
              (tmsize_t)kNegDataSize);

    /* Output sizes -2 and -1 have no sentinel here: both are refused. */
    for (const tmsize_t bad : {(tmsize_t)-2, (tmsize_t)-1})
    {
        SCOPED_TRACE((long)bad);
        std::vector<uint8_t> small = guardedPatternBuffer(kNegSmallSize);
        EXPECT_EQ(TIFFReadFromUserBuffer(t, 0, in.data(),
                                         (tmsize_t)kNegDataSize, small.data(),
                                         bad),
                  0)
            << "a negative output size was accepted";
        EXPECT_TRUE(bufferUntouched(small, kNegSmallSize));
    }
    std::vector<uint8_t> full = guardedPatternBuffer(kNegDataSize);
    EXPECT_EQ(TIFFReadFromUserBuffer(t, 0, in.data(), (tmsize_t)kNegDataSize,
                                     full.data(), (tmsize_t)kNegDataSize),
              1)
        << "the positive control failed";
}

TEST(NegativeSizeArgs, RawWritersRefuseNegativeSizes)
{
    std::vector<uint8_t> image = negativeSizeImage();
    const std::vector<uint8_t> pristine = image;

    {
        /* BigTIFF raw strip write with -100. */
        MemoryTiff mem;
        ErrorCapture cap;
        TiffPtr tif = adopt(mem.open("w8", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        setNegativeSizeTags(t);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, (uint32_t)kNegLength);
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, image.data(), (tmsize_t)-100),
                  (tmsize_t)-1)
            << "TIFFWriteRawStrip (BigTIFF) accepted a negative count";
        EXPECT_EQ(image, pristine);
    }
    {
        /* Classic raw strip write: -1 is refused and a positive write
         * still succeeds afterwards. */
        MemoryTiff mem;
        ErrorCapture cap;
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        setNegativeSizeTags(t);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, (uint32_t)kNegLength);
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, image.data(), (tmsize_t)-1),
                  (tmsize_t)-1)
            << "TIFFWriteRawStrip accepted size -1";
        EXPECT_EQ(image, pristine);
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, image.data(), (tmsize_t)kNegDataSize),
                  (tmsize_t)kNegDataSize)
            << "the positive control failed after a rejected write";
    }
    {
        /* Raw tile write: -1 and -100 are refused, then a positive write
         * succeeds. */
        MemoryTiff mem;
        ErrorCapture cap;
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        setNegativeSizeTags(t);
        TIFFSetField(t, TIFFTAG_TILEWIDTH, (uint32_t)kNegWidth);
        TIFFSetField(t, TIFFTAG_TILELENGTH, (uint32_t)kNegLength);
        for (const tmsize_t bad : {(tmsize_t)-1, (tmsize_t)-100})
        {
            EXPECT_EQ(TIFFWriteRawTile(t, 0, image.data(), bad), (tmsize_t)-1)
                << "TIFFWriteRawTile accepted size " << (long)bad;
            EXPECT_EQ(image, pristine);
        }
        EXPECT_EQ(TIFFWriteRawTile(t, 0, image.data(), (tmsize_t)kNegDataSize),
                  (tmsize_t)kNegDataSize)
            << "the positive control failed after a rejected write";
    }
}

} // namespace
