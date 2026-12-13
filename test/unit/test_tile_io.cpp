/*
 * Black-box tests for tile I/O (tif_read.c, tif_write.c, tif_tile.c,
 * tif_open.c): TIFFReadEncodedTile, TIFFWriteEncodedTile, TIFFReadRawTile,
 * TIFFWriteRawTile, TIFFReadTile, TIFFWriteTile and TIFFCurrentTile.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every pixel inside the image holds a value computed from its (row,
 * column, sample) position, so that a misplaced tile, row or plane is
 * detected exactly.  The image sizes are not tile multiples, so the right
 * and bottom tiles extend past the image; the bytes of those tiles outside
 * the image (the padding) hold a separate pattern that also depends on the
 * tile number.  The images are 8-bit and uncompressed, so no byte swapping
 * or coding is involved.
 *
 * The wrong-layout errors are covered here in both directions: strip calls
 * on a tiled image and tile calls on a stripped image.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, except in
 * TileIOGeometry.TileTagsSetOnWriteHandle, which needs a real file, and every
 * handle is opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <ostream>
#include <random>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* The value TIFFCurrentTile() reports when no tile is current. */
constexpr uint32_t kNoTile = static_cast<uint32_t>(-1);

/* The size argument that asks TIFFRead{Encoded,Raw}Tile for everything. */
constexpr tmsize_t kWholeTile = static_cast<tmsize_t>(-1);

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

bool allEqual(const std::vector<uint8_t> &v, size_t from, uint8_t value)
{
    return std::all_of(v.begin() + static_cast<std::ptrdiff_t>(from), v.end(),
                       [value](uint8_t b) { return b == value; });
}

/* ===================================================================
 * Image configurations and pixel patterns
 * =================================================================== */

struct Config
{
    const char *label;
    uint32_t width;
    uint32_t length;
    uint16_t spp;
    uint16_t planar;
    uint32_t tileWidth;
    uint32_t tileLength;
};

/*
 * 40x24 pixels with 16x16 tiles: 3x2 tiles per plane, where the right
 * column of tiles holds 8 image columns and the bottom row 8 image rows.
 * 40x40 pixels with 32x32 tiles: 2x2 tiles per plane, with 8-pixel-wide
 * edge tiles.
 */
const Config kGrey16 = {"Grey16", 40, 24, 1, PLANARCONFIG_CONTIG, 16, 16};
const Config kRgbContig16 = {"RgbContig16",       40, 24, 3,
                             PLANARCONFIG_CONTIG, 16, 16};
const Config kRgbSeparate16 = {"RgbSeparate16",       40, 24, 3,
                               PLANARCONFIG_SEPARATE, 16, 16};
const Config kGrey32 = {"Grey32", 40, 40, 1, PLANARCONFIG_CONTIG, 32, 32};
const Config kRgbContig32 = {"RgbContig32",       40, 40, 3,
                             PLANARCONFIG_CONTIG, 32, 32};
const Config kRgbSeparate32 = {"RgbSeparate32",       40, 40, 3,
                               PLANARCONFIG_SEPARATE, 32, 32};

void PrintTo(const Config &c, std::ostream *os) { *os << c.label; }

uint16_t planes(const Config &c)
{
    return c.planar == PLANARCONFIG_SEPARATE ? c.spp : uint16_t{1};
}

uint32_t tilesAcross(const Config &c)
{
    return (c.width + c.tileWidth - 1) / c.tileWidth;
}

uint32_t tilesDown(const Config &c)
{
    return (c.length + c.tileLength - 1) / c.tileLength;
}

uint32_t tilesPerPlane(const Config &c)
{
    return tilesAcross(c) * tilesDown(c);
}

uint32_t numTiles(const Config &c) { return tilesPerPlane(c) * planes(c); }

/* Samples stored per pixel in one tile (all samples, or one plane). */
uint16_t tileSpp(const Config &c)
{
    return c.planar == PLANARCONFIG_CONTIG ? c.spp : uint16_t{1};
}

/* Size of every tile, edge tiles included, as TIFFTileSize() reports it. */
size_t tileBytes(const Config &c)
{
    return size_t{c.tileWidth} * c.tileLength * tileSpp(c);
}

/* The tile number of the tile at (column tx, row ty) of the given plane. */
uint32_t tileAt(const Config &c, uint32_t tx, uint32_t ty, uint16_t plane)
{
    return plane * tilesPerPlane(c) + ty * tilesAcross(c) + tx;
}

/* The value of one sample: distinct per row, column and sample. */
uint8_t pixel(uint32_t row, uint32_t col, uint16_t sample)
{
    return static_cast<uint8_t>((row * 37u + col * 11u + sample * 79u + 5u) &
                                0xFFu);
}

/* The value of one padding sample, outside the image, in the given tile. */
uint8_t padding(uint32_t tile, uint32_t r, uint32_t col, uint16_t sample)
{
    return static_cast<uint8_t>(
        (0xA3u + tile * 29u + r * 7u + col * 3u + sample * 13u) & 0xFFu);
}

/* The full contents of the given (raw) tile, padding included. */
std::vector<uint8_t> expectedTile(const Config &c, uint32_t tile)
{
    const uint16_t plane = static_cast<uint16_t>(tile / tilesPerPlane(c));
    const uint32_t t = tile % tilesPerPlane(c);
    const uint32_t row0 = (t / tilesAcross(c)) * c.tileLength;
    const uint32_t col0 = (t % tilesAcross(c)) * c.tileWidth;
    std::vector<uint8_t> buf;
    buf.reserve(tileBytes(c));
    for (uint32_t r = 0; r < c.tileLength; r++)
    {
        for (uint32_t col = 0; col < c.tileWidth; col++)
        {
            for (uint16_t i = 0; i < tileSpp(c); i++)
            {
                const uint16_t s = c.planar == PLANARCONFIG_CONTIG ? i : plane;
                const bool inside = row0 + r < c.length && col0 + col < c.width;
                buf.push_back(inside ? pixel(row0 + r, col0 + col, s)
                                     : padding(tile, r, col, s));
            }
        }
    }
    return buf;
}

/* Set the tags for a tiled 8-bit uncompressed image. */
void setImage(TIFF *tif, const Config &c)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, c.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, c.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c.spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(c.spp == 3
                                                     ? PHOTOMETRIC_RGB
                                                     : PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, c.planar), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, c.tileWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, c.tileLength), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
}

/* Write every tile, in order, with TIFFWriteEncodedTile. */
void writeTiles(TIFF *tif, const Config &c)
{
    for (uint32_t t = 0; t < numTiles(c); t++)
    {
        auto buf = expectedTile(c, t);
        ASSERT_EQ(TIFFWriteEncodedTile(tif, t, buf.data(),
                                       static_cast<tmsize_t>(buf.size())),
                  static_cast<tmsize_t>(buf.size()))
            << "tile " << t;
    }
}

/* Create a complete tiled image in mt with TIFFWriteEncodedTile. */
void writeImage(MemoryTiff &mt, const char *mode, const Config &c)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    ASSERT_NO_FATAL_FAILURE(writeTiles(tif.get(), c));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Read a tile with TIFFReadEncodedTile(size -1) into a poisoned buffer
 * larger than a tile, and compare.
 */
void expectTile(TIFF *tif, const Config &c, uint32_t tile)
{
    const auto expected = expectedTile(c, tile);
    std::vector<uint8_t> buf(tileBytes(c) + 16, 0xEE);
    ASSERT_EQ(TIFFReadEncodedTile(tif, tile, buf.data(), kWholeTile),
              static_cast<tmsize_t>(expected.size()))
        << "tile " << tile;
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()))
        << "tile " << tile;
    /* Nothing is written past the tile. */
    EXPECT_TRUE(allEqual(buf, expected.size(), 0xEE)) << "tile " << tile;
}

/* Read every tile and compare. */
void expectImage(MemoryTiff &mt, const Config &c)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFIsTiled(tif.get()), 1);
    ASSERT_EQ(TIFFNumberOfTiles(tif.get()), numTiles(c));
    ASSERT_EQ(TIFFTileSize(tif.get()), static_cast<tmsize_t>(tileBytes(c)));
    for (uint32_t t = 0; t < numTiles(c); t++)
    {
        ASSERT_NO_FATAL_FAILURE(expectTile(tif.get(), c, t));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Read the raw bytes of a tile, which must succeed. */
std::vector<uint8_t> readRaw(TIFF *tif, uint32_t tile)
{
    const uint64_t count = TIFFGetStrileByteCount(tif, tile);
    std::vector<uint8_t> raw(static_cast<size_t>(count));
    const tmsize_t n = TIFFReadRawTile(tif, tile, raw.data(), kWholeTile);
    EXPECT_EQ(n, static_cast<tmsize_t>(count)) << "tile " << tile;
    if (n < 0)
    {
        raw.clear();
    }
    return raw;
}

/*
 * A coordinate inside the given tile that is not its corner: the middle of
 * the part of the tile inside the image.
 */
void midTile(const Config &c, uint32_t tile, uint32_t &x, uint32_t &y)
{
    const uint32_t t = tile % tilesPerPlane(c);
    const uint32_t col0 = (t % tilesAcross(c)) * c.tileWidth;
    const uint32_t row0 = (t / tilesAcross(c)) * c.tileLength;
    x = col0 + (std::min(c.tileWidth, c.width - col0) / 2);
    y = row0 + (std::min(c.tileLength, c.length - row0) / 2);
}

const Config kAllConfigs[] = {kGrey16, kRgbContig16, kRgbSeparate16,
                              kGrey32, kRgbContig32, kRgbSeparate32};

std::string configName(const ::testing::TestParamInfo<Config> &info)
{
    return info.param.label;
}

/* ===================================================================
 * Encoded round trip by tile number
 * =================================================================== */

struct Variant
{
    const char *name;
    const char *mode;
};

/* A vector rather than an array: Coverity misreads ValuesIn() over several
 * arrays in one file as an overrun. */
std::vector<Variant> variants()
{
    return {
        {"ClassicLE", "wl"},
        {"ClassicBE", "wb"},
        {"BigTiffLE", "w8l"},
        {"BigTiffBE", "w8b"},
    };
}

void PrintTo(const Variant &v, std::ostream *os) { *os << v.name; }

class EncodedRoundTrip
    : public ::testing::TestWithParam<std::tuple<Config, Variant>>
{
};

/*
 * TIFFWriteEncodedTile returns the byte count it was given, and
 * TIFFReadEncodedTile with size -1 returns every tile in full.  Edge tiles
 * are full-size: their padding bytes, outside the image, are stored and
 * read back as written.
 */
TEST_P(EncodedRoundTrip, EveryTileReadsBack)
{
    const Config &c = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, v.mode, c));
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

INSTANTIATE_TEST_SUITE_P(
    TileIO, EncodedRoundTrip,
    ::testing::Combine(::testing::ValuesIn(kAllConfigs),
                       ::testing::ValuesIn(variants())),
    [](const ::testing::TestParamInfo<EncodedRoundTrip::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/* ===================================================================
 * Tiles by (x, y, z, sample) coordinate
 * =================================================================== */

class Coordinates : public ::testing::TestWithParam<Config>
{
};

/*
 * TIFFWriteTile addresses the tile containing (x, y) for the given sample
 * (plane): writing every tile from a mid-tile coordinate produces the same
 * file contents as writing by tile number, and the tile is the one
 * TIFFComputeTile reports.
 */
TEST_P(Coordinates, WriteTileAtMidTileCoordinate)
{
    const Config &c = GetParam();
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        /* Write in reverse order, so that the order is not implied. */
        for (uint32_t t = numTiles(c); t-- > 0;)
        {
            uint32_t x = 0;
            uint32_t y = 0;
            midTile(c, t, x, y);
            const uint16_t s = static_cast<uint16_t>(t / tilesPerPlane(c));
            ASSERT_EQ(TIFFComputeTile(tif.get(), x, y, 0, s), t);
            auto buf = expectedTile(c, t);
            ASSERT_EQ(TIFFWriteTile(tif.get(), buf.data(), x, y, 0, s),
                      static_cast<tmsize_t>(tileBytes(c)))
                << "tile " << t;
            EXPECT_EQ(TIFFCurrentTile(tif.get()), t);
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

/*
 * TIFFReadTile returns the tile containing (x, y) for the given sample: the
 * tile's corner, a mid-tile coordinate and the last image pixel of the tile
 * all read the same tile as TIFFReadEncodedTile of the TIFFComputeTile
 * number.  A separate-plane image returns a different, independent plane
 * for each sample.
 */
TEST_P(Coordinates, ReadTileAtAnyCoordinateInTile)
{
    const Config &c = GetParam();
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t t = 0; t < numTiles(c); t++)
    {
        const uint16_t s = static_cast<uint16_t>(t / tilesPerPlane(c));
        const uint32_t tp = t % tilesPerPlane(c);
        const uint32_t col0 = (tp % tilesAcross(c)) * c.tileWidth;
        const uint32_t row0 = (tp / tilesAcross(c)) * c.tileLength;
        uint32_t midX = 0;
        uint32_t midY = 0;
        midTile(c, t, midX, midY);
        const uint32_t lastX = std::min(col0 + c.tileWidth, c.width) - 1;
        const uint32_t lastY = std::min(row0 + c.tileLength, c.length) - 1;
        const uint32_t coords[3][2] = {
            {col0, row0}, {midX, midY}, {lastX, lastY}};
        const auto expected = expectedTile(c, t);
        for (const auto &xy : coords)
        {
            ASSERT_EQ(TIFFComputeTile(tif.get(), xy[0], xy[1], 0, s), t);
            std::vector<uint8_t> buf(tileBytes(c) + 16, 0xEE);
            ASSERT_EQ(TIFFReadTile(tif.get(), buf.data(), xy[0], xy[1], 0, s),
                      static_cast<tmsize_t>(tileBytes(c)))
                << "tile " << t << " at " << xy[0] << "," << xy[1];
            EXPECT_TRUE(
                std::equal(expected.begin(), expected.end(), buf.begin()))
                << "tile " << t << " at " << xy[0] << "," << xy[1];
            EXPECT_TRUE(allEqual(buf, expected.size(), 0xEE));
            EXPECT_EQ(TIFFCurrentTile(tif.get()), t);
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(TileIO, Coordinates, ::testing::ValuesIn(kAllConfigs),
                         configName);

/*
 * With separate planes, the sample argument selects the plane: the same
 * (x, y) reads a different tile for each sample, holding just that sample,
 * and rewriting one plane's tile leaves the other planes unchanged.
 */
TEST(TileIOPlanes, SampleSelectsIndependentPlane)
{
    const Config c = kRgbSeparate16;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        ASSERT_NO_FATAL_FAILURE(writeTiles(tif.get(), c));
        /* Overwrite the green tile at (20, 5) with zeros. */
        std::vector<uint8_t> zeros(tileBytes(c), 0);
        ASSERT_EQ(TIFFWriteTile(tif.get(), zeros.data(), 20, 5, 0, 1),
                  static_cast<tmsize_t>(tileBytes(c)));
        EXPECT_EQ(TIFFCurrentTile(tif.get()), tileAt(c, 1, 0, 1));
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint16_t s = 0; s < c.spp; s++)
    {
        const uint32_t t = tileAt(c, 1, 0, s);
        EXPECT_EQ(TIFFComputeTile(tif.get(), 20, 5, 0, s), t);
        std::vector<uint8_t> buf(tileBytes(c), 0xEE);
        ASSERT_EQ(TIFFReadTile(tif.get(), buf.data(), 20, 5, 0, s),
                  static_cast<tmsize_t>(tileBytes(c)))
            << "sample " << s;
        if (s == 1)
        {
            EXPECT_EQ(buf, std::vector<uint8_t>(tileBytes(c), 0))
                << "sample " << s;
        }
        else
        {
            EXPECT_EQ(buf, expectedTile(c, t)) << "sample " << s;
        }
    }
    /* The neighbouring green tiles are untouched. */
    ASSERT_NO_FATAL_FAILURE(expectTile(tif.get(), c, tileAt(c, 0, 0, 1)));
    ASSERT_NO_FATAL_FAILURE(expectTile(tif.get(), c, tileAt(c, 2, 0, 1)));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * With contiguous samples the sample argument is not used (as
 * documented): any sample reads the same tile, holding all samples.
 */
TEST(TileIOPlanes, ContigIgnoresSample)
{
    const Config c = kRgbContig16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t t = tileAt(c, 2, 1, 0);
    for (uint16_t s : {uint16_t{0}, uint16_t{2}, uint16_t{7}})
    {
        EXPECT_EQ(TIFFComputeTile(tif.get(), 35, 20, 0, s), t);
        std::vector<uint8_t> buf(tileBytes(c), 0xEE);
        ASSERT_EQ(TIFFReadTile(tif.get(), buf.data(), 35, 20, 0, s),
                  static_cast<tmsize_t>(tileBytes(c)))
            << "sample " << s;
        EXPECT_EQ(buf, expectedTile(c, t)) << "sample " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A coordinate outside the image, or a sample outside a separate-plane
 * image, fails TIFFReadTile and TIFFWriteTile with a diagnostic and leaves
 * the buffer untouched.
 */
TEST(TileIOCoordinates, OutOfRangeCoordinatesFail)
{
    const Config c = kRgbSeparate16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));
    const std::vector<uint8_t> before = mt.data();

    struct Case
    {
        uint32_t x;
        uint32_t y;
        uint32_t z;
        uint16_t s;
        const char *message;
    };
    const Case cases[] = {
        {c.width, 0, 0, 0, "Col out of range"},
        {0, c.length, 0, 0, "Row out of range"},
        {0, 0, 1, 0, "Depth out of range"},
        {0, 0, 0, c.spp, "Sample out of range"},
    };

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (const Case &k : cases)
        {
            std::vector<uint8_t> buf(tileBytes(c), 0xEE);
            const Mark m = mark(cap);
            EXPECT_EQ(TIFFReadTile(tif.get(), buf.data(), k.x, k.y, k.z, k.s),
                      -1)
                << k.message;
            EXPECT_TRUE(anyContains(errorsSince(cap, m), k.message))
                << k.message;
            EXPECT_EQ(warningsSince(cap, m), 0u);
            EXPECT_EQ(buf, std::vector<uint8_t>(tileBytes(c), 0xEE));
        }
        EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
    }

    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    for (const Case &k : cases)
    {
        auto buf = expectedTile(c, 0);
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFWriteTile(tif.get(), buf.data(), k.x, k.y, k.z, k.s), -1)
            << k.message;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), k.message)) << k.message;
        EXPECT_EQ(warningsSince(cap, m), 0u);
    }
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
    /* The handle remains usable. */
    ASSERT_NO_FATAL_FAILURE(writeTiles(tif.get(), c));
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 4u);
    EXPECT_TRUE(cap.warnings().empty());
    EXPECT_EQ(mt.data(), before);
}

/* ===================================================================
 * Encoder failures
 * =================================================================== */

/*
 * A compression scheme with no registered codec is accepted by
 * TIFFSetField(), but has no encoder.  TIFFWriteEncodedTile() and
 * TIFFWriteTile() fail with -1 rather than returning the input byte count
 * with nothing stored (issue #974).
 */
TEST(TileIOEncoderFailure, UnregisteredSchemeFails)
{
    const uint16_t scheme = 65000;
    ASSERT_EQ(TIFFFindCODEC(scheme), nullptr);
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 32), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
        1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, scheme), 1);

    std::vector<uint8_t> buf(static_cast<size_t>(TIFFTileSize(tif.get())),
                             0x5A);
    ASSERT_EQ(buf.size(), 256u);
    size_t before = cap.errors().size();
    EXPECT_EQ(TIFFWriteEncodedTile(tif.get(), 0, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              -1);
    ASSERT_GT(cap.errors().size(), before);
    EXPECT_NE(cap.errors().back().find("tile encoding is not implemented"),
              std::string::npos);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), 0u);

    before = cap.errors().size();
    EXPECT_EQ(TIFFWriteTile(tif.get(), buf.data(), 16, 0, 0, 0), -1);
    ASSERT_GT(cap.errors().size(), before);
    EXPECT_NE(cap.errors().back().find("tile encoding is not implemented"),
              std::string::npos);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 1), 0u);
}

/* ===================================================================
 * TIFFReadEncodedTile size handling and range
 * =================================================================== */

/*
 * An explicit size smaller than the tile returns that many bytes, which are
 * the start of the tile; the rest of the buffer is untouched.
 */
TEST(TileIOReadEncoded, ShortSizeTruncates)
{
    const Config c = kRgbContig16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const auto expected = expectedTile(c, 4);
    const tmsize_t want = 50;
    std::vector<uint8_t> buf(tileBytes(c), 0xEE);
    EXPECT_EQ(TIFFReadEncodedTile(tif.get(), 4, buf.data(), want), want);
    EXPECT_TRUE(
        std::equal(expected.begin(), expected.begin() + want, buf.begin()));
    EXPECT_TRUE(allEqual(buf, static_cast<size_t>(want), 0xEE));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An explicit size larger than the tile returns just the tile size, also
 * for an edge tile; the bytes past the tile are untouched.
 */
TEST(TileIOReadEncoded, OversizeReturnsTileSize)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t last = numTiles(c) - 1;
    const auto expected = expectedTile(c, last);
    std::vector<uint8_t> buf(tileBytes(c) + 32, 0xEE);
    EXPECT_EQ(TIFFReadEncodedTile(tif.get(), last, buf.data(),
                                  static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(tileBytes(c)));
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()));
    EXPECT_TRUE(allEqual(buf, tileBytes(c), 0xEE));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * The bottom-right edge tile holds only 8x8 image pixels of its 16x16, yet
 * is stored and returned at full tile size; its padding is what was
 * written.
 */
TEST(TileIOReadEncoded, EdgeTilePaddingRoundTrips)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t corner = tileAt(c, 2, 1, 0);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), corner), tileBytes(c));
    std::vector<uint8_t> buf(tileBytes(c), 0xEE);
    /* kWholeTile is the size argument, not a tile number. */
    /* NOLINTNEXTLINE(readability-suspicious-call-argument) */
    ASSERT_EQ(TIFFReadEncodedTile(tif.get(), corner, buf.data(), kWholeTile),
              static_cast<tmsize_t>(tileBytes(c)));
    /* Row 3, column 12 of the tile is image pixel (19, 44): padding. */
    EXPECT_EQ(buf[3 * c.tileWidth + 12], padding(corner, 3, 12, 0));
    /* Row 12, column 3 is image pixel (28, 35): padding. */
    EXPECT_EQ(buf[12 * c.tileWidth + 3], padding(corner, 12, 3, 0));
    /* Row 7, column 7 is image pixel (23, 39): the last in the image. */
    EXPECT_EQ(buf[7 * c.tileWidth + 7], pixel(23, 39, 0));
    EXPECT_EQ(buf, expectedTile(c, corner));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* A tile number at or past the end fails with a diagnostic. */
TEST(TileIOReadEncoded, TileOutOfRangeFails)
{
    const Config c = kRgbSeparate16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> buf(tileBytes(c), 0xEE);
    for (uint32_t tile : {numTiles(c), 0xFFFFFFFFu})
    {
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFReadEncodedTile(tif.get(), tile, buf.data(), kWholeTile),
                  -1)
            << "tile " << tile;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), "Tile out of range"))
            << "tile " << tile;
        EXPECT_EQ(warningsSince(cap, m), 0u);
    }
    EXPECT_EQ(buf, std::vector<uint8_t>(tileBytes(c), 0xEE));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
    /* The handle remains usable. */
    ASSERT_NO_FATAL_FAILURE(expectTile(tif.get(), c, numTiles(c) - 1));
}

/* ===================================================================
 * TIFFWriteEncodedTile
 * =================================================================== */

/*
 * Rewriting a tile replaces its data (here with the same size, so it is
 * rewritten in place).
 */
TEST(TileIOWriteEncoded, RewrittenTileReadsBack)
{
    const Config c = kRgbContig32;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        /* Write tile 3 first with the wrong (tile 0) content. */
        auto wrong = expectedTile(c, 0);
        ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), 3, wrong.data(),
                                       static_cast<tmsize_t>(wrong.size())),
                  static_cast<tmsize_t>(wrong.size()));
        ASSERT_NO_FATAL_FAILURE(writeTiles(tif.get(), c));
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

/*
 * A size larger than the tile is clamped: just one tile is written and its
 * size returned.
 */
TEST(TileIOWriteEncoded, OversizeClampsToTileSize)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        for (uint32_t t = 0; t < numTiles(c); t++)
        {
            auto buf = expectedTile(c, t);
            buf.resize(tileBytes(c) * 2, 0x55);
            ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(),
                                           static_cast<tmsize_t>(buf.size())),
                      static_cast<tmsize_t>(tileBytes(c)))
                << "tile " << t;
            EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), t), tileBytes(c));
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

/*
 * A tile number at or past the end fails with a diagnostic: unlike strips,
 * the tile arrays never grow.
 */
TEST(TileIOWriteEncoded, TileOutOfRangeFails)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedTile(c, 0);
    for (uint32_t tile : {numTiles(c), numTiles(c) + 1})
    {
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFWriteEncodedTile(tif.get(), tile, buf.data(),
                                       static_cast<tmsize_t>(buf.size())),
                  -1)
            << "tile " << tile;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), "out of range"))
            << "tile " << tile;
        EXPECT_EQ(warningsSince(cap, m), 0u);
    }
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), numTiles(c));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
}

/* Writing tiles to a read handle fails and leaves the file unchanged. */
TEST(TileIOWriteEncoded, ReadHandleFails)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));
    const std::vector<uint8_t> before = mt.data();

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    auto buf = expectedTile(c, 1);
    Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteEncodedTile(tif.get(), 0, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    m = mark(cap);
    EXPECT_EQ(TIFFWriteRawTile(tif.get(), 0, buf.data(),
                               static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    m = mark(cap);
    EXPECT_EQ(TIFFWriteTile(tif.get(), buf.data(), 0, 0, 0, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    tif.reset();
    EXPECT_EQ(mt.data(), before);
}

/* ===================================================================
 * Raw tiles
 * =================================================================== */

/*
 * For uncompressed data the raw bytes are the encoded bytes: TIFFReadRawTile
 * returns what TIFFWriteEncodedTile wrote, padding included, and those are
 * the bytes at the tile's offset in the file.
 */
TEST(TileIORaw, RawReadOfEncodedWriteMatches)
{
    const Config c = kRgbSeparate16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t t = 0; t < numTiles(c); t++)
    {
        const auto expected = expectedTile(c, t);
        ASSERT_EQ(TIFFGetStrileByteCount(tif.get(), t), expected.size());
        EXPECT_EQ(readRaw(tif.get(), t), expected) << "tile " << t;
        const uint64_t off = TIFFGetStrileOffset(tif.get(), t);
        ASSERT_LE(off + expected.size(), mt.data().size());
        EXPECT_TRUE(
            std::equal(expected.begin(), expected.end(),
                       mt.data().begin() + static_cast<std::ptrdiff_t>(off)))
            << "tile " << t;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An explicit size smaller than the tile reads that many bytes; a larger
 * one reads just the tile's byte count, leaving the rest untouched.
 */
TEST(TileIORaw, ReadSizeLimits)
{
    const Config c = kGrey32;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t last = numTiles(c) - 1;
    const auto expected = expectedTile(c, last);

    std::vector<uint8_t> buf(tileBytes(c) + 8, 0xEE);
    EXPECT_EQ(TIFFReadRawTile(tif.get(), last, buf.data(), 5), 5);
    EXPECT_TRUE(
        std::equal(expected.begin(), expected.begin() + 5, buf.begin()));
    EXPECT_TRUE(allEqual(buf, 5, 0xEE));

    std::fill(buf.begin(), buf.end(), uint8_t{0xEE});
    EXPECT_EQ(TIFFReadRawTile(tif.get(), last, buf.data(),
                              static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(expected.size()));
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()));
    EXPECT_TRUE(allEqual(buf, expected.size(), 0xEE));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* A tile number at or past the end fails with a diagnostic. */
TEST(TileIORaw, ReadTileOutOfRangeFails)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> buf(tileBytes(c), 0xEE);
    for (uint32_t tile : {numTiles(c), 0xFFFFFFFFu})
    {
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFReadRawTile(tif.get(), tile, buf.data(), kWholeTile), -1)
            << "tile " << tile;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), "Tile out of range"))
            << "tile " << tile;
        EXPECT_EQ(warningsSince(cap, m), 0u);
    }
    EXPECT_EQ(buf, std::vector<uint8_t>(tileBytes(c), 0xEE));
}

/*
 * TIFFWriteRawTile writes the bytes verbatim and returns the count; for
 * uncompressed data TIFFReadEncodedTile decodes them as the image, and
 * TIFFReadRawTile returns them unchanged.  Successive calls for the same
 * tile append to it, as documented.
 */
TEST(TileIORaw, WriteRawAppendsAndReadsBack)
{
    const Config c = kRgbContig16;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wb", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        for (uint32_t t = 0; t < numTiles(c); t++)
        {
            auto buf = expectedTile(c, t);
            /* Each tile in two pieces of unequal size. */
            const tmsize_t first = static_cast<tmsize_t>(buf.size() / 3);
            const tmsize_t rest = static_cast<tmsize_t>(buf.size()) - first;
            EXPECT_EQ(TIFFWriteRawTile(tif.get(), t, buf.data(), first), first)
                << "tile " << t;
            EXPECT_EQ(TIFFWriteRawTile(tif.get(), t, buf.data() + first, rest),
                      rest)
                << "tile " << t;
            EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), t), buf.size())
                << "tile " << t;
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t t = 0; t < numTiles(c); t++)
    {
        EXPECT_EQ(readRaw(tif.get(), t), expectedTile(c, t)) << "tile " << t;
    }
    EXPECT_TRUE(cap.errors().empty());
}

/* A tile number at or past the end fails with a diagnostic. */
TEST(TileIORaw, WriteTileOutOfRangeFails)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedTile(c, 0);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteRawTile(tif.get(), numTiles(c), buf.data(),
                               static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFNumberOfTiles(tif.get()), numTiles(c));
}

/* ===================================================================
 * TIFFCurrentTile
 * =================================================================== */

/*
 * On a write handle the current tile is the last one written by
 * TIFFWriteEncodedTile or TIFFWriteTile.
 *
 * Surprise: TIFFWriteRawTile does not update it (TIFFWriteRawStrip does
 * update the current strip).
 */
TEST(TileIOCurrentTile, TracksEncodedWrites)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
    for (uint32_t t : {4u, 0u, 2u})
    {
        auto buf = expectedTile(c, t);
        ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(),
                                       static_cast<tmsize_t>(buf.size())),
                  static_cast<tmsize_t>(buf.size()));
        EXPECT_EQ(TIFFCurrentTile(tif.get()), t);
    }
    auto buf = expectedTile(c, 5);
    ASSERT_EQ(TIFFWriteTile(tif.get(), buf.data(), 39, 23, 0, 0),
              static_cast<tmsize_t>(buf.size()));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 5u);

    buf = expectedTile(c, 1);
    ASSERT_EQ(TIFFWriteRawTile(tif.get(), 1, buf.data(),
                               static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 5u);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * On a read handle, TIFFReadEncodedTile and TIFFReadTile make the tile they
 * decode current.
 *
 * Surprise (as for strips): not every read does.  For uncompressed data, a
 * TIFFReadEncodedTile with an explicit size of at least the tile size reads
 * straight into the caller's buffer and leaves the current tile unchanged,
 * as does TIFFReadRawTile.  Only reads through the library's raw data
 * buffer (size -1, a short size, or TIFFReadTile) update it.
 */
TEST(TileIOCurrentTile, TracksBufferedReadsOnly)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);

    std::vector<uint8_t> buf(tileBytes(c));
    ASSERT_GT(TIFFReadEncodedTile(tif.get(), 1, buf.data(), kWholeTile), 0);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 1u);

    ASSERT_GT(TIFFReadEncodedTile(tif.get(), 2, buf.data(),
                                  static_cast<tmsize_t>(buf.size())),
              0);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 1u);

    ASSERT_GT(TIFFReadRawTile(tif.get(), 3, buf.data(), kWholeTile), 0);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 1u);

    ASSERT_EQ(TIFFReadEncodedTile(tif.get(), 0, buf.data(), 3), 3);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 0u);

    ASSERT_GT(TIFFReadTile(tif.get(), buf.data(), 20, 20, 0, 0), 0);
    EXPECT_EQ(TIFFCurrentTile(tif.get()), 4u);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Wrong layout: tile calls on stripped images, strip calls on tiled ones
 * =================================================================== */

/* Write a small 8-bit greyscale stripped image. */
void writeStrippedImage(MemoryTiff &mt)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
    std::vector<uint8_t> strip(256);
    for (size_t i = 0; i < strip.size(); i++)
    {
        strip[i] = static_cast<uint8_t>(i);
    }
    ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, strip.data(), 256), 256);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Every tile read on a stripped image fails with a diagnostic and leaves the
 * buffer untouched; the handle remains usable for strip reads.
 */
TEST(TileIOWrongLayout, TileReadsOnStrippedImageFail)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeStrippedImage(mt));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFIsTiled(tif.get()), 0);
    const char *message = "Can not read tiles from a striped image";
    std::vector<uint8_t> buf(256, 0xEE);

    Mark m = mark(cap);
    EXPECT_EQ(TIFFReadEncodedTile(tif.get(), 0, buf.data(), kWholeTile), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFReadRawTile(tif.get(), 0, buf.data(), kWholeTile), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFReadTile(tif.get(), buf.data(), 0, 0, 0, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    EXPECT_EQ(buf, std::vector<uint8_t>(256, 0xEE));
    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);

    m = mark(cap);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.data(), kWholeTile), 256);
    EXPECT_EQ(buf[255], 255);
    EXPECT_TRUE(errorsSince(cap, m).empty());
}

/*
 * Every tile write as the first write to a stripped image fails with a
 * diagnostic; the image can still be written as strips.
 *
 * Note: the documentation gives the message as "Can not write tiles to a
 * stripped image"; the library spells it "striped".
 */
TEST(TileIOWrongLayout, TileWritesOnStrippedImageFail)
{
    MemoryTiff reference;
    ASSERT_NO_FATAL_FAILURE(writeStrippedImage(reference));

    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
    const char *message = "Can not write tiles to a striped image";
    std::vector<uint8_t> buf(256);
    for (size_t i = 0; i < buf.size(); i++)
    {
        buf[i] = static_cast<uint8_t>(i);
    }

    Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteEncodedTile(tif.get(), 0, buf.data(), 256), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFWriteRawTile(tif.get(), 0, buf.data(), 256), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFWriteTile(tif.get(), buf.data(), 0, 0, 0, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    EXPECT_EQ(TIFFCurrentTile(tif.get()), kNoTile);
    m = mark(cap);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf.data(), 256), 256);
    tif.reset();
    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(mt.data(), reference.data());
}

/*
 * Strip reads on a tiled image fail with a diagnostic and leave the buffer
 * untouched; the handle remains usable for tile reads.
 */
TEST(TileIOWrongLayout, StripReadsOnTiledImageFail)
{
    const Config c = kGrey16;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const char *message = "Can not read scanlines from a tiled image";
    std::vector<uint8_t> buf(tileBytes(c), 0xEE);

    Mark m = mark(cap);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.data(), kWholeTile), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), 0, buf.data(), kWholeTile), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    EXPECT_EQ(buf, std::vector<uint8_t>(tileBytes(c), 0xEE));
    m = mark(cap);
    ASSERT_NO_FATAL_FAILURE(expectTile(tif.get(), c, 0));
    EXPECT_TRUE(errorsSince(cap, m).empty());
}

/*
 * Strip writes as the first write to a tiled image fail with a diagnostic;
 * the image can still be written as tiles.
 */
TEST(TileIOWrongLayout, StripWritesOnTiledImageFail)
{
    const Config c = kGrey16;
    MemoryTiff reference;
    ASSERT_NO_FATAL_FAILURE(writeImage(reference, "wl", c));

    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    const char *message = "Can not write scanlines to a tiled image";
    auto buf = expectedTile(c, 0);

    Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    EXPECT_EQ(TIFFWriteRawStrip(tif.get(), 0, buf.data(),
                                static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), message));
    EXPECT_EQ(warningsSince(cap, m), 0u);

    m = mark(cap);
    ASSERT_NO_FATAL_FAILURE(writeTiles(tif.get(), c));
    tif.reset();
    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(mt.data(), reference.data());
}

/* ===================================================================== */
/* ported from test/test_tile_index_overflow.c                           */
/*                                                                       */
/* TIFFWriteTile() and TIFFReadTile() must fail, rather than use tile 0, */
/* when the tile index computation overflows: with 17 tiles per row, an  */
/* ImageLength of 0xFFFFFF00 gives 17 * 0x0FFFFFF0 tiles, which          */
/* overflows uint32_t, while y = 0xFFFFFE00 still passes                 */
/* TIFFCheckTile().                                                      */
/* ===================================================================== */

TEST(TileIndexOverflow, OverflowingIndexFailsInsteadOfUsingTileZero)
{
    constexpr int kTileSize = 16;
    constexpr int kTilesPerRow = 17;
    constexpr uint32_t kLargeLength = 0xFFFFFF00U;
    constexpr uint32_t kFarY = 0xFFFFFE00U;
    unsigned char tile0[kTileSize * kTileSize];
    unsigned char other[kTileSize * kTileSize];
    unsigned char check[kTileSize * kTileSize];
    memset(tile0, 0xAA, sizeof(tile0));
    memset(other, 0xBB, sizeof(other));

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kTilesPerRow * kTileSize);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, kTileSize);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(t, TIFFTAG_TILEWIDTH, kTileSize);
        TIFFSetField(t, TIFFTAG_TILELENGTH, kTileSize);
        ASSERT_EQ(TIFFWriteTile(t, tile0, 0, 0, 0, 0), (tmsize_t)sizeof(tile0));

        /* ImageLength can still be changed while writing. */
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kLargeLength), 1);
        const tmsize_t ret = TIFFWriteTile(t, other, 0, kFarY, 0, 0);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kTileSize), 1);
        EXPECT_EQ(ret, (tmsize_t)-1)
            << "the overflowing TIFFWriteTile() did not fail";
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFReadTile(t, check, 0, 0, 0, 0), (tmsize_t)sizeof(check));
    EXPECT_EQ(memcmp(check, tile0, sizeof(check)), 0)
        << "tile 0 was overwritten";

    /* The same overflow on the reading side. */
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kLargeLength), 1);
    EXPECT_EQ(TIFFReadTile(t, check, 0, kFarY, 0, 0), (tmsize_t)-1)
        << "the overflowing TIFFReadTile() did not fail";
}

/* Issue #990: an uncompressed tile that runs past the end of the file is
 * read straight into the caller's buffer when the handle is not mapped.  The
 * short read must not leave the buffer partly written: it is zeroed, as it
 * is when the tile is loaded through the mapping and that fails. */
TEST(TileIOReadEncoded, ShortReadZeroesTheBuffer)
{
    constexpr uint32_t kTileSide = 16;
    constexpr size_t kTileSize = static_cast<size_t>(kTileSide) * kTileSide;
    /* Only 100 of the 256 bytes are present; the IFD follows them, and the
     * file ends before the tile would. */
    const std::vector<uint8_t> partial(100, 0x5C);

    tifftest::RawTiff raw(tifftest::RawTiff::ByteOrder::little,
                          tifftest::RawTiff::Variant::classic);
    const uint64_t offset = raw.addData(partial.data(), partial.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kTileSide}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kTileSide}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_TILEWIDTH, {kTileSide}),
        raw.entryLong(TIFFTAG_TILELENGTH, {kTileSide}),
        raw.entryLong(TIFFTAG_TILEOFFSETS, {(uint32_t)offset}),
        raw.entryLong(TIFFTAG_TILEBYTECOUNTS, {(uint32_t)kTileSize}),
    });
    ASSERT_LT(raw.bytes().size(), offset + kTileSize);

    for (const bool mapped : {false, true})
    {
        SCOPED_TRACE(mapped ? "mapped" : "not mapped");
        MemoryTiff mem;
        mem.data() = raw.bytes();
        mem.enableMap(mapped);
        ErrorCapture cap;
        TiffPtr tif = adopt(mem.open(mapped ? "r" : "rm", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(mem.mapCalls() > 0, mapped);
        std::vector<uint8_t> buf(kTileSize, 0xAA);
        EXPECT_EQ(
            TIFFReadEncodedTile(tif.get(), 0, buf.data(), (tmsize_t)buf.size()),
            (tmsize_t)-1);
        EXPECT_EQ(buf, std::vector<uint8_t>(kTileSize, 0))
            << "the failed read left the buffer partly written";
        EXPECT_EQ(cap.errors().size(), 1u);
    }
}

/* Issue #1049: with the file memory-mapped (the default "r" mode), a strip
 * or tile that runs past the end of the file is rejected by
 * TIFFFillStrip()/TIFFFillTile().  Both must report a read error; the tile
 * path used to fail silently.  The second case puts the data offset past
 * the end of the file, so the "got" count must be 0, not a wrapped
 * difference. */
TEST(TileIOReadEncoded, MappedPastEofReportsReadError)
{
    constexpr uint32_t kSide = 16;
    constexpr size_t kSize = static_cast<size_t>(kSide) * kSide;
    const std::vector<uint8_t> partial(100, 0x5C);

    for (const bool tiled : {false, true})
    {
        for (const bool offsetPastEof : {false, true})
        {
            SCOPED_TRACE(tiled ? "tile" : "strip");
            SCOPED_TRACE(offsetPastEof ? "offset past EOF" : "partial data");
            tifftest::RawTiff raw(tifftest::RawTiff::ByteOrder::little,
                                  tifftest::RawTiff::Variant::classic);
            uint64_t offset = raw.addData(partial.data(), partial.size());
            if (offsetPastEof)
            {
                offset = 1u << 20;
            }
            std::vector<tifftest::RawTiff::Entry> entries = {
                raw.entryLong(TIFFTAG_IMAGEWIDTH, {kSide}),
                raw.entryLong(TIFFTAG_IMAGELENGTH, {kSide}),
                raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
                raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
                raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
                raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            };
            if (tiled)
            {
                entries.push_back(raw.entryLong(TIFFTAG_TILEWIDTH, {kSide}));
                entries.push_back(raw.entryLong(TIFFTAG_TILELENGTH, {kSide}));
                entries.push_back(
                    raw.entryLong(TIFFTAG_TILEOFFSETS, {(uint32_t)offset}));
                entries.push_back(
                    raw.entryLong(TIFFTAG_TILEBYTECOUNTS, {(uint32_t)kSize}));
            }
            else
            {
                entries.push_back(raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kSide}));
                entries.push_back(
                    raw.entryLong(TIFFTAG_STRIPOFFSETS, {(uint32_t)offset}));
                entries.push_back(
                    raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {(uint32_t)kSize}));
            }
            raw.addIfd(std::move(entries));

            MemoryTiff mem;
            mem.data() = raw.bytes();
            mem.enableMap(true);
            const uint64_t fileSize = mem.data().size();
            ASSERT_LT(fileSize, offset + kSize);
            ErrorCapture cap;
            TiffPtr tif = adopt(mem.open("r", cap.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_GT(mem.mapCalls(), 0u);

            std::vector<uint8_t> buf(kSize, 0xAA);
            const tmsize_t n =
                tiled ? TIFFReadEncodedTile(tif.get(), 0, buf.data(),
                                            (tmsize_t)buf.size())
                      : TIFFReadEncodedStrip(tif.get(), 0, buf.data(),
                                             (tmsize_t)buf.size());
            EXPECT_EQ(n, (tmsize_t)-1);
            ASSERT_EQ(cap.errors().size(), 1u);
            const uint64_t got = offsetPastEof ? 0 : fileSize - offset;
            const std::string expected =
                std::string("Read error on ") + (tiled ? "tile" : "strip") +
                " 0; got " + std::to_string(got) + " bytes, expected " +
                std::to_string(kSize);
            EXPECT_NE(cap.errors()[0].find(expected), std::string::npos)
                << cap.errors()[0];
        }
    }
}

/* Issue #984: with the file memory-mapped, a tile that needs no bit
 * reversal is served straight from the mapping.  A later, larger tile that
 * must be copied (here, FillOrder=LSB2MSB in the next IFD) was refused with
 * "Data buffer too small", because the borrowed mapped view was taken for a
 * buffer supplied by the caller. */
TEST(TileIOMapped, LargerCopiedAfterMappedReads)
{
    struct Ifd
    {
        uint32_t side;
        uint16_t fillOrder;
    };
    const Ifd ifds[] = {{16, FILLORDER_MSB2LSB}, {64, FILLORDER_LSB2MSB}};
    std::vector<std::vector<uint8_t>> images;
    for (const Ifd &d : ifds)
    {
        std::vector<uint8_t> image((size_t)d.side * d.side);
        for (size_t i = 0; i < image.size(); i++)
        {
            image[i] = (uint8_t)(i * 7 + d.side);
        }
        images.push_back(std::move(image));
    }

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        for (size_t n = 0; n < 2; n++)
        {
            const uint32_t side = ifds[n].side;
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, side), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, side), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_FILLORDER, ifds[n].fillOrder), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILEWIDTH, side), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, side), 1);
            std::vector<uint8_t> copy = images[n];
            ASSERT_EQ(
                TIFFWriteEncodedTile(t, 0, copy.data(), (tmsize_t)copy.size()),
                (tmsize_t)copy.size());
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }
    }

    for (const char *mode : {"r", "rm"})
    {
        SCOPED_TRACE(mode);
        mem.enableMap(true);
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        for (size_t n = 0; n < 2; n++)
        {
            SCOPED_TRACE(n);
            ASSERT_EQ(TIFFSetDirectory(t, (tdir_t)n), 1);
            std::vector<uint8_t> buf(images[n].size(), 0);
            ASSERT_EQ(
                TIFFReadEncodedTile(t, 0, buf.data(), (tmsize_t)buf.size()),
                (tmsize_t)buf.size());
            EXPECT_EQ(buf, images[n]);
        }
    }
    EXPECT_TRUE(cap.errors().empty())
        << "unexpected error: " << cap.errors()[0];
}

/* ===================================================================
 * Tile size after tile tags are set with TIFFSetField() (#1109)
 * =================================================================== */

/*
 * The cached tile size starts invalid (-1) and was computed only when a
 * tiled directory was read or writing began.  On a write handle whose
 * tile tags were set, TIFFReadEncodedTile() took the uncompressed fast
 * path with the invalid size and passed -1 to the read procedure, which
 * for a file read to the end of the file into a 141-byte buffer.  It now
 * uses the tile size of the current tags.  A real file is used, since
 * MemoryTiff reads nothing for a negative size.
 */
TEST(TileIOGeometry, TileTagsSetOnWriteHandle)
{
    std::random_device rd;
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("libtiff-tile-geometry-" + std::to_string(rd()) + ".tif");
    struct Remove
    {
        std::filesystem::path p;
        ~Remove()
        {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    } remover{path};
    ErrorCapture cap;
    auto tif = adopt(TIFFOpenExt(path.string().c_str(), "wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 3480u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 2237u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILEWIDTH, 192u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, 16u), 1);
    ASSERT_EQ(TIFFCheckpointDirectory(t), 1);
    ASSERT_EQ(TIFFTileSize(t), 384);
    std::vector<uint8_t> buf(141, 0xEE);
    EXPECT_EQ(TIFFReadEncodedTile(t, 4, buf.data(), 141), -1);
}

/*
 * Setting TileLength on a strip image makes the handle tiled, with no
 * cached tile size.  TIFFReadTile() passed -1 as the decode size, and the
 * LZW decoder, never finding the buffer full, followed a NULL code table
 * entry.  The read now uses the tile size of the current tags and fails
 * cleanly.
 */
TEST(TileIOGeometry, TileTagsSetOnStripImage)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 32u), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 64u), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 64u), 1);
        std::vector<uint8_t> strip(32 * 64);
        for (size_t i = 0; i < strip.size(); i++)
        {
            strip[i] = static_cast<uint8_t>(i * 7);
        }
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, 4096u), 1);
    ASSERT_TRUE(TIFFIsTiled(t));
    const tmsize_t tileSize = TIFFTileSize(t);
    ASSERT_GT(tileSize, 0);
    std::vector<uint8_t> buf(static_cast<size_t>(tileSize));
    EXPECT_EQ(TIFFReadTile(t, buf.data(), 0, 0, 0, 0), -1);
    EXPECT_FALSE(cap.errors().empty());
}

/*
 * TIFFSetField() accepts a zero TileWidth or TileLength (zero is a
 * multiple of 16), and TIFFTileSize() then returns zero without a
 * diagnostic.  The read fails, and says why, as TIFFStartTile() did
 * before the tile size was checked ahead of it.
 */
TEST(TileIOGeometry, ZeroTileDimensionIsReported)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", kGrey16));
    const struct
    {
        uint32_t tag;
        const char *message;
    } cases[] = {{TIFFTAG_TILEWIDTH, "Zero tilewidth"},
                 {TIFFTAG_TILELENGTH, "Zero tilelength"}};
    for (const auto &c : cases)
    {
        SCOPED_TRACE(c.message);
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), c.tag, 0u), 1);
        std::vector<uint8_t> buf(64);
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFReadEncodedTile(tif.get(), 0, buf.data(),
                                      static_cast<tmsize_t>(buf.size())),
                  -1);
        EXPECT_TRUE(anyContains(errorsSince(cap, m), c.message));
    }
}

} // namespace
