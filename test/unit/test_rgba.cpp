/*
 * Black-box tests for the RGBA image interface (tif_getimage.c):
 * TIFFReadRGBAImage, TIFFReadRGBAImageOriented, TIFFReadRGBAStrip,
 * TIFFReadRGBAStripExt, TIFFReadRGBATile, TIFFReadRGBATileExt,
 * TIFFRGBAImageOK, TIFFRGBAImageBegin, TIFFRGBAImageGet and
 * TIFFRGBAImageEnd.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every pixel of the 8-bit test images holds a value computed from its
 * (row, column, sample) position, so that a misplaced or mirrored row or
 * column is detected exactly; every raster entry is compared.  Rasters are
 * poisoned before each read so that entries the library does not write are
 * detected.  The files are uncompressed, written without an Orientation tag
 * (so the default, ORIENTATION_TOPLEFT, applies).
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* The emsg buffer size in the TIFFRGBAImageOK/Begin prototypes. */
constexpr size_t kEmsgSize = 1024;

/* The value raster entries hold before a read. */
constexpr uint32_t kPoison = 0xDEADBEEFu;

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

std::vector<std::string> warningsSince(ErrorCapture &cap, const Mark &m)
{
    return {cap.warnings().begin() + static_cast<std::ptrdiff_t>(m.warnings),
            cap.warnings().end()};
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

/* ===================================================================
 * Pixels
 * =================================================================== */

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

/* The value of one 8-bit sample: distinct per row, column and sample. */
uint8_t sample(uint32_t row, uint32_t col, uint16_t s)
{
    return static_cast<uint8_t>((row * 61u + col * 13u + s * 83u + 7u) & 0xFFu);
}

/* The RGBA value of an 8-bit RGB or greyscale image pixel; alpha is 255. */
Rgba expected(uint16_t spp, uint32_t row, uint32_t col)
{
    if (spp == 1)
    {
        const uint8_t v = sample(row, col, 0);
        return {v, v, v, 255};
    }
    return {sample(row, col, 0), sample(row, col, 1), sample(row, col, 2), 255};
}

/* The contiguous scanlines of an 8-bit image filled with sample(). */
std::vector<uint8_t> imageBytes(uint32_t width, uint32_t length, uint16_t spp)
{
    std::vector<uint8_t> buf;
    for (uint32_t row = 0; row < length; row++)
    {
        for (uint32_t col = 0; col < width; col++)
        {
            for (uint16_t s = 0; s < spp; s++)
            {
                buf.push_back(sample(row, col, s));
            }
        }
    }
    return buf;
}

/* ===================================================================
 * Writing test images
 * =================================================================== */

struct Layout
{
    uint32_t width;
    uint32_t length;
    uint16_t spp;
    uint16_t bps;
    uint16_t photometric;
    /* Stripped when tileWidth is 0. */
    uint32_t rowsPerStrip;
    uint32_t tileWidth;
    uint32_t tileLength;
};

Layout stripped(uint32_t width, uint32_t length, uint16_t spp,
                uint32_t rowsPerStrip)
{
    return {width,
            length,
            spp,
            8,
            static_cast<uint16_t>(spp == 3 ? PHOTOMETRIC_RGB
                                           : PHOTOMETRIC_MINISBLACK),
            rowsPerStrip,
            0,
            0};
}

void setTags(TIFF *tif, const Layout &l)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, l.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, l.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, l.spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, l.bps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, l.photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
    if (l.tileWidth != 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, l.tileWidth), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, l.tileLength), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, l.rowsPerStrip), 1);
    }
}

/*
 * Write a stripped image from its contiguous scanlines.  Strip shortStrip,
 * if set, is written raw with only half of its bytes, so that its
 * StripByteCounts entry is too small to decode.
 */
void writeStripped(MemoryTiff &mt, const Layout &l,
                   const std::vector<uint8_t> &bytes,
                   const std::vector<uint16_t> *cmap = nullptr,
                   uint32_t shortStrip = static_cast<uint32_t>(-1))
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), l));
    if (cmap != nullptr)
    {
        const size_t n = cmap->size() / 3;
        std::vector<uint16_t> c = *cmap;
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, c.data(),
                               c.data() + n, c.data() + 2 * n),
                  1);
    }
    const size_t scanline =
        size_t{l.width} * l.spp * l.bps / 8; /* bps is a multiple of 8 */
    const uint32_t nstrips = (l.length + l.rowsPerStrip - 1) / l.rowsPerStrip;
    ASSERT_EQ(TIFFNumberOfStrips(tif.get()), nstrips);
    for (uint32_t s = 0; s < nstrips; s++)
    {
        const uint32_t row0 = s * l.rowsPerStrip;
        const uint32_t rows = std::min(l.rowsPerStrip, l.length - row0);
        std::vector<uint8_t> buf(
            bytes.begin() + static_cast<std::ptrdiff_t>(row0 * scanline),
            bytes.begin() +
                static_cast<std::ptrdiff_t>((row0 + rows) * scanline));
        const tmsize_t size = static_cast<tmsize_t>(buf.size());
        if (s == shortStrip)
        {
            ASSERT_EQ(TIFFWriteRawStrip(tif.get(), s, buf.data(), size / 2),
                      size / 2);
        }
        else
        {
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(), size),
                      size);
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The padding sample value written outside the image in edge tiles. */
constexpr uint8_t kTilePadding = 0xC5;

/*
 * Write a tiled 8-bit image filled with sample(); the parts of edge tiles
 * outside the image hold kTilePadding.  Tile shortTile, if set, is written
 * raw with only half of its bytes.
 */
void writeTiled(MemoryTiff &mt, const Layout &l,
                uint32_t shortTile = static_cast<uint32_t>(-1))
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), l));
    const uint32_t across = (l.width + l.tileWidth - 1) / l.tileWidth;
    const uint32_t down = (l.length + l.tileLength - 1) / l.tileLength;
    ASSERT_EQ(TIFFNumberOfTiles(tif.get()), across * down);
    for (uint32_t ty = 0; ty < down; ty++)
    {
        for (uint32_t tx = 0; tx < across; tx++)
        {
            std::vector<uint8_t> buf;
            for (uint32_t r = 0; r < l.tileLength; r++)
            {
                for (uint32_t c = 0; c < l.tileWidth; c++)
                {
                    for (uint16_t s = 0; s < l.spp; s++)
                    {
                        const uint32_t row = ty * l.tileLength + r;
                        const uint32_t col = tx * l.tileWidth + c;
                        buf.push_back(row < l.length && col < l.width
                                          ? sample(row, col, s)
                                          : kTilePadding);
                    }
                }
            }
            const uint32_t t = ty * across + tx;
            const tmsize_t size = static_cast<tmsize_t>(buf.size());
            if (t == shortTile)
            {
                ASSERT_EQ(TIFFWriteRawTile(tif.get(), t, buf.data(), size / 2),
                          size / 2);
            }
            else
            {
                ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(), size),
                          size);
            }
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Write an 8-bit stripped image filled with sample(). */
void writeSimple(MemoryTiff &mt, uint32_t width, uint32_t length, uint16_t spp,
                 uint32_t rowsPerStrip)
{
    ASSERT_NO_FATAL_FAILURE(
        writeStripped(mt, stripped(width, length, spp, rowsPerStrip),
                      imageBytes(width, length, spp)));
}

/*
 * Check a whole-image raster of the image's own size in the default
 * bottom-up layout: raster row 0 is the bottom image row.
 */
void expectBottomUp(const std::vector<uint32_t> &raster, uint32_t width,
                    uint32_t length, uint16_t spp)
{
    ASSERT_EQ(raster.size(), size_t{width} * length);
    for (uint32_t row = 0; row < length; row++)
    {
        for (uint32_t col = 0; col < width; col++)
        {
            EXPECT_TRUE(isPixel(raster[(length - 1 - row) * width + col],
                                expected(spp, row, col)))
                << "image row " << row << " col " << col;
        }
    }
}

/* ===================================================================
 * TIFFReadRGBAImage and TIFFReadRGBAImageOriented
 * =================================================================== */

/*
 * An 8-bit RGB image is returned with each sample in its packed position
 * and alpha 255.  The default layout is bottom-up: raster row 0 holds the
 * bottom image row.  stop_on_error makes no difference to a good image.
 */
TEST(ReadRGBAImage, Rgb8IsBottomUp)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 4, 4, 3, 4));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (int stop : {0, 1})
    {
        std::vector<uint32_t> raster(16, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 4, 4, raster.data(), stop), 1)
            << "stop " << stop;
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 4, 4, 3));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* A greyscale image has R = G = B = the sample value, alpha 255. */
TEST(ReadRGBAImage, Grey8IsBottomUp)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 4, 4, 1, 4));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(16, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 4, 4, raster.data(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 4, 4, 1));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * The whole-image read is the same for a multi-strip file (including a
 * final short strip) and for a tiled file with edge tiles.
 */
TEST(ReadRGBAImage, MultiStripAndTiledFiles)
{
    {
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 5, 7, 3, 3));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(35, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 5, 7, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 5, 7, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    {
        MemoryTiff mt;
        /* 32x32 tiles: see UncompressedTileSizeQuirk for why not 16x16. */
        ASSERT_NO_FATAL_FAILURE(
            writeTiled(mt, {40, 36, 3, 8, PHOTOMETRIC_RGB, 0, 32, 32}));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(40 * 36, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 40, 36, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 40, 36, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * TIFFReadRGBAImageOriented places the raster origin in the requested
 * corner: TOPLEFT is top-down, BOTLEFT is the TIFFReadRGBAImage layout,
 * and the RIGHT orientations mirror each row.
 */
TEST(ReadRGBAImage, OrientedPlacesOriginInRequestedCorner)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 3;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, h));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    struct Case
    {
        int orientation;
        bool bottomUp;
        bool mirrored;
    };
    const Case cases[] = {{ORIENTATION_TOPLEFT, false, false},
                          {ORIENTATION_TOPRIGHT, false, true},
                          {ORIENTATION_BOTRIGHT, true, true},
                          {ORIENTATION_BOTLEFT, true, false}};
    for (const Case &c : cases)
    {
        std::vector<uint32_t> raster(w * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), w, h, raster.data(),
                                            c.orientation, 0),
                  1)
            << "orientation " << c.orientation;
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                const uint32_t rr = c.bottomUp ? h - 1 - row : row;
                const uint32_t rc = c.mirrored ? w - 1 - col : col;
                EXPECT_TRUE(isPixel(raster[rr * w + rc], expected(3, row, col)))
                    << "orientation " << c.orientation << " image row " << row
                    << " col " << col;
            }
        }
    }

    /* BOTLEFT is exactly what TIFFReadRGBAImage returns. */
    std::vector<uint32_t> oneShot(w * h, kPoison);
    std::vector<uint32_t> botLeft(w * h, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, oneShot.data(), 0), 1);
    EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), w, h, botLeft.data(),
                                        ORIENTATION_BOTLEFT, 0),
              1);
    EXPECT_EQ(oneShot, botLeft);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A raster larger than the image: the documentation says the image is
 * placed in the lower-left part of the raster, with the raster origin in
 * the lower-left corner (raster row 0 at the bottom).  In fact the image
 * occupies the LAST rows of the raster: for a 4x3 image in a 6x5 raster,
 * raster rows 2-4 hold image rows 2, 1, 0 (still bottom-up), in columns
 * 0-3.  Read with the documented convention, that is the upper-left part
 * of the raster, with empty rows below it.  Pinned as current behaviour.
 * The entries outside the image area are not written.
 */
TEST(ReadRGBAImage, LargerRasterPlacesImageInLastRows)
{
    constexpr uint32_t rw = 6;
    constexpr uint32_t rh = 5;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 4, 3, 3, 3));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(rw * rh, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), rw, rh, raster.data(), 0), 1);
    for (uint32_t y = 0; y < rh; y++)
    {
        for (uint32_t x = 0; x < rw; x++)
        {
            const uint32_t v = raster[y * rw + x];
            if (y >= rh - 3 && x < 4)
            {
                EXPECT_TRUE(isPixel(v, expected(3, rh - 1 - y, x)))
                    << "raster y " << y << " x " << x;
            }
            else
            {
                EXPECT_EQ(v, kPoison) << "raster y " << y << " x " << x;
            }
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFRGBAImageOK, TIFFRGBAImageBegin, TIFFRGBAImageGet, TIFFRGBAImageEnd
 * =================================================================== */

/* Write an 8-bit palette image with the given indices and ColorMap. */
void writePalette(MemoryTiff &mt, const std::vector<uint8_t> &indices,
                  uint32_t width, uint32_t length,
                  const std::vector<uint16_t> &cmap)
{
    const Layout l = {width, length, 1, 8, PHOTOMETRIC_PALETTE, length, 0, 0};
    ASSERT_NO_FATAL_FAILURE(writeStripped(mt, l, indices, &cmap));
}

/* A 256-entry ColorMap (red, then green, then blue) with all values < 256. */
std::vector<uint16_t> smallColormap()
{
    std::vector<uint16_t> cmap(3 * 256);
    for (uint32_t i = 0; i < 256; i++)
    {
        cmap[i] = static_cast<uint16_t>(i);
        cmap[256 + i] = static_cast<uint16_t>(255 - i);
        cmap[512 + i] = 0x12;
    }
    return cmap;
}

/* TIFFRGBAImageOK accepts 8-bit greyscale, RGB and palette images. */
TEST(RGBAImageOK, AcceptsSupportedLayouts)
{
    MemoryTiff grey;
    MemoryTiff rgb;
    MemoryTiff palette;
    ASSERT_NO_FATAL_FAILURE(writeSimple(grey, 4, 4, 1, 4));
    ASSERT_NO_FATAL_FAILURE(writeSimple(rgb, 4, 4, 3, 4));
    ASSERT_NO_FATAL_FAILURE(writePalette(palette, std::vector<uint8_t>(16, 1),
                                         4, 4, smallColormap()));
    for (MemoryTiff *mt : {&grey, &rgb, &palette})
    {
        ErrorCapture cap;
        auto tif = adopt(mt->open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        EXPECT_STREQ(emsg, "");
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * A 32-bit image is rejected with a message in emsg (and no diagnostic);
 * TIFFRGBAImageBegin fails with the same message, and TIFFReadRGBAImage
 * reports it as an error and returns 0 without writing the raster.
 */
TEST(RGBAImageOK, Rejects32BitSamplesWithMessage)
{
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        const Layout l = {2, 2, 1, 32, PHOTOMETRIC_MINISBLACK, 2, 0, 0};
        ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), l));
        std::vector<uint32_t> px = {1, 2, 3, 4};
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, px.data(), 16), 16);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    const char *message = "Sorry, can not handle images with 32-bit samples";

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
    EXPECT_STREQ(emsg, message);
    EXPECT_TRUE(cap.errors().empty());

    char bmsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    EXPECT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, bmsg), 0);
    EXPECT_STREQ(bmsg, message);
    EXPECT_TRUE(cap.errors().empty());

    const Mark m = mark(cap);
    std::vector<uint32_t> raster(4, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 0), 0);
    const auto errors = errorsSince(cap, m);
    EXPECT_EQ(errors.size(), 1u);
    EXPECT_TRUE(anyContains(errors, message));
    EXPECT_EQ(raster, std::vector<uint32_t>(4, kPoison));
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * The Begin/Get/End cycle produces the same raster as the one-shot
 * TIFFReadRGBAImage; Begin records the image size and the default
 * orientations, and Get may be called again on the same state with the
 * same result.
 */
TEST(RGBAImageGet, BeginGetEndEqualsOneShot)
{
    constexpr uint32_t w = 5;
    constexpr uint32_t h = 4;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 3));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    std::vector<uint32_t> oneShot(w * h, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, oneShot.data(), 0), 1);

    char emsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, emsg), 1);
    EXPECT_STREQ(emsg, "");
    EXPECT_EQ(img.tif, tif.get());
    EXPECT_EQ(img.width, w);
    EXPECT_EQ(img.height, h);
    EXPECT_EQ(img.bitspersample, 8);
    EXPECT_EQ(img.samplesperpixel, 3);
    EXPECT_EQ(img.photometric, PHOTOMETRIC_RGB);
    EXPECT_EQ(img.orientation, ORIENTATION_TOPLEFT);
    EXPECT_EQ(img.req_orientation, ORIENTATION_BOTLEFT);

    std::vector<uint32_t> first(w * h, kPoison);
    std::vector<uint32_t> second(w * h, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, first.data(), w, h), 1);
    EXPECT_EQ(TIFFRGBAImageGet(&img, second.data(), w, h), 1);
    TIFFRGBAImageEnd(&img);

    EXPECT_EQ(first, oneShot);
    EXPECT_EQ(second, oneShot);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A raster shorter than the image receives the top rows of the image,
 * still bottom-up: with a 2-row raster, raster row 1 is image row 0 and
 * raster row 0 is image row 1.
 */
TEST(RGBAImageGet, HonoursPartialRasterHeight)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 5;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 2));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    char emsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 1, emsg), 1);
    std::vector<uint32_t> raster(w * 2 + 4, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), w, 2), 1);
    TIFFRGBAImageEnd(&img);

    for (uint32_t y = 0; y < 2; y++)
    {
        for (uint32_t x = 0; x < w; x++)
        {
            EXPECT_TRUE(isPixel(raster[y * w + x], expected(3, 1 - y, x)))
                << "raster y " << y << " x " << x;
        }
    }
    /* Nothing is written past the raster. */
    for (size_t i = w * 2; i < raster.size(); i++)
    {
        EXPECT_EQ(raster[i], kPoison) << "entry " << i;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFReadRGBAStrip and TIFFReadRGBAStripExt
 * =================================================================== */

/*
 * Each strip is returned bottom-up in a raster of width x RowsPerStrip.
 * For the final short strip (one row of a 7-row image with 3 rows per
 * strip), the last image row is at the start of the raster and the rest
 * of the raster is not written.
 */
TEST(ReadRGBAStrip, WholeStripsIncludingFinalShortStrip)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 7;
    constexpr uint32_t rps = 3;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, rps));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    for (uint32_t row0 = 0; row0 < h; row0 += rps)
    {
        const uint32_t rows = std::min(rps, h - row0);
        std::vector<uint32_t> raster(w * rps, kPoison);
        EXPECT_EQ(TIFFReadRGBAStrip(tif.get(), row0, raster.data()), 1)
            << "row " << row0;
        for (uint32_t y = 0; y < rps; y++)
        {
            for (uint32_t x = 0; x < w; x++)
            {
                const uint32_t v = raster[y * w + x];
                if (y < rows)
                {
                    EXPECT_TRUE(isPixel(v, expected(3, row0 + rows - 1 - y, x)))
                        << "strip row " << row0 << " raster y " << y << " x "
                        << x;
                }
                else
                {
                    EXPECT_EQ(v, kPoison) << "strip row " << row0
                                          << " raster y " << y << " x " << x;
                }
            }
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The Ext variant gives the same result on a good file either way. */
TEST(ReadRGBAStrip, ExtMatchesOnGoodFile)
{
    constexpr uint32_t w = 4;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, 6, 1, 3));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> plain(w * 3, kPoison);
    ASSERT_EQ(TIFFReadRGBAStrip(tif.get(), 3, plain.data()), 1);
    for (int stop : {0, 1})
    {
        std::vector<uint32_t> ext(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 3, ext.data(), stop), 1)
            << "stop " << stop;
        EXPECT_EQ(ext, plain) << "stop " << stop;
    }
    for (uint32_t y = 0; y < 3; y++)
    {
        for (uint32_t x = 0; x < w; x++)
        {
            EXPECT_TRUE(isPixel(plain[y * w + x], expected(1, 5 - y, x)))
                << "raster y " << y << " x " << x;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Uncompressed strip data has no structure to check, so patched bytes are
 * not detected: both stop_on_error settings succeed and return the patched
 * values.
 */
TEST(ReadRGBAStrip, PatchedUncompressedDataIsNotDetected)
{
    constexpr uint32_t w = 4;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, 2, 3, 2));
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        const uint64_t off = TIFFGetStrileOffset(tif.get(), 0);
        tif.reset();
        ASSERT_TRUE(cap.errors().empty());
        /* Overwrite the first pixel (image row 0, column 0). */
        ASSERT_LT(off + 3, mt.data().size());
        mt.data()[off] = 0x11;
        mt.data()[off + 1] = 0x22;
        mt.data()[off + 2] = 0x33;
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (int stop : {0, 1})
    {
        std::vector<uint32_t> raster(w * 2, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 0, raster.data(), stop), 1)
            << "stop " << stop;
        for (uint32_t y = 0; y < 2; y++)
        {
            for (uint32_t x = 0; x < w; x++)
            {
                const uint32_t row = 1 - y;
                const Rgba e = row == 0 && x == 0 ? Rgba{0x11, 0x22, 0x33, 255}
                                                  : expected(3, row, x);
                EXPECT_TRUE(isPixel(raster[y * w + x], e))
                    << "stop " << stop << " raster y " << y << " x " << x;
            }
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A strip whose StripByteCounts entry is too small fails to decode.  The
 * decode error is reported either way; with stop_on_error 0 the read still
 * succeeds and the strip's pixels are black (the decoder zeroes the
 * buffer), while with stop_on_error 1 it returns 0 and does not write the
 * raster.
 *
 * The whole-image read is not used here: when it reads a later strip into
 * its existing buffer, an uncompressed strip is read as TIFFStripSize()
 * bytes from its offset whatever StripByteCounts says, so the short count
 * is not detected and the pixels come from whatever follows in the file.
 * UnreadableStripStopOnError covers the whole-image stop_on_error case.
 */
TEST(ReadRGBAStrip, ExtStopOnErrorWithShortStrip)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 6;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeStripped(mt, stripped(w, h, 3, 3),
                                          imageBytes(w, h, 3), nullptr, 1));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 3, raster.data(), 0), 1);
        const auto errors = errorsSince(cap, m);
        EXPECT_EQ(errors.size(), 1u);
        EXPECT_TRUE(anyContains(errors, "Not enough data"));
        for (size_t i = 0; i < raster.size(); i++)
        {
            EXPECT_TRUE(isPixel(raster[i], {0, 0, 0, 255})) << "entry " << i;
        }
    }
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 3, raster.data(), 1), 0);
        const auto errors = errorsSince(cap, m);
        EXPECT_EQ(errors.size(), 1u);
        EXPECT_TRUE(anyContains(errors, "Not enough data"));
        EXPECT_EQ(raster, std::vector<uint32_t>(w * 3, kPoison));
    }
    {
        /* TIFFReadRGBAStrip does not stop on error. */
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStrip(tif.get(), 3, raster.data()), 1);
        EXPECT_EQ(errorsSince(cap, m).size(), 1u);
    }
    {
        /* The good strip before it is unaffected. */
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 0, raster.data(), 1), 1);
        EXPECT_TRUE(errorsSince(cap, m).empty());
        for (uint32_t y = 0; y < 3; y++)
        {
            for (uint32_t x = 0; x < w; x++)
            {
                EXPECT_TRUE(isPixel(raster[y * w + x], expected(3, 2 - y, x)))
                    << "raster y " << y << " x " << x;
            }
        }
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Point the StripOffsets entry of the given strip past the end of a
 * classic little-endian file, by editing the first IFD in place.
 */
void patchStripOffsetPastEof(MemoryTiff &mt, uint32_t strip)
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
        if (get16(e) != TIFFTAG_STRIPOFFSETS)
        {
            continue;
        }
        const uint32_t type = get16(e + 2);
        const uint32_t count = get32(e + 4);
        ASSERT_LT(strip, count);
        ASSERT_TRUE(type == TIFF_SHORT || type == TIFF_LONG) << type;
        const size_t width = type == TIFF_SHORT ? 2 : 4;
        const size_t values =
            count * width <= 4 ? e + 8 : static_cast<size_t>(get32(e + 8));
        const size_t at = values + width * strip;
        const uint32_t past = static_cast<uint32_t>(d.size() + 4096);
        ASSERT_LT(past, type == TIFF_SHORT ? 0x10000u : 0xFFFFFFFFu);
        for (size_t b = 0; b < width; b++)
        {
            d.at(at + b) = static_cast<uint8_t>(past >> (8 * b));
        }
        return;
    }
    FAIL() << "no StripOffsets entry";
}

/*
 * A strip whose StripOffsets entry points past the end of the file cannot
 * be read.
 *
 * TIFFReadRGBAImage reads the good first strip and then fails on the
 * second: with stop_on_error 1 it returns 0; with stop_on_error 0 it
 * returns 1, and the rows of the unreadable strip are black: the failed
 * read zeroes the strip buffer (issue #990), rather than leaving the
 * previous strip's pixels in it.
 *
 * TIFFReadRGBAStripExt of the unreadable strip returns 0 whatever
 * stop_on_error is: the strip is its first read, and it fails before the
 * strip buffer exists, which ends the read either way.  The raster is not
 * written.
 */
TEST(ReadRGBAImage, UnreadableStripStopOnError)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 6;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 3));
    ASSERT_NO_FATAL_FAILURE(patchStripOffsetPastEof(mt, 1));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(cap.errors().empty());

    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 0), 1);
        EXPECT_EQ(errorsSince(cap, m).size(), 1u);
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t x = 0; x < w; x++)
            {
                EXPECT_TRUE(
                    isPixel(raster[(h - 1 - row) * w + x],
                            row < 3 ? expected(3, row, x) : Rgba{0, 0, 0, 255}))
                    << "image row " << row << " x " << x;
            }
        }
    }
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 0);
        EXPECT_EQ(errorsSince(cap, m).size(), 1u);
    }
    for (int stop : {0, 1})
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(w * 3, kPoison);
        EXPECT_EQ(TIFFReadRGBAStripExt(tif.get(), 3, raster.data(), stop), 0)
            << "stop " << stop;
        EXPECT_FALSE(errorsSince(cap, m).empty()) << "stop " << stop;
        EXPECT_EQ(raster, std::vector<uint32_t>(w * 3, kPoison))
            << "stop " << stop;
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFReadRGBATile and TIFFReadRGBATileExt
 * =================================================================== */

/*
 * A 40x36 RGB image with 32x32 tiles: the right tiles hold 8 image
 * columns and the bottom tiles 4 image rows.  Each tile is returned in a
 * 32x32 raster, bottom-up.  The documentation says the raster origin is
 * the lower-left corner of the tile; for edge tiles, the image part is
 * anchored at the top-left of the tile as the image shows it, which is
 * the LAST rows of the bottom-up raster: image row i of the tile is raster
 * row 31 - i.  The rest of the raster (the right columns and the first
 * raster rows) is zero, alpha included; the padding samples stored in the
 * file are not used.
 */
TEST(ReadRGBATile, EdgeTilesAreAnchoredAtTileTop)
{
    constexpr uint32_t tw = 32;
    constexpr uint32_t th = 32;
    const Layout l = {40, 36, 3, 8, PHOTOMETRIC_RGB, 0, tw, th};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeTiled(mt, l));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    for (uint32_t row0 : {0u, th})
    {
        for (uint32_t col0 : {0u, tw})
        {
            const uint32_t rows = std::min(th, l.length - row0);
            const uint32_t cols = std::min(tw, l.width - col0);
            std::vector<uint32_t> raster(tw * th, kPoison);
            EXPECT_EQ(TIFFReadRGBATile(tif.get(), col0, row0, raster.data()), 1)
                << "tile at " << col0 << "," << row0;
            for (uint32_t y = 0; y < th; y++)
            {
                for (uint32_t x = 0; x < tw; x++)
                {
                    const uint32_t i = th - 1 - y; /* row within the tile */
                    const uint32_t v = raster[y * tw + x];
                    if (i < rows && x < cols)
                    {
                        EXPECT_TRUE(isPixel(v, expected(3, row0 + i, col0 + x)))
                            << "tile at " << col0 << "," << row0 << " raster y "
                            << y << " x " << x;
                    }
                    else
                    {
                        EXPECT_EQ(v, 0u) << "tile at " << col0 << "," << row0
                                         << " raster y " << y << " x " << x;
                    }
                }
            }
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * TIFFReadRGBATileExt on a good tile matches TIFFReadRGBATile either way.
 * A tile whose TileByteCounts entry is too small (half a tile) is
 * rejected with an "Invalid tile byte count" error and an untouched
 * raster, whatever stop_on_error says and whether or not a good tile was
 * read first on the same handle: since upstream commit cd1c146c7 the
 * uncompressed-mode check compares the tile's actual byte count with the
 * tile size, so the result no longer depends on the read buffer's size.
 */
TEST(ReadRGBATile, ExtStopOnErrorWithShortTile)
{
    constexpr uint32_t tw = 32;
    constexpr uint32_t th = 32;
    const Layout l = {64, 32, 3, 8, PHOTOMETRIC_RGB, 0, tw, th};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeTiled(mt, l, 1));

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (int stop : {0, 1})
        {
            const Mark m = mark(cap);
            std::vector<uint32_t> raster(tw * th, kPoison);
            EXPECT_EQ(
                TIFFReadRGBATileExt(tif.get(), tw, 0, raster.data(), stop), 0)
                << "stop " << stop;
            const auto errors = errorsSince(cap, m);
            EXPECT_EQ(errors.size(), 1u) << "stop " << stop;
            EXPECT_TRUE(anyContains(errors, "Invalid tile byte count"))
                << "stop " << stop;
            EXPECT_EQ(raster, std::vector<uint32_t>(tw * th, kPoison))
                << "stop " << stop;
        }
        EXPECT_TRUE(cap.warnings().empty());
    }

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> plain(tw * th, kPoison);
    ASSERT_EQ(TIFFReadRGBATile(tif.get(), 0, 0, plain.data()), 1);
    for (int stop : {0, 1})
    {
        std::vector<uint32_t> ext(tw * th, kPoison);
        EXPECT_EQ(TIFFReadRGBATileExt(tif.get(), 0, 0, ext.data(), stop), 1)
            << "stop " << stop;
        EXPECT_EQ(ext, plain) << "stop " << stop;
    }
    EXPECT_TRUE(cap.errors().empty());

    /* The short tile fails identically after the good-tile read. */
    for (int stop : {0, 1})
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(tw * th, kPoison);
        EXPECT_EQ(TIFFReadRGBATileExt(tif.get(), tw, 0, raster.data(), stop), 0)
            << "stop " << stop;
        const auto errors = errorsSince(cap, m);
        EXPECT_EQ(errors.size(), 1u) << "stop " << stop;
        EXPECT_TRUE(anyContains(errors, "Invalid tile byte count"))
            << "stop " << stop;
        EXPECT_EQ(raster, std::vector<uint32_t>(tw * th, kPoison))
            << "stop " << stop;
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An uncompressed tiled image whose tile size is not a multiple of 1024
 * bytes (a 16x16 RGB tile: 768 bytes) reads correctly through the RGBA
 * interface.  On an unmapped handle such as MemoryTiff this used to fail
 * with "Invalid tile byte count for tile 0. Expected 768, got 1024",
 * because the check compared the rounded-up read-buffer size with the
 * tile size; fixed upstream by commit cd1c146c7, which compares the
 * tile's actual byte count instead.
 */
TEST(ReadRGBATile, UncompressedOddSizeTileReads)
{
    constexpr uint32_t tw = 16;
    constexpr uint32_t th = 16;
    const Layout l = {16, 16, 3, 8, PHOTOMETRIC_RGB, 0, tw, th};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeTiled(mt, l));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (int stop : {0, 1})
    {
        std::vector<uint32_t> raster(tw * th, kPoison);
        EXPECT_EQ(TIFFReadRGBATileExt(tif.get(), 0, 0, raster.data(), stop), 1)
            << "stop " << stop;
        for (uint32_t y = 0; y < th; y++)
        {
            for (uint32_t x = 0; x < tw; x++)
            {
                EXPECT_TRUE(
                    isPixel(raster[y * tw + x], expected(3, th - 1 - y, x)))
                    << "stop " << stop << " raster y " << y << " x " << x;
            }
        }
    }
    std::vector<uint32_t> whole(tw * th, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), tw, th, whole.data(), 0), 1);
    std::vector<uint8_t> buf(tw * th * 3);
    EXPECT_EQ(TIFFReadEncodedTile(tif.get(), 0, buf.data(),
                                  static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
    EXPECT_EQ(buf, imageBytes(tw, th, 3));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Sample depths and palettes
 * =================================================================== */

/*
 * 16-bit RGB samples are scaled to 8 bits by rounding v / 257, so that
 * 0x0080 maps to 0, 0x0081 to 1, 0xFF7E to 254 and 0xFF7F to 255.
 */
TEST(ReadRGBAImage, Rgb16IsScaledTo8Bits)
{
    const std::vector<uint16_t> px = {
        0x0000, 0x0080, 0x0081, /* row 0, col 0 */
        0x0101, 0x1234, 0x7F7F, /* row 0, col 1 */
        0x8000, 0xABCD, 0xFF7E, /* row 1, col 0 */
        0xFF7F, 0xFFFE, 0xFFFF, /* row 1, col 1 */
    };
    const Rgba out[2][2] = {{{0, 0, 1, 255}, {1, 18, 127, 255}},
                            {{128, 171, 254, 255}, {255, 255, 255, 255}}};
    std::vector<uint8_t> bytes(px.size() * 2);
    std::memcpy(bytes.data(), px.data(), bytes.size());
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        writeStripped(mt, {2, 2, 3, 16, PHOTOMETRIC_RGB, 2, 0, 0}, bytes));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(4, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 0), 1);
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            EXPECT_TRUE(isPixel(raster[(1 - row) * 2 + col], out[row][col]))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A palette image maps each index through the ColorMap; 16-bit ColorMap
 * entries are scaled to 8 bits by taking the high byte (v >> 8).
 */
TEST(ReadRGBAImage, PaletteWith16BitColormap)
{
    std::vector<uint16_t> cmap(3 * 256);
    for (uint32_t i = 0; i < 256; i++)
    {
        cmap[i] = static_cast<uint16_t>(((i * 17u) & 0xFFu) << 8 | 0xFFu);
        cmap[256 + i] = static_cast<uint16_t>(((255u - i) & 0xFFu) << 8);
        cmap[512 + i] = static_cast<uint16_t>(0x1200u + i);
    }
    std::vector<uint8_t> indices(16);
    for (uint32_t i = 0; i < 16; i++)
    {
        indices[i] = static_cast<uint8_t>(i * 15u + 3u);
    }
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writePalette(mt, indices, 4, 4, cmap));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(16, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 4, 4, raster.data(), 0), 1);
    for (uint32_t row = 0; row < 4; row++)
    {
        for (uint32_t col = 0; col < 4; col++)
        {
            const uint32_t idx = indices[row * 4 + col];
            const Rgba e = {static_cast<uint8_t>(idx * 17u),
                            static_cast<uint8_t>(255u - idx), 0x12, 255};
            EXPECT_TRUE(isPixel(raster[(3 - row) * 4 + col], e))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A ColorMap whose entries are all below 256 is taken to be an old-style
 * 8-bit colormap: the entries are used unscaled, with a warning.
 */
TEST(ReadRGBAImage, PaletteWith8BitColormapWarns)
{
    std::vector<uint8_t> indices(4);
    for (uint32_t i = 0; i < 4; i++)
    {
        indices[i] = static_cast<uint8_t>(i * 70u + 9u);
    }
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writePalette(mt, indices, 2, 2, smallColormap()));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    std::vector<uint32_t> raster(4, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 0), 1);
    const auto warnings = warningsSince(cap, m);
    EXPECT_EQ(warnings.size(), 1u);
    EXPECT_TRUE(anyContains(warnings, "Assuming 8-bit colormap"));
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            const uint8_t idx = indices[row * 2 + col];
            EXPECT_TRUE(
                isPixel(raster[(1 - row) * 2 + col],
                        {idx, static_cast<uint8_t>(255 - idx), 0x12, 255}))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
}

} // namespace

/* ===================================================================== */
/* ported from test/test_RGBAImage.c (strip/tile loop)                   */
/*                                                                       */
/* TIFFReadRGBAStrip() and TIFFReadRGBATile() of a 28x24 RGB image, for  */
/* both planar configurations and every file Orientation value, reading  */
/* the first and the last strip or tile: the image's corner pixels land  */
/* at the raster positions the orientation rules determine, for partial  */
/* final striles included.                                               */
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

TEST(ReadRGBAStrip, CornerPixelsForEveryOrientationAndPlanarConfig)
{
    constexpr uint32_t kW = 28, kL = 24, kRps = 16;
    for (const uint16_t planar :
         {(uint16_t)PLANARCONFIG_CONTIG, (uint16_t)PLANARCONFIG_SEPARATE})
    {
        for (uint16_t orientation = 1; orientation <= 8; orientation++)
        {
            for (const bool lastStrip : {false, true})
            {
                MemoryTiff mem;
                ASSERT_NO_FATAL_FAILURE(writeRgbaTestFile(
                    mem, kW, kL, kRps, false, orientation, planar));
                ErrorCapture cap;
                TIFF *tif = mem.open("r", cap.options());
                ASSERT_NE(tif, nullptr);
                const uint32_t rowStart = lastStrip ? (kL / kRps) * kRps : 0;
                std::vector<uint32_t> raster(size_t{kW} * kRps,
                                             kRgbaBackground);
                ASSERT_EQ(TIFFReadRGBAStrip(tif, rowStart, raster.data()), 1)
                    << "orientation " << orientation << " planar " << planar
                    << (lastStrip ? " last" : " first");
                /* TIFFReadRGBAStrip() always requests BOTLEFT and anchors
                 * the strip at the start of the raster. */
                const RgbaGeom geom = {kW, kL, 0, (int)rowStart,
                                       ORIENTATION_BOTLEFT};
                EXPECT_TRUE(checkRgbaCornerPixels(geom, raster.data(), kW, kRps,
                                                  orientation, true))
                    << "orientation " << orientation << " planar " << planar
                    << (lastStrip ? " last strip" : " first strip");
                TIFFClose(tif);
            }
        }
    }
}

TEST(ReadRGBATile, CornerPixelsForEveryOrientationAndPlanarConfig)
{
    constexpr uint32_t kW = 28, kL = 24, kTile = 16;
    for (const uint16_t planar :
         {(uint16_t)PLANARCONFIG_CONTIG, (uint16_t)PLANARCONFIG_SEPARATE})
    {
        for (uint16_t orientation = 1; orientation <= 8; orientation++)
        {
            for (const bool lastTile : {false, true})
            {
                MemoryTiff mem;
                ASSERT_NO_FATAL_FAILURE(writeRgbaTestFile(
                    mem, kW, kL, kTile, true, orientation, planar));
                ErrorCapture cap;
                TIFF *tif = mem.open("r", cap.options());
                ASSERT_NE(tif, nullptr);
                const uint32_t x = lastTile ? (kW / kTile) * kTile : 0;
                const uint32_t y = lastTile ? (kL / kTile) * kTile : 0;
                std::vector<uint32_t> raster(size_t{kTile} * kTile,
                                             kRgbaBackground);
                ASSERT_EQ(TIFFReadRGBATile(tif, x, y, raster.data()), 1)
                    << "orientation " << orientation << " planar " << planar
                    << (lastTile ? " last" : " first");
                /* TIFFReadRGBATile() requests BOTLEFT: a partial edge
                 * tile sits in the lower-left part of the raster. */
                const RgbaGeom geom = {kW, kL, (int)x, (int)y,
                                       ORIENTATION_BOTLEFT};
                EXPECT_TRUE(checkRgbaCornerPixels(geom, raster.data(), kTile,
                                                  kTile, orientation, false))
                    << "orientation " << orientation << " planar " << planar
                    << (lastTile ? " last tile" : " first tile");
                TIFFClose(tif);
            }
        }
    }
}
