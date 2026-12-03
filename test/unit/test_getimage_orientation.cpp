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
