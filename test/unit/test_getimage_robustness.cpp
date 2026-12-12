/*
 * Black-box robustness tests for the RGBA image interface (tif_getimage.c):
 * the TIFFRGBAImageOK rejection ladder, degenerate and malformed metadata,
 * raster-size overflow, the per-handle allocation limits, completion
 * behaviour with stop_on_error on corrupt compressed data, and I/O fault
 * injection.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * test_rgba.cpp owns the nominal behaviour of the interface (layouts,
 * orientations, palettes, the short-strip/short-tile stop_on_error cases
 * and the uncompressed tile size quirk); this suite is the systematic
 * completion on hostile input and does not repeat those cases.
 *
 * Well-formed files are produced with the library's writer; structurally
 * degenerate files are hand-assembled with RawTiff.  All I/O goes through
 * the in-memory MemoryTiff fixture, and every handle is opened with an
 * ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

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

/* The rejection message in the emsg buffer contains the phrase. */
::testing::AssertionResult emsgContains(const char *emsg, const char *phrase)
{
    if (std::string(emsg).find(phrase) != std::string::npos)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "emsg \"" << emsg << "\" does not contain \"" << phrase << "\"";
}

/* ===================================================================
 * Pixels (the same scheme as test_rgba.cpp)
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
 * Writing test images with the library's writer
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
    uint16_t compression;
};

Layout stripped(uint32_t width, uint32_t length, uint16_t spp,
                uint32_t rowsPerStrip, uint16_t compression = COMPRESSION_NONE)
{
    return {width,
            length,
            spp,
            8,
            static_cast<uint16_t>(spp >= 3 ? PHOTOMETRIC_RGB
                                           : PHOTOMETRIC_MINISBLACK),
            rowsPerStrip,
            0,
            0,
            compression};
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, l.compression), 1);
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
 * Write a stripped image from its contiguous scanlines, optionally with an
 * ExtraSamples tag.
 */
void writeStripped(MemoryTiff &mt, const Layout &l,
                   const std::vector<uint8_t> &bytes,
                   const std::vector<uint16_t> *extrasamples = nullptr)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), l));
    if (extrasamples != nullptr)
    {
        std::vector<uint16_t> e = *extrasamples;
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_EXTRASAMPLES,
                               static_cast<uint16_t>(e.size()), e.data()),
                  1);
    }
    const size_t scanline = size_t{l.width} * l.spp; /* 8-bit samples */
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
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(), size), size);
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The padding sample value written outside the image in edge tiles. */
constexpr uint8_t kTilePadding = 0xC5;

/* Write a tiled 8-bit image filled with sample(). */
void writeTiled(MemoryTiff &mt, const Layout &l)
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
            ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), t, buf.data(), size),
                      size);
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Write an 8-bit stripped image filled with sample(). */
void writeSimple(MemoryTiff &mt, uint32_t width, uint32_t length, uint16_t spp,
                 uint32_t rowsPerStrip, uint16_t compression = COMPRESSION_NONE)
{
    ASSERT_NO_FATAL_FAILURE(writeStripped(
        mt, stripped(width, length, spp, rowsPerStrip, compression),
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

/*
 * Overwrite the compressed payload of a strip or tile with the PackBits
 * no-op code (0x80), so that decoding it consumes the whole input without
 * producing any output and fails with "Not enough data for scanline".
 */
void corruptPackBitsStrile(MemoryTiff &mt, uint32_t strile)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint64_t off = TIFFGetStrileOffset(tif.get(), strile);
    const uint64_t cnt = TIFFGetStrileByteCount(tif.get(), strile);
    tif.reset();
    ASSERT_TRUE(cap.errors().empty());
    ASSERT_GT(cnt, 0u);
    ASSERT_LE(off + cnt, mt.data().size());
    std::fill(mt.data().begin() + static_cast<std::ptrdiff_t>(off),
              mt.data().begin() + static_cast<std::ptrdiff_t>(off + cnt),
              uint8_t{0x80});
}

/* ===================================================================
 * Hand-assembled files
 * =================================================================== */

/* A SHORT entry with an arbitrary number of little-endian values. */
RawTiff::Entry shortsEntry(uint16_t tag, const std::vector<uint16_t> &v)
{
    std::vector<uint8_t> bytes;
    for (uint16_t x : v)
    {
        bytes.push_back(static_cast<uint8_t>(x & 0xFFu));
        bytes.push_back(static_cast<uint8_t>(x >> 8));
    }
    return RawTiff::entryRaw(tag, TIFF_SHORT, v.size(), std::move(bytes));
}

/*
 * A classic little-endian single-strip file.  The strip payload is written
 * as given (default: zero bytes matching the nominal strip size), and
 * StripByteCounts states its true size, which the tests deliberately do
 * not reconcile with the image dimensions.
 */
struct RawSpec
{
    uint32_t width = 2;
    uint32_t length = 2;
    uint16_t spp = 1;
    uint16_t bps = 8;
    std::optional<uint16_t> photometric = PHOTOMETRIC_MINISBLACK;
    /* The {} initializers prevent -Wmissing-field-initializers warnings
     * when a RawSpec is designated-initialized without these members. */
    /* NOLINTBEGIN(readability-redundant-member-init) */
    std::optional<uint32_t> rowsPerStrip{}; /* default: length */
    std::vector<uint8_t> payload{};         /* default: zeros, nominal size */
    /* NOLINTEND(readability-redundant-member-init) */
};

std::vector<uint8_t> rawFileBytes(const RawSpec &s,
                                  std::vector<RawTiff::Entry> extra = {})
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    std::vector<uint8_t> payload = s.payload;
    if (payload.empty())
    {
        /* ceil(width * spp * bps / 8) * length zero bytes */
        const uint16_t spp = std::max<uint16_t>(s.spp, 1);
        const size_t scanline = (size_t{s.width} * spp * s.bps + 7) / 8;
        payload.assign(std::max<size_t>(scanline * s.length, 1), 0);
    }
    const uint64_t strip = raw.addData(payload.data(), payload.size());
    std::vector<RawTiff::Entry> e;
    e.push_back(raw.entryLong(TIFFTAG_IMAGEWIDTH, {s.width}));
    e.push_back(raw.entryLong(TIFFTAG_IMAGELENGTH, {s.length}));
    e.push_back(shortsEntry(
        TIFFTAG_BITSPERSAMPLE,
        std::vector<uint16_t>(std::max<uint16_t>(s.spp, 1), s.bps)));
    e.push_back(raw.entryShort(TIFFTAG_COMPRESSION,
                               {static_cast<uint16_t>(COMPRESSION_NONE)}));
    if (s.photometric)
    {
        e.push_back(raw.entryShort(TIFFTAG_PHOTOMETRIC, {*s.photometric}));
    }
    e.push_back(
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}));
    e.push_back(raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {s.spp}));
    e.push_back(raw.entryLong(TIFFTAG_ROWSPERSTRIP,
                              {s.rowsPerStrip ? *s.rowsPerStrip : s.length}));
    e.push_back(raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                              {static_cast<uint32_t>(payload.size())}));
    e.push_back(raw.entryShort(TIFFTAG_PLANARCONFIG,
                               {static_cast<uint16_t>(PLANARCONFIG_CONTIG)}));
    for (auto &x : extra)
    {
        e.push_back(std::move(x));
    }
    raw.addIfd(std::move(e));
    return raw.bytes();
}

/* ===================================================================
 * TIFFRGBAImageOK rejection matrix
 * =================================================================== */

/*
 * Sample depths outside {1, 2, 4, 8, 16} are rejected with the depth in
 * the message, and TIFFReadRGBAImage reports the same text as an error
 * and does not write the raster.  (32-bit samples are pinned by
 * test_rgba.cpp.)
 */
TEST(GetImageOK, RejectsUnsupportedBitDepths)
{
    for (uint16_t bps : {uint16_t{12}, uint16_t{24}, uint16_t{64}})
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes({.bps = bps});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "bps " << bps;
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0) << "bps " << bps;
        const std::string phrase = std::to_string(bps) + "-bit samples";
        EXPECT_TRUE(emsgContains(emsg, phrase.c_str()));
        EXPECT_TRUE(cap.errors().empty()) << "bps " << bps;

        const Mark m = mark(cap);
        std::vector<uint32_t> raster(4, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 0), 0)
            << "bps " << bps;
        const auto errors = errorsSince(cap, m);
        ASSERT_EQ(errors.size(), 1u) << "bps " << bps;
        EXPECT_TRUE(isDiag(errors[0], "TIFFReadRGBAImageOriented",
                           {"memory.tif", phrase}));
        EXPECT_EQ(raster, std::vector<uint32_t>(4, kPoison)) << "bps " << bps;
    }
}

/*
 * Photometrics without a conversion routine are rejected with the value in
 * the message: PHOTOMETRIC_MASK and an unassigned value.
 */
TEST(GetImageOK, RejectsUnsupportedPhotometricValues)
{
    for (uint16_t ph : {static_cast<uint16_t>(PHOTOMETRIC_MASK), uint16_t{42}})
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes({.photometric = ph});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "photometric " << ph;
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0) << "photometric " << ph;
        const std::string phrase =
            "PhotometricInterpretation=" + std::to_string(ph);
        EXPECT_TRUE(emsgContains(emsg, phrase.c_str()));
        EXPECT_TRUE(cap.errors().empty()) << "photometric " << ph;
    }
}

/*
 * Separated images are handled only as CMYK: a different InkSet is
 * rejected by name, and fewer than four samples is rejected by count.
 */
TEST(GetImageOK, RejectsSeparatedWithoutCmykConversion)
{
    {
        MemoryTiff mt;
        RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
        mt.data() = rawFileBytes(
            {.spp = 4, .photometric = PHOTOMETRIC_SEPARATED},
            {raw.entryShort(TIFFTAG_INKSET,
                            {static_cast<uint16_t>(INKSET_MULTIINK)})});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
        EXPECT_TRUE(emsgContains(emsg, "separated image with InkSet=2"));
        EXPECT_TRUE(cap.errors().empty());
    }
    {
        /*
         * Three samples: the directory read warns and reclassifies nothing
         * (CMYK allows four channels), and TIFFRGBAImageOK rejects the
         * sample count.
         */
        MemoryTiff mt;
        mt.data() =
            rawFileBytes({.spp = 3, .photometric = PHOTOMETRIC_SEPARATED});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
        EXPECT_TRUE(emsgContains(emsg, "separated image with Samples/pixel=3"));
        EXPECT_TRUE(cap.errors().empty());
    }
}

/* An RGB image with fewer than three colour channels is rejected. */
TEST(GetImageOK, RejectsRgbWithTooFewColorChannels)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.spp = 2, .photometric = PHOTOMETRIC_RGB});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
    EXPECT_TRUE(emsgContains(emsg, "RGB image with Color channels=2"));
    EXPECT_TRUE(cap.errors().empty());
}

/*
 * SampleFormat: IEEE floating point is rejected; signed integer samples
 * pass the check (and are then interpreted as unsigned by the put
 * routines, which is pinned here only as far as TIFFRGBAImageOK goes).
 */
TEST(GetImageOK, RejectsFloatSamplesButAcceptsSignedInt)
{
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes(
            {.bps = 16},
            {shortsEntry(TIFFTAG_SAMPLEFORMAT, {SAMPLEFORMAT_IEEEFP})});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
        EXPECT_TRUE(emsgContains(emsg, "IEEE floating-point samples"));
        EXPECT_TRUE(cap.errors().empty());
    }
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes(
            {.bps = 16},
            {shortsEntry(TIFFTAG_SAMPLEFORMAT, {SAMPLEFORMAT_INT})});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        EXPECT_STREQ(emsg, "");
        EXPECT_TRUE(cap.errors().empty());
    }
}

/*
 * Contiguous multi-sample data with sub-byte samples has no put routine
 * and is rejected with the full parameter set in the message.
 */
TEST(GetImageOK, RejectsSubByteMultiSampleContiguousData)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.spp = 2, .bps = 4});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
    EXPECT_TRUE(emsgContains(emsg, "can not handle contiguous data"));
    EXPECT_TRUE(emsgContains(emsg, "Bits/Sample=4"));
    EXPECT_TRUE(cap.errors().empty());
}

/*
 * A file without a PhotometricInterpretation tag never reaches the
 * "Missing needed PhotometricInterpretation tag" rejection: the directory
 * read leaves td_photometric at 0 (MinIsWhite) and, for more than one
 * sample, reclassifies the surplus samples as extra samples with a
 * warning, so TIFFRGBAImageOK always sees one colour channel and accepts
 * the image as greyscale.  Pinned as current behaviour.
 */
TEST(GetImageOK, MissingPhotometricIsDefaultedAtDirectoryRead)
{
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes({.photometric = std::nullopt});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(cap.warnings().empty());
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        EXPECT_STREQ(emsg, "");
    }
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes({.spp = 2, .photometric = std::nullopt});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(cap.warnings().size(), 1u);
        EXPECT_TRUE(
            isDiag(cap.warnings()[0], "TIFFReadDirectory", {"ExtraSamples"}));
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        EXPECT_STREQ(emsg, "");
    }
}

/*
 * A subsampling factor outside {1, 2, 4} (e.g. 3x3) never reaches the
 * RGBA interface: the directory read cannot compute a scanline size and
 * the open fails.
 */
TEST(GetImageOK, YCbCrSubsamplingFactorThreeFailsToOpen)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes(
        {.width = 8, .length = 8, .spp = 3, .photometric = PHOTOMETRIC_YCBCR},
        {shortsEntry(TIFFTAG_YCBCRSUBSAMPLING, {3, 3})});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    EXPECT_EQ(tif, nullptr);
    EXPECT_TRUE(anyContains(cap.errors(), "Invalid YCbCr subsampling"));
}

/*
 * An openable subsampling without a put routine (2x4, 1x4: valid factors,
 * but vertical exceeds horizontal).  Regression test for #1029:
 * TIFFRGBAImageOK used to pass these, since it did not examine YCbCr
 * subsampling, while TIFFRGBAImageBegin failed.  Both now reject them with
 * the same message, and TIFFReadRGBAImage reports it as an error without
 * writing the raster.
 */
TEST(GetImageOK, YCbCrUnsupportedSubsamplingFailsOkAndBegin)
{
    struct Case
    {
        uint16_t hor;
        uint16_t ver;
    };
    for (const Case &c : {Case{2, 4}, Case{1, 4}})
    {
        MemoryTiff mt;
        mt.data() = rawFileBytes(
            {.width = 8,
             .length = 8,
             .spp = 3,
             .photometric = PHOTOMETRIC_YCBCR},
            {shortsEntry(TIFFTAG_YCBCRSUBSAMPLING, {c.hor, c.ver})});
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << c.hor << "x" << c.ver;

        const std::string msg =
            "Sorry, can not handle YCbCr image with subsampling (" +
            std::to_string(c.hor) + "," + std::to_string(c.ver) +
            ") and Planarconfiguration=1";
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0) << c.hor << "x" << c.ver;
        EXPECT_EQ(std::string(emsg), msg);

        char bmsg[kEmsgSize] = "";
        TIFFRGBAImage img;
        EXPECT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, bmsg), 0)
            << c.hor << "x" << c.ver;
        EXPECT_EQ(std::string(bmsg), msg);
        EXPECT_TRUE(cap.errors().empty()) << c.hor << "x" << c.ver;

        const Mark m = mark(cap);
        std::vector<uint32_t> raster(64, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 8, 8, raster.data(), 0), 0)
            << c.hor << "x" << c.ver;
        const auto errors = errorsSince(cap, m);
        ASSERT_EQ(errors.size(), 1u) << c.hor << "x" << c.ver;
        EXPECT_TRUE(isDiag(errors[0], "TIFFReadRGBAImageOriented",
                           {"memory.tif", msg}));
        EXPECT_EQ(raster, std::vector<uint32_t>(64, kPoison))
            << c.hor << "x" << c.ver;
    }
}

/*
 * A supported subsampling that is larger than the image (2x2 on a 1x1
 * image).  Regression test for #1029: TIFFRGBAImageOK used to pass it
 * while TIFFRGBAImageBegin failed.  Both now reject it with the specific
 * reason in emsg, and neither reports through the error handler.
 */
TEST(GetImageOK, YCbCrSubsamplingLargerThanImageFailsOkAndBegin)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes(
        {.width = 1, .length = 1, .spp = 3, .photometric = PHOTOMETRIC_YCBCR},
        {shortsEntry(TIFFTAG_YCBCRSUBSAMPLING, {2, 2})});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    const char *const kMsg =
        "YCbCr subsampling (2,2) incompatible with image size 1x1";
    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
    EXPECT_STREQ(emsg, kMsg);

    char bmsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    EXPECT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 0, bmsg), 0);
    EXPECT_STREQ(bmsg, kMsg);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Degenerate metadata
 * =================================================================== */

/* A 1x1 image reads through every entry point. */
TEST(GetImageDegenerate, OneByOnePixelImage)
{
    for (uint16_t spp : {uint16_t{1}, uint16_t{3}})
    {
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 1, 1, spp, 1));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "spp " << spp;

        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << "spp " << spp;

        std::vector<uint32_t> raster(1, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 1, 1, raster.data(), 1), 1)
            << "spp " << spp;
        EXPECT_TRUE(isPixel(raster[0], expected(spp, 0, 0))) << "spp " << spp;

        raster[0] = kPoison;
        EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), 1, 1, raster.data(),
                                            ORIENTATION_TOPLEFT, 1),
                  1)
            << "spp " << spp;
        EXPECT_TRUE(isPixel(raster[0], expected(spp, 0, 0))) << "spp " << spp;
        EXPECT_TRUE(cap.errors().empty()) << "spp " << spp;
        EXPECT_TRUE(cap.warnings().empty()) << "spp " << spp;
    }
}

/* A one-column and a one-row image read completely and correctly. */
TEST(GetImageDegenerate, ExtremeAspectRatios)
{
    {
        /* 1 wide, 2048 tall, in 100-row strips (a short final strip). */
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 1, 2048, 3, 100));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(2048, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 1, 2048, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 1, 2048, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    {
        /* 2048 wide, 1 tall. */
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(writeSimple(mt, 2048, 1, 3, 1));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(2048, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2048, 1, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, 2048, 1, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * Extra samples: a greyscale image with five samples per pixel (four
 * unspecified extras) reads the first sample as grey with alpha 255 (the
 * unspecified extras are not used as alpha for greyscale data), and a
 * two-sample greyscale image with an associated-alpha extra sample reads
 * grey plus the second sample as alpha.
 */
TEST(GetImageDegenerate, ExtraSamplesVariants)
{
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 3;
    {
        const Layout l = {
            w, h, 5, 8, PHOTOMETRIC_MINISBLACK, h, 0, 0, COMPRESSION_NONE};
        const std::vector<uint16_t> extras(4, EXTRASAMPLE_UNSPECIFIED);
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(
            writeStripped(mt, l, imageBytes(w, h, 5), &extras));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                const uint8_t g = sample(row, col, 0);
                EXPECT_TRUE(
                    isPixel(raster[(h - 1 - row) * w + col], {g, g, g, 255}))
                    << "row " << row << " col " << col;
            }
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    {
        const Layout l = {
            w, h, 2, 8, PHOTOMETRIC_MINISBLACK, h, 0, 0, COMPRESSION_NONE};
        const std::vector<uint16_t> extras = {EXTRASAMPLE_ASSOCALPHA};
        MemoryTiff mt;
        ASSERT_NO_FATAL_FAILURE(
            writeStripped(mt, l, imageBytes(w, h, 2), &extras));
        ErrorCapture cap;
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                const uint8_t g = sample(row, col, 0);
                const uint8_t a = sample(row, col, 1);
                EXPECT_TRUE(
                    isPixel(raster[(h - 1 - row) * w + col], {g, g, g, a}))
                    << "row " << row << " col " << col;
            }
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * An 8-bit palette image whose ColorMap entry is missing entirely still
 * opens: the directory read rewrites the photometric to MinIsBlack, so
 * the RGBA path reads the palette indices as grey levels.  It warns that
 * it does so (issue #1030; it used to be silent).  (This differs from the
 * short-colormap cases in test_rgba.cpp, which keep the palette
 * photometric.)  Only a sub-8-bit palette image without a ColorMap fails,
 * at open, with "missing required ... Colormap"; see the next test.
 */
TEST(GetImageDegenerate, PaletteMissingColormapEightBitBecomesGreyscale)
{
    const std::vector<uint8_t> indices = {10, 200, 30, 255};
    MemoryTiff mt;
    mt.data() = rawFileBytes({.width = 2,
                              .length = 2,
                              .photometric = PHOTOMETRIC_PALETTE,
                              .payload = indices});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFReadDirectory",
                       {"Palette", "Colormap", "missing", "MinIsBlack"}));

    uint16_t photometric = 0xFFFF;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PHOTOMETRIC, &photometric), 1);
    EXPECT_EQ(photometric, PHOTOMETRIC_MINISBLACK);

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1);
    EXPECT_STREQ(emsg, "");

    std::vector<uint32_t> raster(4, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            const uint8_t v = indices[row * 2 + col];
            EXPECT_TRUE(isPixel(raster[(1 - row) * 2 + col], {v, v, v, 255}))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_EQ(cap.warnings().size(), 1u);
}

/*
 * The same with three 8-bit samples per pixel: the image is treated as
 * RGB, again with a warning (issue #1030), and reads as RGB.  The fallback
 * used to run after the ExtraSamples check, while the photometric was
 * still Palette (one colour channel), so two of the three samples were
 * defined as ExtraSamples and TIFFRGBAImageOK() rejected the result
 * ("Color channels=1"; issue #1050).
 */
TEST(GetImageDegenerate, PaletteMissingColormapThreeSamplesBecomesRgb)
{
    const std::vector<uint8_t> pixels = {0,   20,  40,  60,  80,  100,
                                         120, 140, 160, 180, 200, 220};
    MemoryTiff mt;
    mt.data() = rawFileBytes({.width = 2,
                              .length = 2,
                              .spp = 3,
                              .photometric = PHOTOMETRIC_PALETTE,
                              .payload = pixels});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFReadDirectory",
                       {"Palette", "Colormap", "missing", "RGB"}));

    uint16_t photometric = 0xFFFF;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PHOTOMETRIC, &photometric), 1);
    EXPECT_EQ(photometric, PHOTOMETRIC_RGB);
    uint16_t nextra = 0xFFFF;
    uint16_t *extra = nullptr;
    ASSERT_EQ(
        TIFFGetFieldDefaulted(tif.get(), TIFFTAG_EXTRASAMPLES, &nextra, &extra),
        1);
    EXPECT_EQ(nextra, 0u);

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            const uint8_t *p =
                &pixels[(static_cast<size_t>(row) * 2 + col) * 3];
            EXPECT_TRUE(
                isPixel(raster[(1 - row) * 2 + col], {p[0], p[1], p[2], 255}))
                << "row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_EQ(cap.warnings().size(), 1u);
}

/*
 * With two 8-bit samples per pixel the image is treated as MinIsBlack,
 * which has one colour channel like Palette, so the second sample is still
 * defined as an ExtraSample.  Since issue #1050 the Colormap warning comes
 * first, because the fallback now runs before the ExtraSamples check.
 */
TEST(GetImageDegenerate, PaletteMissingColormapTwoSamplesBecomesGreyscale)
{
    const std::vector<uint8_t> pixels = {10, 1, 200, 2, 30, 3, 255, 4};
    MemoryTiff mt;
    mt.data() = rawFileBytes({.width = 2,
                              .length = 2,
                              .spp = 2,
                              .photometric = PHOTOMETRIC_PALETTE,
                              .payload = pixels});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 2u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFReadDirectory",
                       {"Palette", "Colormap", "missing", "MinIsBlack"}));
    EXPECT_TRUE(isDiag(cap.warnings()[1], "TIFFReadDirectory",
                       {"ExtraSamples", "SamplesPerPixel"}));

    uint16_t photometric = 0xFFFF;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PHOTOMETRIC, &photometric), 1);
    EXPECT_EQ(photometric, PHOTOMETRIC_MINISBLACK);
    uint16_t nextra = 0;
    uint16_t *extra = nullptr;
    ASSERT_EQ(
        TIFFGetFieldDefaulted(tif.get(), TIFFTAG_EXTRASAMPLES, &nextra, &extra),
        1);
    EXPECT_EQ(nextra, 1u);

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1) << emsg;
    std::vector<uint32_t> raster(4, kPoison);
    ASSERT_EQ(TIFFReadRGBAImage(tif.get(), 2, 2, raster.data(), 1), 1);
    for (uint32_t row = 0; row < 2; row++)
    {
        for (uint32_t col = 0; col < 2; col++)
        {
            const uint8_t v = pixels[(static_cast<size_t>(row) * 2 + col) * 2];
            EXPECT_TRUE(isPixel(raster[(1 - row) * 2 + col], {v, v, v, 255}))
                << "row " << row << " col " << col;
        }
    }
}

/*
 * A 4-bit palette image without a ColorMap cannot be reinterpreted as
 * greyscale and fails at open with the missing-required-tag error, so the
 * RGBA interface is never reached.
 */
TEST(GetImageDegenerate, PaletteMissingColormapSubByteFailsToOpen)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.width = 2,
                              .length = 2,
                              .bps = 4,
                              .photometric = PHOTOMETRIC_PALETTE});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    EXPECT_EQ(tif, nullptr);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(isDiag(cap.errors()[0], "MissingRequired", {"Colormap"}));
}

/*
 * A file whose SamplesPerPixel entry is 0 is rejected at open ("Bad value
 * 0"), so the RGBA interface is never reached.
 */
TEST(GetImageDegenerate, SamplesPerPixelZeroFailsToOpen)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.spp = 0});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    EXPECT_EQ(tif, nullptr);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(anyContains(cap.errors(), "Bad value 0"));
    EXPECT_TRUE(anyContains(cap.errors(), "SamplesPerPixel"));
}

/* A RowsPerStrip entry of 0 is likewise rejected at open. */
TEST(GetImageDegenerate, RowsPerStripZeroFailsToOpen)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.rowsPerStrip = 0});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    EXPECT_EQ(tif, nullptr);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(anyContains(cap.errors(), "Bad value 0"));
    EXPECT_TRUE(anyContains(cap.errors(), "RowsPerStrip"));
}

/*
 * YCbCrSubsampling tags on a non-YCbCr photometric are ignored by the
 * strip layout computations: an RGB image carrying a 2x2 subsampling tag
 * reads exactly as without it, with no diagnostic.
 */
TEST(GetImageDegenerate, YCbCrSubsamplingTagsOnRgbAreIgnored)
{
    constexpr uint32_t w = 6;
    constexpr uint32_t h = 6;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        const Layout l = {
            w, h, 3, 8, PHOTOMETRIC_RGB, 3, 0, 0, COMPRESSION_NONE};
        ASSERT_NO_FATAL_FAILURE(setTags(tif.get(), l));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, uint16_t{2},
                               uint16_t{2}),
                  1);
        const std::vector<uint8_t> bytes = imageBytes(w, h, 3);
        const size_t scanline = size_t{w} * 3;
        for (uint32_t s = 0; s < 2; s++)
        {
            ASSERT_EQ(
                TIFFWriteEncodedStrip(tif.get(), s,
                                      const_cast<uint8_t *>(bytes.data()) +
                                          static_cast<size_t>(s) * 3 * scanline,
                                      static_cast<tmsize_t>(3 * scanline)),
                static_cast<tmsize_t>(3 * scanline));
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t hor = 0, ver = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, &hor, &ver), 1);
    EXPECT_EQ(hor, 2);
    EXPECT_EQ(ver, 2);
    std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Raster-size overflow
 * =================================================================== */

/*
 * A metadata-only file claiming 70000x70000 pixels (the pixel count
 * overflows 32 bits; one claimed strip of ~14.7 GB).  The directory read
 * notices the implausible StripByteCounts, warns ("Bogus"), recalculates
 * it from the image length, and chops the claimed strip into
 * one-scanline strips.  TIFFRGBAImageOK and TIFFRGBAImageBegin then
 * accept the image -- neither checks the dimensions -- and the failure
 * happens at the first strip read, which fails cleanly ("Read error")
 * when the file cannot supply a 210000-byte scanline.  No
 * multi-gigabyte allocation is attempted (a single-allocation limit is
 * set as a backstop) and the raster is not written.
 */
TEST(GetImageOverflow, HugeDimensionsRejectedCleanlyBeforeAllocation)
{
    MemoryTiff mt;
    mt.data() = rawFileBytes({.width = 70000,
                              .length = 70000,
                              .spp = 3,
                              .photometric = PHOTOMETRIC_RGB,
                              .payload = std::vector<uint8_t>(16, 0)});
    ErrorCapture cap;
    TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 16 << 20);
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFReadDirectory",
                       {"Bogus", "StripByteCounts"}));

    char emsg[kEmsgSize] = "";
    EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 1); /* no dimension check */
    EXPECT_STREQ(emsg, "");

    char bmsg[kEmsgSize] = "";
    TIFFRGBAImage img;
    ASSERT_EQ(TIFFRGBAImageBegin(&img, tif.get(), 1, bmsg), 1);
    EXPECT_EQ(img.width, 70000u);
    EXPECT_EQ(img.height, 70000u);

    const Mark m = mark(cap);
    std::vector<uint32_t> raster(16, kPoison);
    EXPECT_EQ(TIFFRGBAImageGet(&img, raster.data(), 4, 4), 0);
    TIFFRGBAImageEnd(&img);
    EXPECT_FALSE(errorsSince(cap, m).empty());
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Read error"));
    EXPECT_EQ(raster, std::vector<uint32_t>(16, kPoison));

    const Mark m2 = mark(cap);
    EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 4, 4, raster.data(), 1), 0);
    EXPECT_FALSE(errorsSince(cap, m2).empty());
    EXPECT_EQ(raster, std::vector<uint32_t>(16, kPoison));
    EXPECT_EQ(cap.warnings().size(), 1u); /* only the open-time warning */
}

/* ===================================================================
 * Allocation limits
 * =================================================================== */

/*
 * TIFFOpenOptionsSetMaxSingleMemAlloc bounds the strip buffer of the
 * whole-image read: a limit below the strip size makes the read fail
 * cleanly with a diagnostic and an untouched raster, and a limit just
 * above it succeeds.  This is the practical out-of-memory path.  The
 * files are opened with "rc" (no strip chopping), since the default
 * chopping would split the strip below the limit.
 */
/*
 * A Compression value with no codec in the library cannot be decoded, so
 * the image is refused before any tile buffer is allocated.  The buffer
 * would be sized from TileWidth x TileLength alone: here 1 GiB for a
 * 16x16 image with three bytes of tile data, allocated and zeroed for
 * every tile before the decode failed (#1108, and #954 with Compression
 * 0).  The allocation limit turns any such attempt into an error.
 */
TEST(GetImageOK, RejectsSchemeWithoutCodecBeforeAllocating)
{
    for (uint16_t compression : {uint16_t{0}, uint16_t{34999}})
    {
        SCOPED_TRACE(compression);
        RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
        const uint8_t data[] = {1, 2, 3};
        const uint64_t offset = raw.addData(data, sizeof(data));
        raw.addIfd({
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {16}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {16}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            raw.entryShort(TIFFTAG_COMPRESSION, {compression}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            raw.entryLong(TIFFTAG_TILEWIDTH, {65536}),
            raw.entryLong(TIFFTAG_TILELENGTH, {16384}),
            raw.entryLong(TIFFTAG_TILEOFFSETS, {static_cast<uint32_t>(offset)}),
            raw.entryLong(TIFFTAG_TILEBYTECOUNTS, {sizeof(data)}),
        });
        MemoryTiff mt;
        mt.data() = raw.bytes();
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 1024 * 1024);
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);

        char emsg[kEmsgSize] = "";
        EXPECT_EQ(TIFFRGBAImageOK(tif.get(), emsg), 0);
        EXPECT_STREQ(emsg,
                     "Sorry, requested compression method has no tile decoder");

        const Mark m = mark(cap);
        std::vector<uint32_t> raster(16 * 16, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), 16, 16, raster.data(), 1), 0);
        const auto errors = errorsSince(cap, m);
        EXPECT_FALSE(anyContains(errors, "byte limit defined in open options"));
        EXPECT_TRUE(anyContains(errors, "has no tile decoder"));
    }
}

TEST(GetImageAllocLimits, MaxSingleMemAllocGovernsStripBuffer)
{
    constexpr uint32_t w = 64;
    constexpr uint32_t h = 64; /* one 12288-byte RGB strip */
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, h));
    {
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 8 * 1024);
        auto tif = adopt(mt.open("rc", cap.options()));
        ASSERT_NE(tif, nullptr);
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 0);
        const auto errors = errorsSince(cap, m);
        EXPECT_FALSE(errors.empty());
        EXPECT_TRUE(anyContains(errors, "byte limit defined in open options"));
        EXPECT_TRUE(anyContains(errors, "No space for data buffer"));
        EXPECT_EQ(raster,
                  std::vector<uint32_t>(static_cast<size_t>(w) * h, kPoison));
    }
    {
        /* 16 KiB is just enough for the 12 KiB strip buffer. */
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 16 * 1024);
        auto tif = adopt(mt.open("rc", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/*
 * TIFFOpenOptionsSetMaxCumulatedMemAlloc: a budget which admits the open
 * but not the 192 KiB strip buffer makes the read fail cleanly; a
 * generous budget succeeds.  Opened with "rc" as above.
 */
TEST(GetImageAllocLimits, MaxCumulatedMemAllocGovernsGetImagePath)
{
    constexpr uint32_t w = 256;
    constexpr uint32_t h = 256; /* one 196608-byte RGB strip */
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, h));
    {
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), 128 * 1024);
        auto tif = adopt(mt.open("rc", cap.options()));
        ASSERT_NE(tif, nullptr);
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 0);
        const auto errors = errorsSince(cap, m);
        EXPECT_FALSE(errors.empty());
        EXPECT_TRUE(anyContains(
            errors, "cumulated byte limit defined in open options"));
        EXPECT_TRUE(anyContains(errors, "No space for data buffer"));
        EXPECT_EQ(raster,
                  std::vector<uint32_t>(static_cast<size_t>(w) * h, kPoison));
    }
    {
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), 16 * 1024 * 1024);
        auto tif = adopt(mt.open("rc", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3));
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/* ===================================================================
 * stop_on_error with a mid-image decode failure
 * =================================================================== */

/*
 * A PackBits image whose middle strip decodes to nothing (its compressed
 * bytes are all no-op codes).  With stop_on_error 0 the whole-image read
 * still returns 1 with one decode error, and the rows of the bad strip
 * are black with alpha 255: the decoder zero-fills the output it could
 * not produce, and the zeroed strip buffer is converted like pixel data.
 * With stop_on_error 1 the read returns 0 after writing only the rows
 * before the bad strip; the rest of the raster is not written.
 */
TEST(GetImageStopOnError, CorruptPackBitsMiddleStrip)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits not configured";
    }
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 9;
    constexpr uint32_t rps = 3;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(
        writeSimple(mt, w, h, 3, rps, COMPRESSION_PACKBITS));
    ASSERT_NO_FATAL_FAILURE(corruptPackBitsStrile(mt, 1));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 0), 1);
        const auto errors = errorsSince(cap, m);
        ASSERT_EQ(errors.size(), 1u);
        EXPECT_TRUE(isDiag(errors[0], "PackBitsDecode", {"Not enough data"}));
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                /* Rows 3-5 (the bad strip) are black. */
                const Rgba e = (row >= 3 && row <= 5) ? Rgba{0, 0, 0, 255}
                                                      : expected(3, row, col);
                EXPECT_TRUE(isPixel(raster[(h - 1 - row) * w + col], e))
                    << "image row " << row << " col " << col;
            }
        }
    }
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 0);
        const auto errors = errorsSince(cap, m);
        ASSERT_EQ(errors.size(), 1u);
        EXPECT_TRUE(isDiag(errors[0], "PackBitsDecode", {"Not enough data"}));
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                const uint32_t v = raster[(h - 1 - row) * w + col];
                if (row < 3) /* the strip before the failure */
                {
                    EXPECT_TRUE(isPixel(v, expected(3, row, col)))
                        << "image row " << row << " col " << col;
                }
                else
                {
                    EXPECT_EQ(v, kPoison)
                        << "image row " << row << " col " << col;
                }
            }
        }
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * The same file through TIFFReadRGBAImageOriented with TOPLEFT and
 * stop_on_error 0: the substitution is identical, in top-down layout.
 */
TEST(GetImageStopOnError, CorruptPackBitsMiddleStripOriented)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits not configured";
    }
    constexpr uint32_t w = 4;
    constexpr uint32_t h = 9;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 3, COMPRESSION_PACKBITS));
    ASSERT_NO_FATAL_FAILURE(corruptPackBitsStrile(mt, 1));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
    EXPECT_EQ(TIFFReadRGBAImageOriented(tif.get(), w, h, raster.data(),
                                        ORIENTATION_TOPLEFT, 0),
              1);
    EXPECT_EQ(errorsSince(cap, m).size(), 1u);
    for (uint32_t row = 0; row < h; row++)
    {
        for (uint32_t col = 0; col < w; col++)
        {
            const Rgba e = (row >= 3 && row <= 5) ? Rgba{0, 0, 0, 255}
                                                  : expected(3, row, col);
            EXPECT_TRUE(isPixel(raster[row * w + col], e))
                << "image row " << row << " col " << col;
        }
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * A tiled PackBits image (64x64 in 32x32 tiles) whose second tile (the
 * top-right quadrant) decodes to nothing.  With stop_on_error 0 the read
 * returns 1 and the bad tile's quadrant is black with alpha 255 (the
 * decoder zero-fills the output it could not produce); with stop_on_error
 * 1 it returns 0 after writing only the first tile's quadrant.
 */
TEST(GetImageStopOnError, CorruptPackBitsTile)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits not configured";
    }
    constexpr uint32_t w = 64;
    constexpr uint32_t h = 64;
    constexpr uint32_t tw = 32;
    constexpr uint32_t th = 32;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeTiled(
        mt, {w, h, 3, 8, PHOTOMETRIC_RGB, 0, tw, th, COMPRESSION_PACKBITS}));
    ASSERT_NO_FATAL_FAILURE(corruptPackBitsStrile(mt, 1));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 0), 1);
        const auto errors = errorsSince(cap, m);
        ASSERT_EQ(errors.size(), 1u);
        EXPECT_TRUE(isDiag(errors[0], "PackBitsDecode", {"Not enough data"}));
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                /* The top-right quadrant (the bad tile) is black. */
                const Rgba e = (row < th && col >= tw) ? Rgba{0, 0, 0, 255}
                                                       : expected(3, row, col);
                EXPECT_TRUE(isPixel(raster[(h - 1 - row) * w + col], e))
                    << "image row " << row << " col " << col;
            }
        }
    }
    {
        const Mark m = mark(cap);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        EXPECT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 0);
        EXPECT_EQ(errorsSince(cap, m).size(), 1u);
        for (uint32_t row = 0; row < h; row++)
        {
            for (uint32_t col = 0; col < w; col++)
            {
                const uint32_t v = raster[(h - 1 - row) * w + col];
                if (row < th && col < tw) /* the tile before the failure */
                {
                    EXPECT_TRUE(isPixel(v, expected(3, row, col)))
                        << "image row " << row << " col " << col;
                }
                else
                {
                    EXPECT_EQ(v, kPoison)
                        << "image row " << row << " col " << col;
                }
            }
        }
    }
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * I/O fault injection
 * =================================================================== */

/*
 * Sweep an injected read failure, and then an injected seek failure, over
 * every I/O call of a whole-image read: each run either succeeds with a
 * completely correct raster or returns failure; it never crashes.  The
 * run with the fault injected after the last I/O call must succeed.
 */
TEST(GetImageFaults, ReadAndSeekFaultSweepOnWholeImageRead)
{
    constexpr uint32_t w = 8;
    constexpr uint32_t h = 8;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 2));
    ErrorCapture cap;

    /* Baseline: the I/O calls of one clean whole-image read. */
    uint64_t reads = 0;
    uint64_t seeks = 0;
    {
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        const uint64_t r0 = mt.readCalls();
        const uint64_t s0 = mt.seekCalls();
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        reads = mt.readCalls() - r0;
        seeks = mt.seekCalls() - s0;
    }
    ASSERT_GT(reads, 0u);
    ASSERT_GT(seeks, 0u);

    for (uint64_t k = 0; k <= reads; k++)
    {
        mt.resetFaults();
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "k " << k;
        mt.failReadsAfter(k);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        const int ok = TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1);
        mt.resetFaults();
        if (k == reads)
        {
            EXPECT_EQ(ok, 1) << "k " << k;
        }
        if (ok == 1)
        {
            ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3))
                << "k " << k;
        }
        else
        {
            EXPECT_EQ(ok, 0) << "k " << k;
        }
    }
    for (uint64_t k = 0; k <= seeks; k++)
    {
        mt.resetFaults();
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "k " << k;
        mt.failSeeksAfter(k);
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        const int ok = TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1);
        mt.resetFaults();
        if (k == seeks)
        {
            EXPECT_EQ(ok, 1) << "k " << k;
        }
        if (ok == 1)
        {
            ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3))
                << "k " << k;
        }
        else
        {
            EXPECT_EQ(ok, 0) << "k " << k;
        }
    }
    mt.resetFaults();
}

/*
 * The same read-fault sweep over the Begin/Get/End sequence: Begin works
 * from the cached directory, so the injected failure surfaces in Get,
 * which either completes correctly or returns 0; End always cleans up.
 */
TEST(GetImageFaults, ReadFaultSweepOnBeginGetEnd)
{
    constexpr uint32_t w = 8;
    constexpr uint32_t h = 8;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeSimple(mt, w, h, 3, 2));
    ErrorCapture cap;

    uint64_t reads = 0;
    {
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        const uint64_t r0 = mt.readCalls();
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
        ASSERT_EQ(TIFFReadRGBAImage(tif.get(), w, h, raster.data(), 1), 1);
        reads = mt.readCalls() - r0;
    }

    for (uint64_t k = 0; k <= reads; k++)
    {
        mt.resetFaults();
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr) << "k " << k;
        mt.failReadsAfter(k);
        char emsg[kEmsgSize] = "";
        TIFFRGBAImage img;
        const int begun = TIFFRGBAImageBegin(&img, tif.get(), 1, emsg);
        EXPECT_EQ(begun, 1) << "k " << k; /* Begin does no file I/O here */
        if (begun)
        {
            std::vector<uint32_t> raster(static_cast<size_t>(w) * h, kPoison);
            const int ok = TIFFRGBAImageGet(&img, raster.data(), w, h);
            if (k == reads)
            {
                EXPECT_EQ(ok, 1) << "k " << k;
            }
            if (ok == 1)
            {
                ASSERT_NO_FATAL_FAILURE(expectBottomUp(raster, w, h, 3))
                    << "k " << k;
            }
            else
            {
                EXPECT_EQ(ok, 0) << "k " << k;
            }
            TIFFRGBAImageEnd(&img);
        }
        mt.resetFaults();
    }
    mt.resetFaults();
}

} // namespace
