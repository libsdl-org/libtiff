/*
 * Black-box tests of the Zstandard codec (tif_zstd.c) through the
 * public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  The compressed streams the encoder produces depend on
 * the version of the zstd library the build links, so encoder output
 * bytes are never pinned, and error-path assertions pin only libtiff's
 * own module names and message prefixes, never zstd's error strings.
 *
 * Deterministic decoder input is hand-built from zstd frames holding
 * raw (uncompressed) blocks, whose bytes are fixed by the zstd format
 * specification (RFC 8878) and therefore decode identically under
 * every zstd version.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

namespace
{

// Every test skips when the codec is not compiled in.
class Zstd : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_ZSTD))
        {
            GTEST_SKIP() << "ZSTD codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale ZSTD image.
void setFields(TIFF *tif, uint32_t width, uint32_t length,
               uint32_t rowsPerStrip)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_ZSTD), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// Position-dependent, mildly compressible test pixels.
std::vector<uint8_t> patternPixels(size_t count)
{
    std::vector<uint8_t> pixels(count);
    for (size_t i = 0; i < count; i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 7 + (i >> 4) * 3) & 0xFF);
    }
    return pixels;
}

/*
 * Wrap `payload` in a zstd frame of raw (uncompressed) blocks of the
 * given sizes (RFC 8878).  Raw blocks copy the payload verbatim, so the
 * whole frame is fixed by the format and decodes identically under
 * every zstd version.  The frame uses the single-segment layout with a
 * one-byte Frame_Content_Size, so the payload must be under 256 bytes,
 * and carries no content checksum.
 */
std::vector<uint8_t> zstdRawFrame(const std::vector<uint8_t> &payload,
                                  const std::vector<size_t> &blockSizes)
{
    EXPECT_LT(payload.size(), size_t(256));
    /* Magic number, then Frame_Header_Descriptor 0x20: Single_Segment
     * set, Frame_Content_Size field of one byte, no checksum, no
     * dictionary; no Window_Descriptor in single-segment frames. */
    std::vector<uint8_t> out = {
        0x28, 0xB5, 0x2F, 0xFD, 0x20, static_cast<uint8_t>(payload.size())};
    /* The frame is sized first and then filled, because growing it with
     * range inserts gives GCC 13 -O3 false -Wstringop-overflow warnings. */
    size_t total = 0;
    for (const size_t n : blockSizes)
    {
        total += n;
    }
    EXPECT_EQ(total, payload.size());
    if (total > payload.size())
    {
        return {};
    }
    size_t at = out.size();
    out.resize(at + (3 * blockSizes.size()) + total);
    size_t pos = 0;
    for (size_t i = 0; i < blockSizes.size(); i++)
    {
        const size_t n = blockSizes[i];
        /* Block_Header, 3 bytes little-endian: bit 0 Last_Block,
         * bits 1-2 Block_Type (0 = Raw_Block), bits 3-23 Block_Size. */
        const uint32_t header = (i + 1 == blockSizes.size() ? 1u : 0u) |
                                (static_cast<uint32_t>(n) << 3);
        out[at++] = static_cast<uint8_t>(header & 0xFF);
        out[at++] = static_cast<uint8_t>((header >> 8) & 0xFF);
        out[at++] = static_cast<uint8_t>((header >> 16) & 0xFF);
        std::copy_n(payload.data() + pos, n, out.data() + at);
        at += n;
        pos += n;
    }
    return out;
}

// Build a one-IFD ZSTD file around a hand-assembled strip.
void buildZstdFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip,
                   uint32_t byteCount)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_ZSTD}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {byteCount}),
    });
    mem.data() = raw.bytes();
}

void buildZstdFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    buildZstdFile(mem, strip, width, length, rowsPerStrip,
                  static_cast<uint32_t>(strip.size()));
}

// Write `pixels` as a single-strip image and close the file.
void writeZstdImage(MemoryTiff &mem, const std::vector<uint8_t> &pixels,
                    uint32_t width, uint32_t length)
{
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    setFields(w, width, length, length);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);
}

} // namespace

TEST_F(Zstd, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_ZSTD);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "ZSTD");
}

TEST_F(Zstd, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* The anti-decompression-bomb heuristic for ZSTD streams. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 33000u);
    TIFFClose(tif);
}

TEST_F(Zstd, DefaultLevelIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    int level = 42;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ZSTD_LEVEL, &level), 1);
    EXPECT_EQ(level, 9);
    TIFFClose(tif);
}

TEST_F(Zstd, LevelSetNeverFailsAndSticks)
{
    /* Unlike ZIPQUALITY, which rejects out-of-range values (returning
     * 0 from TIFFSetField), ZSTD_LEVEL is never validated: any value
     * is accepted and stored, and an out-of-range one merely warns.
     * The warning names the real maximum, ZSTD_maxCLevel(), which is a
     * property of the linked zstd and is not pinned here. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);

    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ZSTD_LEVEL, 1), 1);
    EXPECT_TRUE(capture.warnings().empty());

    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZSTD_LEVEL, 0), 1);
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "ZSTDVSetField",
                       {"ZSTD_LEVEL should be between 1"}));
    int level = 42;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ZSTD_LEVEL, &level), 1);
    EXPECT_EQ(level, 0); /* the rejected-by-warning value sticks */

    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZSTD_LEVEL, -5), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZSTD_LEVEL, 1000000), 1);
    EXPECT_EQ(capture.warnings().size(), 3u);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ZSTD_LEVEL, &level), 1);
    EXPECT_EQ(level, 1000000);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Zstd, LevelExtremesRoundTrip)
{
    /* Levels 1 and 22 span the documented range (22 has been
     * ZSTD_maxCLevel() in every supported zstd).  The compressed
     * streams differ by level and zstd version, so only the round trip
     * is asserted, never the encoded bytes. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    for (int level : {1, 22})
    {
        SCOPED_TRACE(level);
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("wl", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_ZSTD_LEVEL, level), 1);
        int stored = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZSTD_LEVEL, &stored), 1);
        EXPECT_EQ(stored, level);
        ASSERT_EQ(TIFFWriteEncodedStrip(w, 0,
                                        const_cast<uint8_t *>(pixels.data()),
                                        static_cast<tmsize_t>(pixels.size())),
                  static_cast<tmsize_t>(pixels.size()));
        TIFFClose(w);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());

        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        EXPECT_GT(TIFFRawStripSize(r, 0), 0);
        std::vector<uint8_t> out(pixels.size());
        ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                       static_cast<tmsize_t>(out.size())),
                  static_cast<tmsize_t>(out.size()));
        EXPECT_EQ(out, pixels);
        TIFFClose(r);
    }
}

TEST_F(Zstd, StoredOutOfRangeLevelStillEncodes)
{
    /* A stored out-of-range level is handed to zstd as-is at encode
     * time.  Level 0 means "default level" to zstd, so after the
     * set-time warning the encode succeeds and round-trips. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("wl", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    EXPECT_EQ(TIFFSetField(w, TIFFTAG_ZSTD_LEVEL, 0), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "ZSTDVSetField",
                       {"ZSTD_LEVEL should be between 1"}));

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

namespace
{

struct Format
{
    const char *name;
    const char *mode;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class ZstdFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_ZSTD))
        {
            GTEST_SKIP() << "ZSTD codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, ZstdFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(ZstdFormat, MultiStripRoundTrip)
{
    constexpr uint32_t kWidth = 7;
    constexpr uint32_t kLength = 5; /* 3 strips of 2, 2 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kRowsPerStrip);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(
            TIFFWriteScanline(
                w,
                const_cast<uint8_t *>(&pixels[static_cast<size_t>(y) * kWidth]),
                y, 0),
            1)
            << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint16_t compression = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_ZSTD);
    EXPECT_EQ(TIFFNumberOfStrips(r), 3u);
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint8_t> row(kWidth);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row.data(),
                              &pixels[static_cast<size_t>(y) * kWidth], kWidth),
                  0)
            << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zstd, SixteenBitSamplesRoundTripBothOrders)
{
    /* 16-bit samples through both file byte orders exercises the
     * post-decode byte swap over the codec. */
    constexpr uint32_t kWidth = 5;
    constexpr uint32_t kLength = 3;
    std::vector<uint16_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint16_t>(0x0102 * (i % 7) + 0x3344);
    }

    for (const char *mode : {"wl", "wb"})
    {
        SCOPED_TRACE(mode);
        MemoryTiff mem;
        TIFF *w = mem.open(mode);
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 16), 1);
        for (uint32_t y = 0; y < kLength; y++)
        {
            std::vector<uint16_t> row(&pixels[static_cast<size_t>(y) * kWidth],
                                      &pixels[static_cast<size_t>(y) * kWidth] +
                                          kWidth);
            ASSERT_EQ(TIFFWriteScanline(w, row.data(), y, 0), 1) << y;
        }
        TIFFClose(w);

        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        std::vector<uint16_t> out(pixels.size());
        ASSERT_EQ(TIFFReadEncodedStrip(
                      r, 0, out.data(),
                      static_cast<tmsize_t>(out.size() * sizeof(uint16_t))),
                  static_cast<tmsize_t>(out.size() * sizeof(uint16_t)));
        EXPECT_EQ(out, pixels);
        TIFFClose(r);
    }
}

TEST_F(Zstd, HorizontalPredictorRoundTrip)
{
    /* Light touch only: the predictor stage has its own suite.  This
     * checks the codec composes with it and the tag round-trips. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    uint16_t predictor = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_PREDICTOR, &predictor), 1);
    EXPECT_EQ(predictor, PREDICTOR_HORIZONTAL);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(Zstd, RawBlockFrameDecodesExactly)
{
    /* A hand-built frame of two raw blocks decodes to exactly the
     * payload bytes under every zstd version. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    buildZstdFile(mem, zstdRawFrame(pixels, {8, 8}), kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zstd, ShortFrameKeepsPrefixAndZeroFills)
{
    /* A valid, complete frame holding fewer bytes than the strip
     * needs: the decoded prefix is kept, the remainder is zeroed (not
     * stale), and the shortfall is diagnosed by ZSTDDecode. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> half = patternPixels(kWidth);

    MemoryTiff mem;
    buildZstdFile(mem, zstdRawFrame(half, {half.size()}), kWidth, kLength,
                  kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(std::memcmp(out.data(), half.data(), half.size()), 0);
    for (size_t i = half.size(); i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZSTDDecode",
                       {"Not enough data at scanline"}));
    TIFFClose(r);
}

TEST_F(Zstd, GarbageStreamFailsAndZeroFills)
{
    /* Bytes that are not a zstd frame (bad magic).  The read fails,
     * ZSTDDecode reports the zstd error (whose wording belongs to
     * zstd and is not pinned), and the whole output buffer is zeroed. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                          0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

    MemoryTiff mem;
    buildZstdFile(mem, garbage, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (size_t i = 0; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZSTDDecode",
                       {"Error in ZSTD_decompressStream()"}));
    TIFFClose(r);
}

TEST_F(Zstd, TruncatedFrameFailsDecode)
{
    /* A raw block cut mid-payload.  ZSTD_decompressStream reports no
     * error for truncation, just that it wants more input, so the
     * failure is diagnosed as a data shortfall by ZSTDDecode itself;
     * the bytes before the cut are kept and the rest are zeroed. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);
    std::vector<uint8_t> wire = zstdRawFrame(pixels, {pixels.size()});
    wire.resize(4 + 2 + 3 + 4); /* magic, header, block header, 4 bytes */

    MemoryTiff mem;
    buildZstdFile(mem, wire, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(std::memcmp(out.data(), pixels.data(), 4), 0);
    for (size_t i = 4; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZSTDDecode",
                       {"Not enough data at scanline"}));
    TIFFClose(r);
}

TEST_F(Zstd, ZeroByteCountStripFailsToRead)
{
    /* A zero strip byte count is rejected before the codec runs, so
     * the output buffer is not touched. */
    MemoryTiff mem;
    buildZstdFile(mem, {}, 8, 1, 1, 0);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(8, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFillStrip",
                       {"Invalid strip byte count"}));
    TIFFClose(r);
}

TEST_F(Zstd, ScanlineReadsFromMultiRowStrip)
{
    /* Scanline reads decode a row at a time from one compressed
     * stream, exercising the streaming decode path. */
    constexpr uint32_t kWidth = 17;
    constexpr uint32_t kLength = 5;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeZstdImage(mem, pixels, kWidth, kLength);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(r), 1u);
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint8_t> row(kWidth, 0xAA);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row.data(),
                              &pixels[static_cast<size_t>(y) * kWidth], kWidth),
                  0)
            << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zstd, ScanlineFailureIsNotSticky)
{
    /* Unlike zip (and lzma, webp), the ZSTD codec keeps no sticky
     * error state within a strip: after a failed scanline decode the
     * next read calls into zstd again and fails afresh with another
     * ZSTDDecode error rather than a "previous error" diagnostic. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                          0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

    MemoryTiff mem;
    buildZstdFile(mem, garbage, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> row(kWidth, 0xAA);
    EXPECT_EQ(TIFFReadScanline(r, row.data(), 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZSTDDecode", {}));

    const size_t errorsAfterFirst = capture.errors().size();
    EXPECT_EQ(TIFFReadScanline(r, row.data(), 1, 0), -1);
    ASSERT_GT(capture.errors().size(), errorsAfterFirst);
    EXPECT_TRUE(isDiag(capture.errors().back(), "ZSTDDecode", {}));
    EXPECT_FALSE(capture.errorsContain("previous error"));
    TIFFClose(r);
}

TEST_F(Zstd, PartialEncodedStripReadReturnsPrefix)
{
    /* TIFFReadEncodedStrip with a buffer smaller than the decoded
     * strip returns just that many bytes: the streaming decoder stops
     * once the output buffer is full. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeZstdImage(mem, pixels, kWidth, kLength);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    constexpr tmsize_t kHalf = kWidth * kLength / 2;
    std::vector<uint8_t> out(static_cast<size_t>(kHalf), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), kHalf), kHalf);
    EXPECT_EQ(std::memcmp(out.data(), pixels.data(), out.size()), 0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zstd, WriteFaultFailsEncodedStrip)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 1, 1);
    std::vector<uint8_t> pixels = patternPixels(8);

    mem.failWritesAfter(0);
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    mem.resetFaults();
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(Zstd, ReadFaultFailsEncodedStrip)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeZstdImage(mem, pixels, kWidth, kLength);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);

    mem.failReadsAfter(0);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    /* The same handle recovers once the fault is cleared. */
    mem.resetFaults();
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}
