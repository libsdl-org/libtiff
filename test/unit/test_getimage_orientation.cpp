/*
 * Black-box tests for the orientation handling of the RGBA image interface
 * (tif_getimage.c): the full matrix of the file's Orientation tag against
 * the orientation requested through TIFFReadRGBAImageOriented() and
 * TIFFRGBAImage::req_orientation.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * The composition rule pinned by the matrix, read from setorientation() in
 * tif_getimage.c:
 *
 *   Both the file's Orientation tag value and the requested orientation are
 *   reduced to the corner they name; the transposed orientations 5-8 are
 *   treated exactly as the corner orientations 1-4 (LEFTTOP as TOPLEFT,
 *   RIGHTTOP as TOPRIGHT, RIGHTBOT as BOTRIGHT, LEFTBOT as BOTLEFT).  The
 *   library never transposes: the row/column exchange that orientations 5-8
 *   call for is not performed.  The stored rows are then flipped vertically
 *   when the two corners lie on different horizontal edges (top vs bottom)
 *   and the stored columns are flipped horizontally when they lie on
 *   different vertical edges (left vs right).  When exactly one of the two
 *   values is transposed, each read issues one warning saying the library
 *   can only flip, not rotate, and naming the orientation the pixels will
 *   actually have (the requested corner's transposed partner); when both or
 *   neither are transposed there is no warning.
 *
 * Every pixel of the 4x3 test image holds a unique colour encoding its
 * (x, y) position, so each matrix cell asserts the exact placement of every
 * pixel.  All I/O goes through the in-memory MemoryTiff fixture, and every
 * handle is opened with an ErrorCapture so that no diagnostic reaches
 * stderr.
 */

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"
#include <utility>

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* The emsg buffer size in the TIFFRGBAImageBegin prototype. */
constexpr size_t kEmsgSize = 1024;

/* The value raster entries hold before a read. */
constexpr uint32_t kPoison = 0xDEADBEEFu;

/* The asymmetric test image: every (x, y) is encoded in its pixel. */
constexpr uint32_t kWidth = 4;
constexpr uint32_t kHeight = 3;

/* The blue channel of every stored pixel, marking it as a test pixel. */
constexpr uint8_t kBlueMarker = 0x5A;

/* The sample value written outside the image area of the edge tile. */
constexpr uint8_t kTilePadding = 0xC3;

/* writeOriented(): write the file without an Orientation tag. */
constexpr uint16_t kNoOrientationTag = 0;

/* The names used in the setorientation() warning, indexed by value. */
const char *const kOrientationNames[] = {"INVALID",  "TOPLEFT",  "TOPRIGHT",
                                         "BOTRIGHT", "BOTLEFT",  "LEFTTOP",
                                         "RIGHTTOP", "RIGHTBOT", "LEFTBOT"};

/* ===================================================================
 * The expected pixel mapping
 * =================================================================== */

/* The corner orientation (1-4) a value 1-8 is treated as. */
unsigned cornerOf(int orientation)
{
    return orientation > 4 ? static_cast<unsigned>(orientation) - 4
                           : static_cast<unsigned>(orientation);
}

bool onTopEdge(unsigned corner)
{
    return corner == ORIENTATION_TOPLEFT || corner == ORIENTATION_TOPRIGHT;
}

bool onLeftEdge(unsigned corner)
{
    return corner == ORIENTATION_TOPLEFT || corner == ORIENTATION_BOTLEFT;
}

/* The red/green channel value encoding coordinate i. */
uint8_t coordByte(uint32_t i) { return static_cast<uint8_t>(0x20 + 0x30 * i); }

/*
 * Whether raster entry v is the stored pixel (col, row): red encodes the
 * stored column, green the stored row and blue is the marker.  On failure
 * the message decodes which pixel the entry actually holds.
 */
::testing::AssertionResult isStoredPixel(uint32_t v, uint32_t row, uint32_t col)
{
    const unsigned r = TIFFGetR(v);
    const unsigned g = TIFFGetG(v);
    const unsigned b = TIFFGetB(v);
    const unsigned a = TIFFGetA(v);
    if (a == 255u && b == kBlueMarker && r >= 0x20u &&
        (r - 0x20u) % 0x30u == 0 && (r - 0x20u) / 0x30u < kWidth &&
        g >= 0x20u && (g - 0x20u) % 0x30u == 0 && (g - 0x20u) / 0x30u < kHeight)
    {
        const uint32_t x = (r - 0x20u) / 0x30u;
        const uint32_t y = (g - 0x20u) / 0x30u;
        if (x == col && y == row)
        {
            return ::testing::AssertionSuccess();
        }
        return ::testing::AssertionFailure()
               << "holds stored pixel (" << x << ", " << y << "), expected ("
               << col << ", " << row << ")";
    }
    return ::testing::AssertionFailure()
           << "holds (" << r << ", " << g << ", " << b << ", " << a
           << "), which is no stored pixel; expected (" << col << ", " << row
           << ")";
}

/*
 * Check a whole kWidth x kHeight raster against the composition rule above
 * for the given file and requested orientations.  Every raster entry is
 * checked, so a misplaced, duplicated or unwritten pixel is detected.
 */
void expectPlacement(const std::vector<uint32_t> &raster, int fileOrientation,
                     int reqOrientation)
{
    const unsigned fileCorner = cornerOf(fileOrientation);
    const unsigned reqCorner = cornerOf(reqOrientation);
    const bool vflip = onTopEdge(fileCorner) != onTopEdge(reqCorner);
    const bool hflip = onLeftEdge(fileCorner) != onLeftEdge(reqCorner);
    ASSERT_EQ(raster.size(), size_t{kWidth} * kHeight);
    for (uint32_t ry = 0; ry < kHeight; ry++)
    {
        for (uint32_t rx = 0; rx < kWidth; rx++)
        {
            const uint32_t row = vflip ? kHeight - 1 - ry : ry;
            const uint32_t col = hflip ? kWidth - 1 - rx : rx;
            EXPECT_TRUE(isStoredPixel(raster[ry * kWidth + rx], row, col))
                << "file orientation " << fileOrientation << " requested "
                << reqOrientation << " raster y " << ry << " x " << rx;
        }
    }
}

/* ===================================================================
 * Writing the test image
 * =================================================================== */

/*
 * Write the 4x3 RGB test image, stripped with one row per strip or tiled
 * with a single 32x32 edge tile (32x32 rather than 16x16 so that the tile
 * size is a multiple of 1024 bytes; see UncompressedTileSizeQuirk in
 * test_rgba.cpp).  An Orientation tag is written unless orientation is
 * kNoOrientationTag.
 */
void writeOriented(MemoryTiff &mt, uint16_t orientation, bool tiled)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, kHeight), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL,
                           static_cast<uint16_t>(3)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE,
                           static_cast<uint16_t>(8)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_RGB)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
    if (orientation != kNoOrientationTag)
    {
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, orientation), 1);
    }
    if (tiled)
    {
        constexpr uint32_t tw = 32;
        constexpr uint32_t th = 32;
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, tw), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, th), 1);
        ASSERT_EQ(TIFFNumberOfTiles(tif.get()), 1u);
        std::vector<uint8_t> buf;
        for (uint32_t row = 0; row < th; row++)
        {
            for (uint32_t col = 0; col < tw; col++)
            {
                const bool inside = row < kHeight && col < kWidth;
                buf.push_back(inside ? coordByte(col) : kTilePadding);
                buf.push_back(inside ? coordByte(row) : kTilePadding);
                buf.push_back(inside ? kBlueMarker : kTilePadding);
            }
        }
        const tmsize_t size = static_cast<tmsize_t>(buf.size());
        ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), 0, buf.data(), size), size);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, 1u), 1);
        ASSERT_EQ(TIFFNumberOfStrips(tif.get()), kHeight);
        for (uint32_t row = 0; row < kHeight; row++)
        {
            std::vector<uint8_t> buf;
            for (uint32_t col = 0; col < kWidth; col++)
            {
                buf.push_back(coordByte(col));
                buf.push_back(coordByte(row));
                buf.push_back(kBlueMarker);
            }
            const tmsize_t size = static_cast<tmsize_t>(buf.size());
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), row, buf.data(), size),
                      size);
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Overwrite the value of the Orientation entry of the first IFD of a
 * classic little-endian file, to plant a value TIFFSetField() refuses.
 */
void patchOrientationValue(MemoryTiff &mt, uint16_t value)
{
    auto &d = mt.data();
    auto get16 = [&d](size_t at)
    { return static_cast<uint32_t>(d.at(at) | d.at(at + 1) << 8); };
    auto get32 = [&get16](size_t at)
    { return get16(at) | get16(at + 2) << 16; };
    ASSERT_GE(d.size(), 8u);
    ASSERT_EQ(d[0], 'I');
    const size_t ifd = get32(4);
    const uint32_t n = get16(ifd);
    for (uint32_t i = 0; i < n; i++)
    {
        const size_t e = ifd + 2 + 12 * size_t{i};
        if (get16(e) != TIFFTAG_ORIENTATION)
        {
            continue;
        }
        ASSERT_EQ(get16(e + 2), static_cast<uint32_t>(TIFF_SHORT));
        ASSERT_EQ(get32(e + 4), 1u);
        d.at(e + 8) = static_cast<uint8_t>(value & 0xFF);
        d.at(e + 9) = static_cast<uint8_t>(value >> 8);
        return;
    }
    FAIL() << "no Orientation entry";
}

/* ===================================================================
 * The orientation matrix
 * =================================================================== */

/* (tiled, file Orientation tag 1-8, requested orientation 1-8) */
class OrientationMatrix
    : public ::testing::TestWithParam<std::tuple<bool, int, int>>
{
};

/*
 * One cell of the matrix: TIFFReadRGBAImageOriented() succeeds, places
 * every pixel according to the composition rule in the file comment, and
 * warns exactly when one of the two orientations is transposed (5-8) and
 * the other is not.  The warning names the requested orientation and the
 * orientation the pixels actually get: the requested corner's transposed
 * partner (requested + 4 for a corner request on a transposed file,
 * requested - 4 for a transposed request on a corner file).
 *
 * Both the stripped and the tiled instantiations assert the same mapping,
 * so the strip and tile paths (gtStripContig/gtTileContig) agree on every
 * cell.
 */
TEST_P(OrientationMatrix, PlacesEveryPixel)
{
    const bool tiled = std::get<0>(GetParam());
    const int fileOrientation = std::get<1>(GetParam());
    const int reqOrientation = std::get<2>(GetParam());

    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        writeOriented(mt, static_cast<uint16_t>(fileOrientation), tiled));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    std::vector<uint32_t> raster(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), kWidth, kHeight,
                                        raster.data(), reqOrientation, 0),
              1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, fileOrientation, reqOrientation));

    EXPECT_TRUE(cap.errors().empty());
    const bool fileTransposed = fileOrientation >= ORIENTATION_LEFTTOP;
    const bool reqTransposed = reqOrientation >= ORIENTATION_LEFTTOP;
    if (fileTransposed != reqTransposed)
    {
        const int result =
            reqTransposed ? reqOrientation - 4 : reqOrientation + 4;
        ASSERT_EQ(cap.warnings().size(), 1u);
        EXPECT_TRUE(isDiag(cap.warnings()[0], "memory.tif",
                           {"cannot rotate but only flip",
                            kOrientationNames[reqOrientation],
                            kOrientationNames[result]}));
    }
    else
    {
        EXPECT_TRUE(cap.warnings().empty());
    }
}

std::string
matrixName(const ::testing::TestParamInfo<std::tuple<bool, int, int>> &info)
{
    return std::string(std::get<0>(info.param) ? "Tiled" : "Stripped") +
           "_File" + kOrientationNames[std::get<1>(info.param)] + "_Req" +
           kOrientationNames[std::get<2>(info.param)];
}

INSTANTIATE_TEST_SUITE_P(AllCombinations, OrientationMatrix,
                         ::testing::Combine(::testing::Bool(),
                                            ::testing::Range(1, 9),
                                            ::testing::Range(1, 9)),
                         matrixName);

/* ===================================================================
 * TIFFReadRGBAImage's implicit request
 * =================================================================== */

/*
 * TIFFReadRGBAImage requests ORIENTATION_BOTLEFT implicitly: for every
 * file Orientation it returns the same raster as TIFFReadRGBAImageOriented
 * with BOTLEFT, including the one-per-read warning for the transposed file
 * orientations 5-8.
 */
TEST(ReadRGBAImage, UsesBotLeftRequestForEveryFileOrientation)
{
    for (int fileOrientation = 1; fileOrientation <= 8; fileOrientation++)
    {
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(
            writeOriented(mt, static_cast<uint16_t>(fileOrientation), false));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);

        std::vector<uint32_t> plain(kWidth * kHeight, kPoison);
        EXPECT_EQ(
            TIFFReadRGBAImage(tif.get(), kWidth, kHeight, plain.data(), 0), 1)
            << "file orientation " << fileOrientation;
        ASSERT_NO_FATAL_FAILURE(
            expectPlacement(plain, fileOrientation, ORIENTATION_BOTLEFT));

        std::vector<uint32_t> oriented(kWidth * kHeight, kPoison);
        EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), kWidth, kHeight,
                                            oriented.data(),
                                            ORIENTATION_BOTLEFT, 0),
                  1);
        EXPECT_EQ(plain, oriented) << "file orientation " << fileOrientation;

        EXPECT_TRUE(cap.errors().empty());
        if (fileOrientation >= ORIENTATION_LEFTTOP)
        {
            /* One warning per read: two reads were made. */
            ASSERT_EQ(cap.warnings().size(), 2u)
                << "file orientation " << fileOrientation;
            for (const auto &w : cap.warnings())
            {
                EXPECT_TRUE(isDiag(
                    w, "memory.tif",
                    {"cannot rotate but only flip", "BOTLEFT", "LEFTBOT"}));
            }
        }
        else
        {
            EXPECT_TRUE(cap.warnings().empty())
                << "file orientation " << fileOrientation;
        }
    }
}

/* ===================================================================
 * TIFFRGBAImageBegin/Get and req_orientation
 * =================================================================== */

/*
 * TIFFRGBAImageBegin records the file's Orientation in img.orientation and
 * defaults img.req_orientation to BOTLEFT, without diagnostics: even for a
 * transposed file orientation the cannot-rotate warning is issued by the
 * Get call, not by Begin.
 */
TEST(RGBAImageBegin, RecordsFileOrientationAndDefaultRequest)
{
    for (int fileOrientation = 1; fileOrientation <= 8; fileOrientation++)
    {
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(
            writeOriented(mt, static_cast<uint16_t>(fileOrientation), false));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);

        char emsg[kEmsgSize] = "";
        TIFFRGBAImage img;
        ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, emsg), 1)
            << "file orientation " << fileOrientation;
        EXPECT_EQ(img.orientation, fileOrientation);
        EXPECT_EQ(img.req_orientation, ORIENTATION_BOTLEFT);
        TIFFRGBAImageEnd(&img);
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty())
            << "file orientation " << fileOrientation;
    }
}

/*
 * req_orientation is read by each Get call, so changing the public struct
 * field between Begin and Get (as TIFFReadRGBAImageOriented itself does)
 * takes effect, and a later change reorients the next Get of the same
 * state.  A transposed request on this TOPLEFT file is treated as its
 * corner and warns on the Get that uses it.
 */
TEST(RGBAImageGet, ReqOrientationChangeBetweenBeginAndGetTakesEffect)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeOriented(mt, ORIENTATION_TOPLEFT, false));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    char emsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, emsg), 1);

    img.req_orientation = ORIENTATION_TOPLEFT;
    std::vector<uint32_t> raster(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kWidth, kHeight), 1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_TOPLEFT));
    EXPECT_TRUE(cap.warnings().empty());

    img.req_orientation = ORIENTATION_TOPRIGHT;
    raster.assign(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kWidth, kHeight), 1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_TOPRIGHT));
    EXPECT_TRUE(cap.warnings().empty());

    img.req_orientation = ORIENTATION_RIGHTBOT;
    raster.assign(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kWidth, kHeight), 1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_RIGHTBOT));
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(
        isDiag(cap.warnings()[0], "memory.tif",
               {"cannot rotate but only flip", "RIGHTBOT", "BOTRIGHT"}));

    TIFFRGBAImageEnd(&img);
    EXPECT_TRUE(cap.errors().empty());
}

/*
 * An out-of-range orientation passed to TIFFReadRGBAImageOriented() is
 * replaced by the default BOTLEFT, with one warning per read.  A negative
 * value is converted to uint16_t first (-1 warns about 65535).
 */
TEST(ReadRGBAImageOriented, OutOfRangeRequestWarnsAndUsesBotLeft)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeOriented(mt, kNoOrientationTag, false));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    size_t warnings = 0;
    for (int req : {0, 9, -1})
    {
        std::vector<uint32_t> raster(kWidth * kHeight, kPoison);
        EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), kWidth, kHeight,
                                            raster.data(), req, 0),
                  1)
            << "requested " << req;
        ASSERT_NO_FATAL_FAILURE(
            expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_BOTLEFT));
        ASSERT_EQ(cap.warnings().size(), warnings + 1) << "requested " << req;
        EXPECT_TRUE(
            isDiag(cap.warnings()[warnings], "memory.tif",
                   {"Requested orientation", "not within allowed range"}))
            << "requested " << req;
        warnings++;
    }
    EXPECT_TRUE(cap.errors().empty());
}

/*
 * An out-of-range req_orientation set directly on the struct is rewritten
 * to BOTLEFT by the first Get (the library mutates the caller's struct), so
 * only that Get warns; a second Get reads back the corrected field and is
 * silent.
 */
TEST(RGBAImageGet, OutOfRangeRequestIsRewrittenInStruct)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeOriented(mt, ORIENTATION_TOPLEFT, false));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    char emsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, emsg), 1);
    img.req_orientation = 9;
    std::vector<uint32_t> raster(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kWidth, kHeight), 1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_BOTLEFT));
    EXPECT_EQ(img.req_orientation, ORIENTATION_BOTLEFT);
    EXPECT_EQ(cap.warnings().size(), 1u);

    raster.assign(kWidth * kHeight, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), kWidth, kHeight), 1);
    ASSERT_NO_FATAL_FAILURE(
        expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_BOTLEFT));
    EXPECT_EQ(cap.warnings().size(), 1u);
    TIFFRGBAImageEnd(&img);
    EXPECT_TRUE(cap.errors().empty());
}

/* ===================================================================
 * Out-of-range Orientation tag values
 * =================================================================== */

/*
 * TIFFSetField refuses the Orientation values 0 and 9 with a "Bad value"
 * error and leaves the previously set value in place, while every value
 * 1-8 is accepted; the last accepted value is what the written file reads
 * back.
 */
TEST(OrientationTag, SetFieldRefusesOutOfRangeValues)
{
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (uint16_t v = 1; v <= 8; v++)
        {
            EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, v), 1)
                << "orientation " << v;
        }
        for (uint16_t bad : {uint16_t{0}, uint16_t{9}})
        {
            const size_t errors = cap.errors().size();
            EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, bad), 0)
                << "orientation " << bad;
            ASSERT_EQ(cap.errors().size(), errors + 1) << "orientation " << bad;
            EXPECT_TRUE(isDiag(cap.errors()[errors], "_TIFFVSetField",
                               {"Bad value", "Orientation"}))
                << "orientation " << bad;
            uint16_t orientation = 0;
            EXPECT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_ORIENTATION,
                                            &orientation),
                      1);
            EXPECT_EQ(orientation, ORIENTATION_LEFTBOT)
                << "orientation " << bad;
        }
        /* Complete the file so that closing it writes a valid directory. */
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 1u), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL,
                               static_cast<uint16_t>(3)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE,
                               static_cast<uint16_t>(8)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_RGB)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                               static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_NONE)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, 1u), 1);
        uint8_t row[kWidth * 3] = {0};
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, row, sizeof(row)),
                  static_cast<tmsize_t>(sizeof(row)));
        tif.reset();
        EXPECT_EQ(cap.errors().size(), 2u);
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t orientation = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ORIENTATION, &orientation), 1);
    EXPECT_EQ(orientation, ORIENTATION_LEFTBOT);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A file whose Orientation entry holds an out-of-range value (0 or 9,
 * planted by patching the IFD, since TIFFSetField refuses to write them):
 * the directory read reports a "Bad value" ERROR (not a warning), yet the
 * open succeeds and the tag is simply dropped.  TIFFGetField then reports
 * the tag as unset, TIFFGetFieldDefaulted returns the TOPLEFT default, and
 * the RGBA read treats the file as TOPLEFT without further diagnostics.
 */
TEST(OrientationTag, OutOfRangeFileValueFallsBackToDefault)
{
    for (uint16_t bad : {uint16_t{0}, uint16_t{9}})
    {
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(writeOriented(mt, ORIENTATION_BOTRIGHT, false));
        ASSERT_NO_FATAL_FAILURE(patchOrientationValue(mt, bad));

        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(cap.errors().size(), 1u) << "orientation " << bad;
        EXPECT_TRUE(isDiag(cap.errors()[0], "_TIFFVSetField",
                           {"Bad value", "Orientation"}))
            << "orientation " << bad;

        uint16_t orientation = 12345;
        EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ORIENTATION, &orientation), 0)
            << "orientation " << bad;
        EXPECT_EQ(
            TIFFGetFieldDefaulted(tif.get(), TIFFTAG_ORIENTATION, &orientation),
            1);
        EXPECT_EQ(orientation, ORIENTATION_TOPLEFT) << "orientation " << bad;

        std::vector<uint32_t> raster(kWidth * kHeight, kPoison);
        EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), kWidth, kHeight,
                                            raster.data(), ORIENTATION_TOPLEFT,
                                            0),
                  1);
        ASSERT_NO_FATAL_FAILURE(
            expectPlacement(raster, ORIENTATION_TOPLEFT, ORIENTATION_TOPLEFT));
        EXPECT_EQ(cap.errors().size(), 1u) << "orientation " << bad;
        EXPECT_TRUE(cap.warnings().empty()) << "orientation " << bad;
    }
}

} // namespace

/* ===================================================================== */
/* ported from test/test_RGBAImage.c (TIFFRGBAImageGet loop)             */
/*                                                                       */
/* TIFFRGBAImageGet() over every file orientation x requested            */
/* orientation pair, for strips and tiles, both planar configurations    */
/* and two image sizes, with rasters of the image size, larger and       */
/* smaller rasters, zero raster dimensions, row/column offsets, padded   */
/* last-tile reads, and the out-of-range offsets that must fail.         */
/* ===================================================================== */

namespace
{

/* The retired program's pixel pattern: R = row, G = column, B = 0xfe,
 * with (0, 0, 0x2c) in the padding of edge tiles. */
constexpr uint16_t kRgbaSpp = 3;
constexpr uint32_t kRgbaBackground = 0x18254621u;

constexpr uint32_t rgbaPack(uint32_t r, uint32_t g, uint32_t b)
{
    return r | (g << 8) | (b << 16) | (0xffu << 24);
}

/* What a read call needs to know to predict the corner pixels. */
struct RgbaGeom
{
    uint32_t width;  /* image width */
    uint32_t height; /* image height */
    int colOffset;
    int rowOffset;
    uint16_t reqOrientation;
};

/* Write the pattern as strips or tiles, contiguous or separate. */
void writeRgbaImageData(TIFF *tif, uint32_t width, uint32_t length, bool tiled,
                        uint16_t planarconfig)
{
    if (planarconfig == PLANARCONFIG_CONTIG)
    {
        if (!tiled)
        {
            std::vector<uint8_t> row(size_t{width} * kRgbaSpp);
            for (uint32_t i = 0; i < length; i++)
            {
                for (uint32_t k = 0; k < width; k++)
                {
                    row[k * 3 + 0] = (uint8_t)i;
                    row[k * 3 + 1] = (uint8_t)k;
                    row[k * 3 + 2] = 0xfe;
                }
                ASSERT_EQ(TIFFWriteScanline(tif, row.data(), i, 0), 1)
                    << "row " << i;
            }
            return;
        }
    }
    uint32_t tlwidth = 0, tllength = 0;
    uint32_t rowsPerStrip = 0;
    if (tiled)
    {
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tlwidth), 1);
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILELENGTH, &tllength), 1);
    }
    else
    {
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rowsPerStrip), 1);
    }
    if (tiled)
    {
        /* With SEPARATE, all tiles of each component are written one
         * after the other; with CONTIG a single pass writes all three
         * components.  The parts of edge tiles outside the image hold
         * (0, 0, 0x2c). */
        const tmsize_t tlsize = TIFFTileSize(tif);
        std::vector<uint8_t> buf((size_t)tlsize);
        const uint32_t tilesPerRow = (width + tlwidth - 1) / tlwidth;
        const uint32_t tilesPerCol = (length + tllength - 1) / tllength;
        uint32_t lastWidth = width % tlwidth;
        uint32_t lastLength = length % tllength;
        if (lastWidth == 0)
        {
            lastWidth = tlwidth;
        }
        if (lastLength == 0)
        {
            lastLength = tllength;
        }
        const uint32_t thisSpp =
            planarconfig == PLANARCONFIG_CONTIG ? 0 : (kRgbaSpp - 1);
        for (uint32_t s = 0; s <= thisSpp; s++)
        {
            for (uint32_t coltile = 0; coltile < tilesPerCol; coltile++)
            {
                const uint32_t thisTllength =
                    coltile < tilesPerCol - 1 ? tllength : lastLength;
                for (uint32_t rowtile = 0; rowtile < tilesPerRow; rowtile++)
                {
                    memset(buf.data(), 0x1e, buf.size());
                    const uint32_t thisTlwidth =
                        rowtile < tilesPerRow - 1 ? tlwidth : lastWidth;
                    size_t j = 0;
                    for (uint32_t row = 0; row < thisTllength; row++)
                    {
                        uint32_t k = 0;
                        for (; k < thisTlwidth; k++)
                        {
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 0)
                            {
                                buf[j++] = (uint8_t)(row + coltile * tllength);
                            }
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 1)
                            {
                                buf[j++] = (uint8_t)(k + rowtile * tlwidth);
                            }
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 2)
                            {
                                buf[j++] = 0xfe;
                            }
                        }
                        for (; k < tlwidth; k++)
                        {
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 0)
                            {
                                buf[j++] = 0;
                            }
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 1)
                            {
                                buf[j++] = 0;
                            }
                            if (planarconfig == PLANARCONFIG_CONTIG || s == 2)
                            {
                                buf[j++] = 0x2c;
                            }
                        }
                    }
                    const uint32_t i = s * tilesPerRow * tilesPerCol +
                                       coltile * tilesPerRow + rowtile;
                    ASSERT_NE(TIFFWriteEncodedTile(tif, i, buf.data(), 0), -1)
                        << "tile " << i;
                }
            }
        }
    }
    else
    {
        /* SEPARATE strips: RRRR GGGG BBBB, each all lines per strip. */
        const tmsize_t stripSize = TIFFStripSize(tif);
        const tmsize_t scanlineSize = TIFFScanlineSize(tif);
        std::vector<uint8_t> buf((size_t)stripSize);
        uint32_t thisStrip = 0;
        uint32_t lastLength = length % rowsPerStrip;
        const uint32_t lastStripStart = (length / rowsPerStrip) * rowsPerStrip;
        if (lastLength == 0)
        {
            lastLength = rowsPerStrip;
        }
        for (uint16_t s = 0; s < kRgbaSpp; s++)
        {
            tmsize_t thisStripSize = stripSize;
            uint32_t thisRowsPerStrip = rowsPerStrip;
            for (uint32_t i = 0; i < length; i += rowsPerStrip)
            {
                if (i >= lastStripStart)
                {
                    thisRowsPerStrip = lastLength;
                    thisStripSize = scanlineSize * lastLength;
                }
                size_t m = 0;
                for (uint32_t j = 0; j < thisRowsPerStrip; j++)
                {
                    for (uint32_t k = 0; k < width; k++)
                    {
                        if (s == 0)
                        {
                            buf[m++] = (uint8_t)(i + j);
                        }
                        else if (s == 1)
                        {
                            buf[m++] = (uint8_t)k;
                        }
                        else
                        {
                            buf[m++] = 0xfe;
                        }
                    }
                }
                ASSERT_EQ(TIFFWriteEncodedStrip(tif, thisStrip, buf.data(),
                                                thisStripSize),
                          thisStripSize)
                    << "strip " << thisStrip;
                thisStrip++;
            }
        }
    }
}

/* Write one IFD of the pattern with the given geometry and Orientation
 * tag ("wl"; the retired program also declared wb/w8l/w8b modes but never
 * used them). */
void writeRgbaTestFile(MemoryTiff &mem, uint32_t width, uint32_t length,
                       uint32_t rowsPerStrile, bool tiled, uint16_t orientation,
                       uint16_t planarconfig)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("wl", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, kRgbaSpp), 1);
    if (tiled)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, rowsPerStrile), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, rowsPerStrile), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrile), 1);
    }
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, planarconfig), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ORIENTATION, orientation), 1);
    ASSERT_NO_FATAL_FAILURE(
        writeRgbaImageData(tif, width, length, tiled, planarconfig));
    ASSERT_EQ(TIFFWriteDirectory(tif), 1);
    TIFFClose(tif);
}

/* The corner-pixel check of the retired test_RGBAImage.c, verbatim: the
 * image's four corner pixels (I0..I3 in Z order, offsets applied) must
 * sit at the raster positions that the file orientation, the requested
 * orientation and the raster origin rule determine.  isRgbaStrip selects
 * TIFFReadRGBAStrip()'s rule: the data always start at the beginning of
 * the raster (TOPLEFT), while the image itself is still flipped. */
::testing::AssertionResult
checkRgbaCornerPixels(const RgbaGeom &geom, const uint32_t *raster, uint32_t rw,
                      uint32_t rh, uint16_t orientation, bool isRgbaStrip)
{
    struct Coordinate
    {
        uint32_t x;
        uint32_t y;
    };

    if (rh == 0 || rw == 0)
    {
        return ::testing::AssertionSuccess();
    }

    const uint64_t rasterSize = (uint64_t)rw * rh;
    const uint32_t rwmin = std::min(rw, geom.width - (uint32_t)geom.colOffset);
    const uint32_t rhmin = std::min(rh, geom.height - (uint32_t)geom.rowOffset);
    const uint32_t xcolStart = (uint32_t)geom.colOffset;
    const uint32_t xrowStart = (uint32_t)geom.rowOffset;

    /* Corner pixel values in Z order: P0---P1 / P2---P3. */
    uint32_t I[4];
    I[0] = rgbaPack((uint8_t)xrowStart, (uint8_t)xcolStart, 0xfe);
    I[1] = rgbaPack((uint8_t)xrowStart, (uint8_t)(xcolStart + rwmin - 1), 0xfe);
    I[2] = rgbaPack((uint8_t)(xrowStart + rhmin - 1), (uint8_t)xcolStart, 0xfe);
    I[3] = rgbaPack((uint8_t)(xrowStart + rhmin - 1),
                    (uint8_t)(xcolStart + rwmin - 1), 0xfe);

    /* The orientation of the data from the file as stored in the raster:
     * the location of the first pixel from the file. */
    int firstPixelAt = ORIENTATION_TOPLEFT;
    const uint16_t req = geom.reqOrientation;
    switch (orientation)
    {
        case ORIENTATION_TOPLEFT:
        case ORIENTATION_LEFTTOP:
            if (req == ORIENTATION_TOPRIGHT || req == ORIENTATION_RIGHTTOP)
            {
                firstPixelAt = ORIENTATION_TOPRIGHT;
            }
            else if (req == ORIENTATION_BOTRIGHT || req == ORIENTATION_RIGHTBOT)
            {
                firstPixelAt = ORIENTATION_BOTRIGHT;
            }
            else if (req == ORIENTATION_BOTLEFT || req == ORIENTATION_LEFTBOT)
            {
                firstPixelAt = ORIENTATION_BOTLEFT;
            }
            break;
        case ORIENTATION_TOPRIGHT:
        case ORIENTATION_RIGHTTOP:
            if (req == ORIENTATION_TOPLEFT || req == ORIENTATION_LEFTTOP)
            {
                firstPixelAt = ORIENTATION_TOPRIGHT;
            }
            else if (req == ORIENTATION_BOTRIGHT || req == ORIENTATION_RIGHTBOT)
            {
                firstPixelAt = ORIENTATION_BOTLEFT;
            }
            else if (req == ORIENTATION_BOTLEFT || req == ORIENTATION_LEFTBOT)
            {
                firstPixelAt = ORIENTATION_BOTRIGHT;
            }
            break;
        case ORIENTATION_BOTRIGHT:
        case ORIENTATION_RIGHTBOT:
            if (req == ORIENTATION_TOPLEFT || req == ORIENTATION_LEFTTOP)
            {
                firstPixelAt = ORIENTATION_BOTRIGHT;
            }
            else if (req == ORIENTATION_TOPRIGHT || req == ORIENTATION_RIGHTTOP)
            {
                firstPixelAt = ORIENTATION_BOTLEFT;
            }
            else if (req == ORIENTATION_BOTLEFT || req == ORIENTATION_LEFTBOT)
            {
                firstPixelAt = ORIENTATION_TOPRIGHT;
            }
            break;
        case ORIENTATION_BOTLEFT:
        case ORIENTATION_LEFTBOT:
            if (req == ORIENTATION_TOPLEFT || req == ORIENTATION_LEFTTOP)
            {
                firstPixelAt = ORIENTATION_BOTLEFT;
            }
            else if (req == ORIENTATION_TOPRIGHT || req == ORIENTATION_RIGHTTOP)
            {
                firstPixelAt = ORIENTATION_BOTRIGHT;
            }
            else if (req == ORIENTATION_BOTRIGHT || req == ORIENTATION_RIGHTBOT)
            {
                firstPixelAt = ORIENTATION_TOPRIGHT;
            }
            break;
        default:
            break;
    }

    /* The raster origin: which corner of the raster the image occupies. */
    Coordinate Pbase[4];
    const uint32_t padX = rw >= rwmin ? rw - rwmin : 0;
    const uint32_t padY = rh >= rhmin ? rh - rhmin : 0;
    if (isRgbaStrip)
    {
        Pbase[0] = {0, 0};
        Pbase[1] = {rwmin - 1, 0};
        Pbase[2] = {0, rhmin - 1};
        Pbase[3] = {rwmin - 1, rhmin - 1};
    }
    else
    {
        switch (req)
        {
            case ORIENTATION_TOPLEFT:
            case ORIENTATION_LEFTTOP:
                Pbase[0] = {0, 0};
                Pbase[1] = {rwmin - 1, 0};
                Pbase[2] = {0, rhmin - 1};
                Pbase[3] = {rwmin - 1, rhmin - 1};
                break;
            case ORIENTATION_TOPRIGHT:
            case ORIENTATION_RIGHTTOP:
                Pbase[0] = {padX, 0};
                Pbase[1] = {rw - 1, 0};
                Pbase[2] = {padX, rhmin - 1};
                Pbase[3] = {rw - 1, rhmin - 1};
                break;
            case ORIENTATION_BOTRIGHT:
            case ORIENTATION_RIGHTBOT:
                Pbase[0] = {padX, padY};
                Pbase[1] = {rw - 1, padY};
                Pbase[2] = {padX, rh - 1};
                Pbase[3] = {rw - 1, rh - 1};
                break;
            case ORIENTATION_BOTLEFT:
            case ORIENTATION_LEFTBOT:
                Pbase[0] = {0, padY};
                Pbase[1] = {rwmin - 1, padY};
                Pbase[2] = {0, rh - 1};
                Pbase[3] = {rwmin - 1, rh - 1};
                break;
            default:
                return ::testing::AssertionFailure()
                       << "bad requested orientation " << req;
        }
    }

    /* The Z-order permutation set by where the file's first pixel lands. */
    Coordinate P[4];
    switch (firstPixelAt)
    {
        case ORIENTATION_TOPLEFT:
            P[0] = Pbase[0];
            P[1] = Pbase[1];
            P[2] = Pbase[2];
            P[3] = Pbase[3];
            break;
        case ORIENTATION_TOPRIGHT:
            P[0] = Pbase[1];
            P[1] = Pbase[0];
            P[2] = Pbase[3];
            P[3] = Pbase[2];
            break;
        case ORIENTATION_BOTRIGHT:
            P[0] = Pbase[3];
            P[1] = Pbase[2];
            P[2] = Pbase[1];
            P[3] = Pbase[0];
            break;
        case ORIENTATION_BOTLEFT:
            P[0] = Pbase[2];
            P[1] = Pbase[3];
            P[2] = Pbase[0];
            P[3] = Pbase[1];
            break;
        default:
            return ::testing::AssertionFailure()
                   << "bad firstPixelAt " << firstPixelAt;
    }

    for (int i = 0; i < 4; i++)
    {
        const uint64_t roff = (uint64_t)P[i].y * rw + P[i].x;
        if (roff >= rasterSize)
        {
            return ::testing::AssertionFailure()
                   << "corner " << i << " offset " << roff
                   << " exceeds the raster size";
        }
        if (raster[roff] != I[i])
        {
            return ::testing::AssertionFailure()
                   << "corner P" << i << " at raster (" << P[i].x << ", "
                   << P[i].y << ") holds 0x" << std::hex << raster[roff]
                   << ", expected 0x" << I[i] << std::dec
                   << " (file orientation " << orientation << ", requested "
                   << req << ")";
        }
    }
    return ::testing::AssertionSuccess();
}

} // namespace

namespace
{

/* One TIFFRGBAImageGet() with the given offsets into a raster of the
 * given size (zero raster dimensions fall back to the image size, as the
 * retired program's helper did).  Returns false when the read fails;
 * on success the corner pixels are checked. */
bool rgbaGetWithOffsets(TIFF *tif, uint32_t imgWidth, uint32_t imgLength,
                        int colOffset, int rowOffset, uint32_t rWidth,
                        uint32_t rHeight, uint16_t orientation,
                        uint16_t reqOrientation)
{
    uint32_t rw = rWidth, rh = rHeight;
    if (rw == 0 || rh == 0)
    {
        rw = imgWidth;
        rh = imgLength;
    }
    std::vector<uint32_t> raster(size_t{rw} * rh, kRgbaBackground);
    char emsg[1024] = "";
    TIFFRGBAImage img;
    if (!TIFFRGBAImageBegin(&img, tif, 0, emsg))
    {
        ADD_FAILURE() << "TIFFRGBAImageBegin: " << emsg;
        return false;
    }
    img.req_orientation = reqOrientation;
    img.col_offset = colOffset;
    img.row_offset = rowOffset;
    const int ok = TIFFRGBAImageGet(&img, raster.data(), rw, rh);
    TIFFRGBAImageEnd(&img);
    if (ok != 1)
    {
        return false;
    }
    const RgbaGeom geom = {imgWidth, imgLength, colOffset, rowOffset,
                           reqOrientation};
    EXPECT_TRUE(
        checkRgbaCornerPixels(geom, raster.data(), rw, rh, orientation, false))
        << "offsets (" << colOffset << ", " << rowOffset << ") raster " << rw
        << "x" << rh;
    return true;
}

/* The raster-size and offset sub-cases of the retired program for one
 * written file, expected successes then expected failures. */
void runRgbaGetMatrixCell(MemoryTiff &mem, uint32_t w, uint32_t l, bool tiled,
                          uint16_t orientation, uint16_t req)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);

    /* Rasters of the image size, larger and smaller. */
    EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, 0, 0, w, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w, l + 2, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w, l - 1, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w - 3, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w - 5, l - 1, orientation, req));
    /* Rasters wider than the image (allowed from v4.7.1 on). */
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w + 2, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, 0, w + 2, l + 2, orientation, req));
    /* Zero raster dimensions fall back to the image size. */
    EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, 0, 0, w, 0, orientation, req));
    EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, 0, 0, 0, l, orientation, req));
    EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, 0, 0, 0, 0, orientation, req));

    /* Row offsets. */
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, (int)(l - 1), w, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, (int)(l - 4), w, 4, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, 0, (int)(l - 4), w, 2, orientation, req));
    /* Column offsets. */
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, (int)(w - 2), 0, w, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, (int)(w - 2), 0, 2, l, orientation, req));
    EXPECT_TRUE(
        rgbaGetWithOffsets(tif, w, l, (int)(w - 3), 0, 2, l, orientation, req));
    /* Both. */
    EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, (int)(w - 4), (int)(l - 2), w, l,
                                   orientation, req));

    /* For tiled images read the last tiles into a raster of full tile
     * size (padded lines and columns; issue #791), and into a larger
     * raster still. */
    if (tiled)
    {
        uint32_t tw = 0, th = 0;
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw), 1);
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILELENGTH, &th), 1);
        if (w > tw && l > th)
        {
            const uint32_t lOff = l - ((l % th) ? (l % th) : th);
            EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, 0, (int)lOff, tw, th,
                                           orientation, req));
            const uint32_t wOff = w - ((w % tw) ? (w % tw) : tw);
            EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, (int)wOff, (int)lOff, tw,
                                           th, orientation, req));
            EXPECT_TRUE(rgbaGetWithOffsets(tif, w, l, (int)wOff, (int)lOff,
                                           tw + 5, th + 5, orientation, req));
        }
    }

    /* Out-of-range offsets must fail. */
    EXPECT_FALSE(
        rgbaGetWithOffsets(tif, w, l, 0, (int)l, w, l, orientation, req));
    EXPECT_FALSE(
        rgbaGetWithOffsets(tif, w, l, 0, (int)(l + 5), w, l, orientation, req));
    EXPECT_FALSE(rgbaGetWithOffsets(tif, w, l, 0, -10, w, l, orientation, req));
    EXPECT_FALSE(
        rgbaGetWithOffsets(tif, w, l, (int)w, 0, w, l, orientation, req));
    EXPECT_FALSE(
        rgbaGetWithOffsets(tif, w, l, (int)(w + 5), 0, w, l, orientation, req));
    EXPECT_FALSE(rgbaGetWithOffsets(tif, w, l, -15, 0, w, l, orientation, req));
    EXPECT_FALSE(
        rgbaGetWithOffsets(tif, w, l, -20, -30, w, l, orientation, req));
    TIFFClose(tif);
}

void runRgbaGetMatrix(bool tiled, uint16_t planar)
{
    for (uint16_t orientation = ORIENTATION_TOPLEFT;
         orientation <= ORIENTATION_LEFTBOT; orientation++)
    {
        for (uint16_t req = ORIENTATION_TOPLEFT; req <= ORIENTATION_LEFTBOT;
             req++)
        {
            for (const auto &size :
                 {std::pair<uint32_t, uint32_t>{16, 16}, {28, 24}})
            {
                const uint32_t w = size.first, l = size.second;
                MemoryTiff mem;
                ASSERT_NO_FATAL_FAILURE(writeRgbaTestFile(mem, w, l, 16, tiled,
                                                          orientation, planar));
                ASSERT_NO_FATAL_FAILURE(
                    runRgbaGetMatrixCell(mem, w, l, tiled, orientation, req))
                    << "orientation " << orientation << " requested " << req
                    << " size " << w << "x" << l;
            }
        }
    }
}

} // namespace

TEST(RGBAImageGetMatrix, StrippedContig)
{
    runRgbaGetMatrix(false, PLANARCONFIG_CONTIG);
}

TEST(RGBAImageGetMatrix, StrippedSeparate)
{
    runRgbaGetMatrix(false, PLANARCONFIG_SEPARATE);
}

TEST(RGBAImageGetMatrix, TiledContig)
{
    runRgbaGetMatrix(true, PLANARCONFIG_CONTIG);
}

TEST(RGBAImageGetMatrix, TiledSeparate)
{
    runRgbaGetMatrix(true, PLANARCONFIG_SEPARATE);
}
