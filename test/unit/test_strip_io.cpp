/*
 * Black-box tests for strip I/O (tif_read.c, tif_write.c, tif_dirread.c,
 * tif_open.c): TIFFReadEncodedStrip, TIFFWriteEncodedStrip,
 * TIFFReadRawStrip, TIFFWriteRawStrip, TIFFReadBufferSetup,
 * TIFFWriteBufferSetup, TIFFSetupStrips, TIFFReadFromUserBuffer,
 * TIFFGetStrileOffset[WithErr], TIFFGetStrileByteCount[WithErr] and
 * TIFFCurrentStrip.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every pixel holds a value computed from its (row, column, sample)
 * position, so that a misplaced strip, row or plane is detected exactly.
 * The images are 8-bit, so no byte swapping is involved.  All images are
 * uncompressed except for the cases gated on the Deflate codec being
 * configured.  Only stripped files are used; strip calls on tiled files are
 * covered by the tile I/O tests.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <ostream>
#include <string>
#include <tuple>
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

/* The value TIFFCurrentStrip() reports when no strip is current. */
constexpr uint32_t kNoStrip = static_cast<uint32_t>(-1);

/* The size argument that asks TIFFRead{Encoded,Raw}Strip for everything. */
constexpr tmsize_t kWholeStrip = static_cast<tmsize_t>(-1);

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
    uint32_t rowsPerStrip;
};

/*
 * 6x10 pixels with 4 rows per strip: strips of 4, 4 and 2 rows, so the
 * final strip of each plane is short.
 */
const Config kGrey = {"Grey", 6, 10, 1, PLANARCONFIG_CONTIG, 4};
const Config kRgbContig = {"RgbContig", 6, 10, 3, PLANARCONFIG_CONTIG, 4};
const Config kRgbSeparate = {"RgbSeparate", 6, 10, 3, PLANARCONFIG_SEPARATE, 4};

void PrintTo(const Config &c, std::ostream *os) { *os << c.label; }

uint16_t planes(const Config &c)
{
    return c.planar == PLANARCONFIG_SEPARATE ? c.spp : uint16_t{1};
}

uint32_t stripsPerPlane(const Config &c)
{
    return (c.length + c.rowsPerStrip - 1) / c.rowsPerStrip;
}

uint32_t numStrips(const Config &c) { return stripsPerPlane(c) * planes(c); }

/* Bytes in one row of one strip (all samples, or one plane). */
size_t rowBytes(const Config &c)
{
    return c.planar == PLANARCONFIG_CONTIG ? size_t{c.width} * c.spp
                                           : size_t{c.width};
}

/* Rows held by the given (raw) strip number. */
uint32_t stripRows(const Config &c, uint32_t strip)
{
    const uint32_t first = (strip % stripsPerPlane(c)) * c.rowsPerStrip;
    return std::min(c.rowsPerStrip, c.length - first);
}

/* Size of a full-height strip, as TIFFStripSize() reports it. */
size_t fullStripBytes(const Config &c) { return rowBytes(c) * c.rowsPerStrip; }

/* The value of one sample: distinct per row, column and sample. */
uint8_t pixel(uint32_t row, uint32_t col, uint16_t sample)
{
    return static_cast<uint8_t>((row * 37u + col * 11u + sample * 79u + 5u) &
                                0xFFu);
}

/* The decoded contents of the given (raw) strip number. */
std::vector<uint8_t> expectedStrip(const Config &c, uint32_t strip)
{
    const uint32_t first = (strip % stripsPerPlane(c)) * c.rowsPerStrip;
    const uint16_t plane = static_cast<uint16_t>(strip / stripsPerPlane(c));
    std::vector<uint8_t> buf;
    buf.reserve(rowBytes(c) * stripRows(c, strip));
    for (uint32_t row = first; row < first + stripRows(c, strip); row++)
    {
        for (uint32_t col = 0; col < c.width; col++)
        {
            if (c.planar == PLANARCONFIG_CONTIG)
            {
                for (uint16_t s = 0; s < c.spp; s++)
                {
                    buf.push_back(pixel(row, col, s));
                }
            }
            else
            {
                buf.push_back(pixel(row, col, plane));
            }
        }
    }
    return buf;
}

/* Set the tags for a stripped 8-bit image. */
void setImage(TIFF *tif, const Config &c,
              uint16_t compression = COMPRESSION_NONE)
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, c.rowsPerStrip), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, compression), 1);
}

/* Write every strip, in order, with TIFFWriteEncodedStrip. */
void writeStrips(TIFF *tif, const Config &c)
{
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        auto buf = expectedStrip(c, s);
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, s, buf.data(),
                                        static_cast<tmsize_t>(buf.size())),
                  static_cast<tmsize_t>(buf.size()))
            << "strip " << s;
    }
}

/* Create a complete image in mt with TIFFWriteEncodedStrip. */
void writeImage(MemoryTiff &mt, const char *mode, const Config &c,
                uint16_t compression = COMPRESSION_NONE)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c, compression));
    ASSERT_NO_FATAL_FAILURE(writeStrips(tif.get(), c));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Read strip with TIFFReadEncodedStrip(size -1) and compare. */
void expectStrip(TIFF *tif, const Config &c, uint32_t strip)
{
    const auto expected = expectedStrip(c, strip);
    std::vector<uint8_t> buf(fullStripBytes(c), 0xEE);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, strip, buf.data(), kWholeStrip),
              static_cast<tmsize_t>(expected.size()))
        << "strip " << strip;
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()))
        << "strip " << strip;
    /* Nothing is written past the strip's own data. */
    EXPECT_TRUE(
        std::all_of(buf.begin() + static_cast<std::ptrdiff_t>(expected.size()),
                    buf.end(), [](uint8_t b) { return b == 0xEE; }))
        << "strip " << strip;
}

/* Read every strip and compare. */
void expectImage(MemoryTiff &mt, const Config &c)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFNumberOfStrips(tif.get()), numStrips(c));
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, s));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Read the raw bytes of a strip, which must succeed. */
std::vector<uint8_t> readRaw(TIFF *tif, uint32_t strip)
{
    const uint64_t count = TIFFGetStrileByteCount(tif, strip);
    std::vector<uint8_t> raw(static_cast<size_t>(count));
    const tmsize_t n = TIFFReadRawStrip(tif, strip, raw.data(), kWholeStrip);
    EXPECT_EQ(n, static_cast<tmsize_t>(count)) << "strip " << strip;
    if (n < 0)
    {
        raw.clear();
    }
    return raw;
}

/* ===================================================================
 * Encoded round trip
 * =================================================================== */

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

class EncodedRoundTrip
    : public ::testing::TestWithParam<std::tuple<Config, Variant>>
{
};

/*
 * TIFFWriteEncodedStrip returns the byte count it was given, and
 * TIFFReadEncodedStrip with size -1 returns each strip in full, including
 * the short final strip of each plane.
 */
TEST_P(EncodedRoundTrip, EveryStripReadsBack)
{
    const Config &c = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, v.mode, c));
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

INSTANTIATE_TEST_SUITE_P(
    StripIO, EncodedRoundTrip,
    ::testing::Combine(::testing::Values(kGrey, kRgbContig, kRgbSeparate),
                       ::testing::ValuesIn(kVariants)),
    [](const ::testing::TestParamInfo<EncodedRoundTrip::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/* ===================================================================
 * TIFFReadEncodedStrip size handling
 * =================================================================== */

/*
 * An explicit size smaller than the strip returns that many bytes, which
 * are the start of the strip; the rest of the buffer is untouched.
 */
TEST(StripIOReadEncoded, ShortSizeTruncates)
{
    const Config c = kRgbContig;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const auto expected = expectedStrip(c, 1);
    const tmsize_t want = 7;
    std::vector<uint8_t> buf(fullStripBytes(c), 0xEE);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 1, buf.data(), want), want);
    EXPECT_TRUE(
        std::equal(expected.begin(), expected.begin() + want, buf.begin()));
    EXPECT_TRUE(std::all_of(buf.begin() + want, buf.end(),
                            [](uint8_t b) { return b == 0xEE; }));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An explicit size larger than the strip returns just the strip's size:
 * for the short final strip, the bytes past its data are untouched.
 */
TEST(StripIOReadEncoded, OversizeReturnsStripSize)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t last = numStrips(c) - 1;
    const auto expected = expectedStrip(c, last);
    ASSERT_LT(expected.size(), fullStripBytes(c));
    EXPECT_EQ(TIFFStripSize(tif.get()),
              static_cast<tmsize_t>(fullStripBytes(c)));

    std::vector<uint8_t> buf(fullStripBytes(c) + 16, 0xEE);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), last, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(expected.size()));
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()));
    EXPECT_TRUE(
        std::all_of(buf.begin() + static_cast<std::ptrdiff_t>(expected.size()),
                    buf.end(), [](uint8_t b) { return b == 0xEE; }));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* A strip number at or past the end fails with a diagnostic. */
TEST(StripIOReadEncoded, StripOutOfRangeFails)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> buf(fullStripBytes(c), 0xEE);
    const Mark m = mark(cap);
    EXPECT_EQ(
        TIFFReadEncodedStrip(tif.get(), numStrips(c), buf.data(), kWholeStrip),
        -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Strip out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    /* The buffer is not touched. */
    EXPECT_EQ(buf, std::vector<uint8_t>(fullStripBytes(c), 0xEE));
    /* The handle remains usable. */
    ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, 0));
}

/* ===================================================================
 * TIFFWriteEncodedStrip
 * =================================================================== */

/*
 * Strips may be written in any order, and rewriting a strip replaces its
 * data (here with the same size, so it is rewritten in place).
 */
TEST(StripIOWriteEncoded, OutOfOrderAndRewrittenStripsReadBack)
{
    const Config c = kRgbSeparate;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        /* Write strip 4 first with the wrong (strip 0) content. */
        auto wrong = expectedStrip(c, 0);
        ASSERT_EQ(expectedStrip(c, 4).size(), wrong.size());
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 4, wrong.data(),
                                        static_cast<tmsize_t>(wrong.size())),
                  static_cast<tmsize_t>(wrong.size()));
        for (uint32_t s = numStrips(c); s-- > 0;)
        {
            auto buf = expectedStrip(c, s);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(),
                                            static_cast<tmsize_t>(buf.size())),
                      static_cast<tmsize_t>(buf.size()))
                << "strip " << s;
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

/*
 * A strip number more than one past the end fails with a diagnostic (one
 * past the end would grow a contiguous image).
 */
TEST(StripIOWriteEncoded, StripOutOfRangeFails)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedStrip(c, 0);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), numStrips(c) + 1, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Strip out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), numStrips(c));
}

/* Writing to a read handle fails and leaves the file unchanged. */
TEST(StripIOWriteEncoded, ReadHandleFails)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));
    const std::vector<uint8_t> before = mt.data();

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    auto buf = expectedStrip(c, 1);
    Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    m = mark(cap);
    EXPECT_EQ(TIFFWriteRawStrip(tif.get(), 0, buf.data(),
                                static_cast<tmsize_t>(buf.size())),
              -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    tif.reset();
    EXPECT_EQ(mt.data(), before);
}

/* ===================================================================
 * Raw strips
 * =================================================================== */

/*
 * For uncompressed data the raw bytes are the encoded bytes: TIFFReadRawStrip
 * returns what TIFFWriteEncodedStrip wrote, and those are the bytes at the
 * strip's offset in the file.
 */
TEST(StripIORaw, RawReadOfEncodedWriteMatches)
{
    const Config c = kRgbSeparate;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        const auto expected = expectedStrip(c, s);
        ASSERT_EQ(TIFFGetStrileByteCount(tif.get(), s), expected.size());
        EXPECT_EQ(readRaw(tif.get(), s), expected) << "strip " << s;
        const uint64_t off = TIFFGetStrileOffset(tif.get(), s);
        ASSERT_LE(off + expected.size(), mt.data().size());
        EXPECT_TRUE(
            std::equal(expected.begin(), expected.end(),
                       mt.data().begin() + static_cast<std::ptrdiff_t>(off)))
            << "strip " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An explicit size smaller than the strip reads that many bytes; a larger
 * one reads just the strip's byte count, leaving the rest untouched.
 */
TEST(StripIORaw, ReadSizeLimits)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t last = numStrips(c) - 1;
    const auto expected = expectedStrip(c, last);

    std::vector<uint8_t> buf(fullStripBytes(c) + 8, 0xEE);
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), last, buf.data(), 5), 5);
    EXPECT_TRUE(
        std::equal(expected.begin(), expected.begin() + 5, buf.begin()));
    EXPECT_TRUE(std::all_of(buf.begin() + 5, buf.end(),
                            [](uint8_t b) { return b == 0xEE; }));

    std::fill(buf.begin(), buf.end(), uint8_t{0xEE});
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), last, buf.data(),
                               static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(expected.size()));
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), buf.begin()));
    EXPECT_TRUE(
        std::all_of(buf.begin() + static_cast<std::ptrdiff_t>(expected.size()),
                    buf.end(), [](uint8_t b) { return b == 0xEE; }));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* A strip number at or past the end fails with a diagnostic. */
TEST(StripIORaw, ReadStripOutOfRangeFails)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> buf(fullStripBytes(c), 0xEE);
    for (uint32_t strip : {numStrips(c), 0xFFFFFFFFu})
    {
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFReadRawStrip(tif.get(), strip, buf.data(), kWholeStrip),
                  -1)
            << "strip " << strip;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), "Strip out of range"))
            << "strip " << strip;
        EXPECT_EQ(warningsSince(cap, m), 0u);
    }
    EXPECT_EQ(buf, std::vector<uint8_t>(fullStripBytes(c), 0xEE));
}

/*
 * TIFFWriteRawStrip writes the bytes verbatim and returns the count; for
 * uncompressed data TIFFReadEncodedStrip decodes them as the image.
 * Successive calls for the same strip append to it, as documented.
 */
TEST(StripIORaw, WriteRawAppendsAndReadsBack)
{
    const Config c = kRgbContig;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wb", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        for (uint32_t s = 0; s < numStrips(c); s++)
        {
            auto buf = expectedStrip(c, s);
            /* Each strip in two pieces of unequal size. */
            const tmsize_t first = static_cast<tmsize_t>(buf.size() / 3);
            const tmsize_t rest = static_cast<tmsize_t>(buf.size()) - first;
            EXPECT_EQ(TIFFWriteRawStrip(tif.get(), s, buf.data(), first), first)
                << "strip " << s;
            EXPECT_EQ(TIFFWriteRawStrip(tif.get(), s, buf.data() + first, rest),
                      rest)
                << "strip " << s;
            EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), s), buf.size())
                << "strip " << s;
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        EXPECT_EQ(readRaw(tif.get(), s), expectedStrip(c, s)) << "strip " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
}

/* ===================================================================
 * TIFFCurrentStrip
 * =================================================================== */

/* On a write handle the current strip is the last one written. */
TEST(StripIOCurrentStrip, TracksWrites)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), kNoStrip);
    for (uint32_t s : {2u, 0u, 1u})
    {
        auto buf = expectedStrip(c, s);
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), s, buf.data(),
                                        static_cast<tmsize_t>(buf.size())),
                  static_cast<tmsize_t>(buf.size()));
        EXPECT_EQ(TIFFCurrentStrip(tif.get()), s);
    }
    auto buf = expectedStrip(c, 2);
    ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 2, buf.data(), 1), 1);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 2u);
    EXPECT_TRUE(cap.errors().empty());
}

/*
 * On a read handle, TIFFReadEncodedStrip makes the strip it decodes
 * current.
 *
 * Surprise: not every read does.  For uncompressed data, a
 * TIFFReadEncodedStrip with an explicit size of at least the strip size
 * reads straight into the caller's buffer and leaves the current strip
 * unchanged, as does TIFFReadRawStrip.  Only reads through the library's
 * raw data buffer (size -1, or a short size) update it.
 */
TEST(StripIOCurrentStrip, TracksBufferedReadsOnly)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), kNoStrip);

    std::vector<uint8_t> buf(fullStripBytes(c));
    ASSERT_GT(TIFFReadEncodedStrip(tif.get(), 1, buf.data(), kWholeStrip), 0);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 1u);

    ASSERT_GT(TIFFReadEncodedStrip(tif.get(), 2, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              0);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 1u);

    ASSERT_GT(TIFFReadRawStrip(tif.get(), 0, buf.data(), kWholeStrip), 0);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 1u);

    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.data(), 3), 3);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 0u);

    ASSERT_GT(TIFFReadEncodedStrip(tif.get(), 2, buf.data(), kWholeStrip), 0);
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), 2u);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFReadBufferSetup
 * =================================================================== */

/*
 * With a caller-supplied buffer large enough for any strip, reads work.
 * The library reads each strip's raw data into that buffer, so after a
 * buffered read it holds the strip's (here uncompressed) bytes.
 */
TEST(StripIOReadBuffer, CallerBufferIsUsed)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    /* Declared before the handle so that it outlives it. */
    std::vector<uint8_t> rawbuf(fullStripBytes(c) + 8, 0xCC);
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, 0));
    EXPECT_EQ(TIFFReadBufferSetup(tif.get(), rawbuf.data(),
                                  static_cast<tmsize_t>(rawbuf.size())),
              1);
    /* Setting up the buffer forgets the current strip. */
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), kNoStrip);
    for (uint32_t s : {1u, 0u, 2u})
    {
        ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, s));
        const auto expected = expectedStrip(c, s);
        EXPECT_TRUE(
            std::equal(expected.begin(), expected.end(), rawbuf.begin()))
            << "strip " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * With a NULL buffer the library allocates one; a size smaller than a
 * strip is fine, since the library grows its own buffer as needed.
 */
TEST(StripIOReadBuffer, LibraryBufferWorks)
{
    const Config c = kRgbSeparate;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (tmsize_t size : {tmsize_t{1}, static_cast<tmsize_t>(4096)})
    {
        EXPECT_EQ(TIFFReadBufferSetup(tif.get(), nullptr, size), 1)
            << "size " << size;
        for (uint32_t s = 0; s < numStrips(c); s++)
        {
            ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, s));
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Divergence: the documentation says a NULL buffer is allocated at "the
 * appropriate size", but a NULL buffer with size 0 fails with "Invalid
 * buffer size".  The handle is still usable: the library allocates a
 * buffer on the next read.
 */
TEST(StripIOReadBuffer, LibraryBufferOfSizeZeroFails)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFReadBufferSetup(tif.get(), nullptr, 0), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Invalid buffer size"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, s));
    }
    EXPECT_EQ(cap.errors().size(), m.errors + 1);
}

/*
 * A caller buffer smaller than a strip is not grown: a read through the
 * buffer fails with "Data buffer too small to hold strip" and zero-fills
 * the destination.
 *
 * Surprise: reads that bypass the buffer still succeed.  For uncompressed
 * data, TIFFReadEncodedStrip with an explicit size of at least the strip
 * size, and TIFFReadRawStrip, read straight into the caller's destination.
 */
TEST(StripIOReadBuffer, TooSmallCallerBuffer)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    std::vector<uint8_t> rawbuf(8, 0xCC);
    ASSERT_LT(rawbuf.size(), expectedStrip(c, numStrips(c) - 1).size());
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFReadBufferSetup(tif.get(), rawbuf.data(),
                                  static_cast<tmsize_t>(rawbuf.size())),
              1);

    const auto expected = expectedStrip(c, 1);
    std::vector<uint8_t> buf(fullStripBytes(c), 0xEE);
    Mark m = mark(cap);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 1, buf.data(), kWholeStrip), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "Data buffer too small to hold strip 1"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(buf, std::vector<uint8_t>(fullStripBytes(c), 0));
    EXPECT_EQ(TIFFCurrentStrip(tif.get()), kNoStrip);
    EXPECT_EQ(rawbuf, std::vector<uint8_t>(8, 0xCC));

    m = mark(cap);
    std::fill(buf.begin(), buf.end(), uint8_t{0xEE});
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 1, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(expected.size()));
    EXPECT_EQ(buf, expected);

    std::fill(buf.begin(), buf.end(), uint8_t{0xEE});
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), 1, buf.data(), kWholeStrip),
              static_cast<tmsize_t>(expected.size()));
    EXPECT_EQ(buf, expected);
    EXPECT_EQ(cap.errors().size(), m.errors);
    EXPECT_EQ(warningsSince(cap, m), 0u);
}

/* ===================================================================
 * TIFFWriteBufferSetup
 * =================================================================== */

struct WriteBufferCase
{
    const char *label;
    bool caller; /* supply a caller buffer of the given size */
    tmsize_t size;
};

/*
 * For uncompressed data TIFFWriteEncodedStrip writes the caller's data
 * directly, so the write buffer is not involved: even a 4-byte caller
 * buffer (smaller than any strip) works silently.
 */
const WriteBufferCase kWriteBufferCases[] = {
    {"CallerBuffer", true, 4096},
    {"TooSmallCallerBuffer", true, 4},
    {"LibraryDefault", false, -1},
    {"LibraryExplicitSize", false, 16},
};

void PrintTo(const WriteBufferCase &w, std::ostream *os) { *os << w.label; }

class WriteBuffer : public ::testing::TestWithParam<WriteBufferCase>
{
};

TEST_P(WriteBuffer, SetupSucceedsAndImageRoundTrips)
{
    const WriteBufferCase &w = GetParam();
    const Config c = kRgbContig;
    MemoryTiff mt;
    {
        std::vector<uint8_t> rawbuf(w.caller ? static_cast<size_t>(w.size) : 0,
                                    0xCC);
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        EXPECT_EQ(TIFFWriteBufferSetup(
                      tif.get(), w.caller ? rawbuf.data() : nullptr, w.size),
                  1);
        ASSERT_NO_FATAL_FAILURE(writeStrips(tif.get(), c));
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
        if (w.caller)
        {
            EXPECT_EQ(rawbuf,
                      std::vector<uint8_t>(static_cast<size_t>(w.size), 0xCC));
        }
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

INSTANTIATE_TEST_SUITE_P(StripIO, WriteBuffer,
                         ::testing::ValuesIn(kWriteBufferCases),
                         [](const ::testing::TestParamInfo<WriteBufferCase> &i)
                         { return std::string(i.param.label); });

/* ===================================================================
 * TIFFSetupStrips
 * =================================================================== */

/* Whether strile is within the handle's current strip arrays. */
bool strileInArrays(TIFF *tif, uint32_t strile)
{
    int err = -1;
    (void)TIFFGetStrileOffsetWithErr(tif, strile, &err);
    return err == 0;
}

/*
 * On a fresh write handle there are no strip arrays until TIFFSetupStrips
 * (or the first write) creates them, sized from the current tags with all
 * offsets and byte counts zero.  Changing RowsPerStrip afterwards changes
 * TIFFNumberOfStrips (computed from the tags) but not the arrays;
 * calling TIFFSetupStrips again resizes them, and the image is then
 * written and read back with the new layout.
 */
TEST(StripIOSetupStrips, RecomputesArraysAfterRowsPerStripChange)
{
    Config c = kGrey;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        EXPECT_FALSE(strileInArrays(tif.get(), 0));

        EXPECT_EQ(TIFFSetupStrips(tif.get()), 1);
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 3u);
        EXPECT_TRUE(strileInArrays(tif.get(), 2));
        EXPECT_FALSE(strileInArrays(tif.get(), 3));
        for (uint32_t s = 0; s < 3; s++)
        {
            EXPECT_EQ(TIFFGetStrileOffset(tif.get(), s), 0u);
            EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), s), 0u);
        }

        c.rowsPerStrip = 2;
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, c.rowsPerStrip),
                  1);
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 5u);
        EXPECT_FALSE(strileInArrays(tif.get(), 3));

        EXPECT_EQ(TIFFSetupStrips(tif.get()), 1);
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 5u);
        EXPECT_TRUE(strileInArrays(tif.get(), 4));
        EXPECT_FALSE(strileInArrays(tif.get(), 5));

        ASSERT_NO_FATAL_FAILURE(writeStrips(tif.get(), c));
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));
}

/* For separate planes the arrays hold one strip per plane per band. */
TEST(StripIOSetupStrips, SeparatePlanes)
{
    const Config c = kRgbSeparate;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    EXPECT_EQ(TIFFSetupStrips(tif.get()), 1);
    EXPECT_TRUE(strileInArrays(tif.get(), numStrips(c) - 1));
    EXPECT_FALSE(strileInArrays(tif.get(), numStrips(c)));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFGetStrileOffset / TIFFGetStrileByteCount
 * =================================================================== */

struct StrileOpen
{
    const char *label;
    const char *mode;
};

/* Normal, deferred ('D') and on-demand ('O') strile loading. */
const StrileOpen kStrileOpens[] = {
    {"Normal", "r"},
    {"Deferred", "rD"},
    {"OnDemand", "rO"},
};

void PrintTo(const StrileOpen &o, std::ostream *os) { *os << o.label; }

class StrileQuery
    : public ::testing::TestWithParam<std::tuple<StrileOpen, Variant>>
{
};

/*
 * The per-strile queries agree with the StripOffsets and StripByteCounts
 * arrays and with the data in the file.  They are made before the arrays
 * are fetched, so that deferred and on-demand loading is exercised.  The
 * image has one row per strip, so there are more strips than fit in a
 * directory entry.
 */
TEST_P(StrileQuery, AgreesWithTagArrays)
{
    const StrileOpen &o = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    Config c = kGrey;
    c.rowsPerStrip = 1;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, v.mode, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open(o.mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t n = numStrips(c);
    ASSERT_EQ(TIFFNumberOfStrips(tif.get()), n);
    std::vector<uint64_t> offsets, counts;
    for (uint32_t s = 0; s < n; s++)
    {
        int err = -1;
        offsets.push_back(TIFFGetStrileOffsetWithErr(tif.get(), s, &err));
        EXPECT_EQ(err, 0) << "strip " << s;
        err = -1;
        counts.push_back(TIFFGetStrileByteCountWithErr(tif.get(), s, &err));
        EXPECT_EQ(err, 0) << "strip " << s;
        EXPECT_EQ(TIFFGetStrileOffset(tif.get(), s), offsets.back());
        EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), s), counts.back());

        const auto expected = expectedStrip(c, s);
        EXPECT_EQ(counts.back(), expected.size()) << "strip " << s;
        ASSERT_LE(offsets.back() + counts.back(), mt.data().size());
        EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                               mt.data().begin() +
                                   static_cast<std::ptrdiff_t>(offsets.back())))
            << "strip " << s;
    }

    uint64_t *tagOffsets = nullptr;
    uint64_t *tagCounts = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_STRIPOFFSETS, &tagOffsets), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_STRIPBYTECOUNTS, &tagCounts), 1);
    ASSERT_NE(tagOffsets, nullptr);
    ASSERT_NE(tagCounts, nullptr);
    EXPECT_EQ(std::vector<uint64_t>(tagOffsets, tagOffsets + n), offsets);
    EXPECT_EQ(std::vector<uint64_t>(tagCounts, tagCounts + n), counts);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * An index at or past the number of strips returns 0 and, for the WithErr
 * variants, sets *pbErr to 1.  No diagnostic is emitted.
 */
TEST_P(StrileQuery, OutOfRangeReturnsZeroWithError)
{
    const StrileOpen &o = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, v.mode, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open(o.mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t s : {numStrips(c), numStrips(c) + 1, 0xFFFFFFFFu})
    {
        int err = -1;
        EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif.get(), s, &err), 0u);
        EXPECT_EQ(err, 1) << "strip " << s;
        err = -1;
        EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif.get(), s, &err), 0u);
        EXPECT_EQ(err, 1) << "strip " << s;
        EXPECT_EQ(TIFFGetStrileOffset(tif.get(), s), 0u);
        EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), s), 0u);
    }
    /* A valid index afterwards clears *pbErr. */
    int err = -1;
    EXPECT_NE(TIFFGetStrileByteCountWithErr(tif.get(), 0, &err), 0u);
    EXPECT_EQ(err, 0);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(
    StripIO, StrileQuery,
    ::testing::Combine(::testing::ValuesIn(kStrileOpens),
                       ::testing::ValuesIn(kVariants)),
    [](const ::testing::TestParamInfo<StrileQuery::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/*
 * On a write handle the queries see the arrays as they are filled in:
 * a strip's byte count becomes non-zero, and its offset is set, once it
 * has been written.
 */
TEST(StripIOStrile, WriteHandleSeesWrittenStrips)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedStrip(c, 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 1, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
    int err = -1;
    EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif.get(), 1, &err), buf.size());
    EXPECT_EQ(err, 0);
    const uint64_t off = TIFFGetStrileOffset(tif.get(), 1);
    EXPECT_NE(off, 0u);
    ASSERT_LE(off + buf.size(), mt.data().size());
    EXPECT_TRUE(
        std::equal(buf.begin(), buf.end(),
                   mt.data().begin() + static_cast<std::ptrdiff_t>(off)));
    for (uint32_t s : {0u, 2u})
    {
        err = -1;
        EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif.get(), s, &err), 0u);
        EXPECT_EQ(err, 0);
        EXPECT_EQ(TIFFGetStrileOffset(tif.get(), s), 0u);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * TIFFReadFromUserBuffer
 * =================================================================== */

/*
 * The raw bytes of each strip, handed over in caller memory, decode to
 * the same data as TIFFReadEncodedStrip.  Afterwards no strip is current,
 * and the handle's own reads still work.
 */
TEST(StripIOUserBuffer, DecodesRawStrips)
{
    const Config c = kRgbSeparate;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        auto raw = readRaw(tif.get(), s);
        ASSERT_FALSE(raw.empty());
        const auto expected = expectedStrip(c, s);
        std::vector<uint8_t> out(expected.size(), 0xEE);
        EXPECT_EQ(TIFFReadFromUserBuffer(tif.get(), s, raw.data(),
                                         static_cast<tmsize_t>(raw.size()),
                                         out.data(),
                                         static_cast<tmsize_t>(out.size())),
                  1)
            << "strip " << s;
        EXPECT_EQ(out, expected) << "strip " << s;
        EXPECT_EQ(TIFFCurrentStrip(tif.get()), kNoStrip);
        ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, s));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * It decodes the supplied bytes, not the file's: strip 0's number with
 * strip 1's bytes yields strip 1's data.
 */
TEST(StripIOUserBuffer, DecodesSuppliedBytesNotFile)
{
    const Config c = kGrey;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    auto in = expectedStrip(c, 1);
    const auto expected = in;
    ASSERT_NE(expected, expectedStrip(c, 0));
    std::vector<uint8_t> out(expected.size(), 0xEE);
    EXPECT_EQ(TIFFReadFromUserBuffer(
                  tif.get(), 0, in.data(), static_cast<tmsize_t>(in.size()),
                  out.data(), static_cast<tmsize_t>(out.size())),
              1);
    EXPECT_EQ(out, expected);
    /* The input is unchanged (no bit reversal is needed). */
    EXPECT_EQ(in, expected);
    ASSERT_NO_FATAL_FAILURE(expectStrip(tif.get(), c, 0));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * Deflate (only when the codec is configured)
 * =================================================================== */

/*
 * An encoded round trip under Adobe Deflate: the raw bytes differ from the
 * decoded data, and TIFFReadFromUserBuffer decodes them with the handle's
 * codec.
 */
TEST(StripIODeflate, EncodedRoundTripAndUserBuffer)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE))
    {
        GTEST_SKIP() << "Deflate codec not configured";
    }

    const Config c = kRgbContig;
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c, COMPRESSION_ADOBE_DEFLATE));
    ASSERT_NO_FATAL_FAILURE(expectImage(mt, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t compression = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_ADOBE_DEFLATE);
    for (uint32_t s = 0; s < numStrips(c); s++)
    {
        auto raw = readRaw(tif.get(), s);
        ASSERT_FALSE(raw.empty());
        const auto expected = expectedStrip(c, s);
        EXPECT_NE(raw, expected) << "strip " << s;
        std::vector<uint8_t> out(expected.size(), 0xEE);
        EXPECT_EQ(TIFFReadFromUserBuffer(tif.get(), s, raw.data(),
                                         static_cast<tmsize_t>(raw.size()),
                                         out.data(),
                                         static_cast<tmsize_t>(out.size())),
                  1)
            << "strip " << s;
        EXPECT_EQ(out, expected) << "strip " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

} // namespace
