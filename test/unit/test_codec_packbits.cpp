/*
 * Black-box tests of the PackBits codec (tif_packbits.c) through the
 * public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  The exact encoded bytes the encoder produces are pinned
 * deliberately: they are visible to every reader of the files libtiff
 * writes, so unintended changes to the encoder's run/literal choices
 * should fail a test even when the data still round-trips.  Where
 * behaviour is surprising it is recorded with a comment rather than
 * asserting what might be preferable.
 *
 * Decoder robustness is tested with hand-assembled PackBits streams
 * (RawTiff), which the library's writer could not produce.
 */

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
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
class PackBits : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
        {
            GTEST_SKIP() << "PackBits codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale PackBits image.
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// Write `pixels` as a single-strip image of one row per byte count and
// return the encoded strip bytes.
std::vector<uint8_t> encodeRows(MemoryTiff &mem,
                                const std::vector<uint8_t> &pixels,
                                uint32_t width, uint32_t length)
{
    TIFF *tif = mem.open("wl");
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    setFields(tif, width, length, length);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0,
                                    const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(tif);

    TIFF *r = mem.open("r");
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return {};
    }
    const tmsize_t rawSize = TIFFRawStripSize(r, 0);
    EXPECT_GT(rawSize, 0);
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    EXPECT_EQ(TIFFReadRawStrip(r, 0, raw.data(), rawSize), rawSize);
    TIFFClose(r);
    return raw;
}

// Build a one-IFD PackBits file around a hand-assembled strip.
void buildPackBitsFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                       uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_PACKBITS}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    });
    mem.data() = raw.bytes();
}

} // namespace

TEST_F(PackBits, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_PACKBITS);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "PackBits");
}

TEST_F(PackBits, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* The anti-decompression-bomb heuristic for PackBits. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 64u);
    TIFFClose(tif);
}

/*
 * Exact encoded bytes for the encoder's run/literal decisions.  Control
 * bytes: 0..127 copy n+1 literal bytes, 0x81..0xFF repeat the next byte
 * 257-n times, 0x80 is a no-op the encoder never emits.
 */
TEST_F(PackBits, EncoderWireBytesArePinned)
{
    struct Golden
    {
        const char *name;
        std::vector<uint8_t> pixels;
        std::vector<uint8_t> wire;
    };

    std::vector<uint8_t> longRun129(129, 0x07);
    std::vector<uint8_t> longRun130(130, 0x07);
    std::vector<uint8_t> maxRun(128, 0x07);

    /* 129 bytes with no two adjacent equal: a literal crossing the
     * 128-byte count limit splits into a full and a one-byte literal. */
    std::vector<uint8_t> longLiteral(129);
    for (size_t i = 0; i < longLiteral.size(); i++)
    {
        longLiteral[i] = static_cast<uint8_t>(i * 3 + 1);
    }
    std::vector<uint8_t> longLiteralWire;
    longLiteralWire.push_back(127);
    longLiteralWire.insert(longLiteralWire.end(), longLiteral.begin(),
                           longLiteral.begin() + 128);
    longLiteralWire.push_back(0);
    longLiteralWire.push_back(longLiteral[128]);

    const std::vector<Golden> cases = {
        {"single literal", {0x2A}, {0x00, 0x2A}},
        {"distinct literal", {1, 2, 3}, {0x02, 1, 2, 3}},
        {"two-byte run", {5, 5}, {0xFF, 5}},
        {"run of 128 (maximum)", std::move(maxRun), {0x81, 0x07}},
        /* A 129-byte run leaves one byte after the 128-chunk, which is
         * emitted as a one-byte literal, not merged. */
        {"run of 129", std::move(longRun129), {0x81, 0x07, 0x00, 0x07}},
        {"run of 130", std::move(longRun130), {0x81, 0x07, 0xFF, 0x07}},
        {"literal then run", {1, 2, 2, 2}, {0x00, 1, 0xFE, 2}},
        /* literal, two-byte run, literal collapses to one literal. */
        {"literal-run-literal merge", {1, 2, 2, 3}, {0x03, 1, 2, 2, 3}},
        {"run then literal", {5, 5, 1}, {0xFF, 5, 0x00, 1}},
        {"long literal split at 128", std::move(longLiteral),
         std::move(longLiteralWire)},
    };

    for (const Golden &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        const std::vector<uint8_t> wire = encodeRows(
            mem, c.pixels, static_cast<uint32_t>(c.pixels.size()), 1);
        EXPECT_EQ(wire, c.wire);

        /* And the pinned bytes decode back to the input. */
        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        std::vector<uint8_t> out(c.pixels.size());
        ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                       static_cast<tmsize_t>(out.size())),
                  static_cast<tmsize_t>(out.size()));
        EXPECT_EQ(out, c.pixels);
        TIFFClose(r);
    }
}

TEST_F(PackBits, RunsDoNotCrossRowBoundaries)
{
    /* Two rows of identical bytes in one strip encode as one run per
     * row, so scanline readers see self-contained rows. */
    MemoryTiff mem;
    const std::vector<uint8_t> pixels(4, 0x07); /* 2x2, all the same */
    const std::vector<uint8_t> wire = encodeRows(mem, pixels, 2, 2);
    EXPECT_EQ(wire, (std::vector<uint8_t>{0xFF, 0x07, 0xFF, 0x07}));
}

namespace
{

struct Format
{
    const char *name;
    const char *mode;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class PackBitsFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
        {
            GTEST_SKIP() << "PackBits codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, PackBitsFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(PackBitsFormat, MultiStripRoundTrip)
{
    constexpr uint32_t kWidth = 7;
    constexpr uint32_t kLength = 5; /* 3 strips of 2, 2 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 2;

    /* Position-dependent mix of short runs and literals. */
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            pixels[y * kWidth + x] = static_cast<uint8_t>(y * 16 + (x / 3) * 5);
        }
    }

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kRowsPerStrip);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(w, &pixels[static_cast<size_t>(y) * kWidth],
                                    y, 0),
                  1)
            << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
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

TEST_F(PackBits, SixteenBitBigEndianRoundTrip)
{
    /* The codec is byte-oriented; sample byte order is the library's
     * concern and must still round-trip through an opposite-order file. */
    constexpr uint32_t kWidth = 5;
    constexpr uint32_t kLength = 3;
    std::vector<uint16_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint16_t>(0x0102 * (i % 7) + 0x3344);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("wb");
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
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint16_t> row(kWidth);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row.data(),
                              &pixels[static_cast<size_t>(y) * kWidth],
                              static_cast<size_t>(kWidth) * 2),
                  0)
            << y;
    }
    TIFFClose(r);
}

TEST_F(PackBits, TiledRoundTripWithPartialEdgeTile)
{
    constexpr uint32_t kWidth = 20; /* two 16x16 tiles, second 4 wide */
    constexpr uint32_t kLength = 12;
    constexpr uint32_t kTileDim = 16;

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILEWIDTH, kTileDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILELENGTH, kTileDim), 1);

    const tmsize_t tileSize = TIFFTileSize(w);
    ASSERT_EQ(tileSize, static_cast<tmsize_t>(kTileDim * kTileDim));
    /* Whole tile buffers, padding included, tagged per tile. */
    std::vector<uint8_t> tile0(static_cast<size_t>(tileSize));
    std::vector<uint8_t> tile1(static_cast<size_t>(tileSize));
    for (size_t i = 0; i < tile0.size(); i++)
    {
        tile0[i] = static_cast<uint8_t>(i & 0xFF);
        tile1[i] = static_cast<uint8_t>(0x80 | (i & 0x7F));
    }
    ASSERT_EQ(TIFFWriteTile(w, tile0.data(), 0, 0, 0, 0), tileSize);
    ASSERT_EQ(TIFFWriteTile(w, tile1.data(), kTileDim, 0, 0, 0), tileSize);
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfTiles(r), 2u);
    std::vector<uint8_t> out(static_cast<size_t>(tileSize));
    ASSERT_EQ(TIFFReadTile(r, out.data(), 0, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile0);
    ASSERT_EQ(TIFFReadTile(r, out.data(), kTileDim, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile1);
    TIFFClose(r);
}

TEST_F(PackBits, DecodesLiteralRunAndNop)
{
    /* no-op (0x80), one literal, then a two-byte run. */
    MemoryTiff mem;
    buildPackBitsFile(mem, {0x80, 0x00, 0x41, 0xFF, 0x07}, 3, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[3] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, 3), 3);
    EXPECT_EQ(out[0], 0x41);
    EXPECT_EQ(out[1], 0x07);
    EXPECT_EQ(out[2], 0x07);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(PackBits, ReplicateOverrunIsClampedWithWarning)
{
    /* A 128-byte replicate into a 4-byte row is clamped, with a
     * warning; the decode still succeeds. */
    MemoryTiff mem;
    buildPackBitsFile(mem, {0x81, 0x09}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4] = {0};
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), 4);
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0x09);
    }
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "PackBitsDecode",
                       {"Discarding", "buffer overrun"}));
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(PackBits, LiteralOverrunIsClampedWithWarning)
{
    /* A 4-byte literal into a 2-byte row: the first two bytes are
     * kept and the rest discarded with a warning. */
    MemoryTiff mem;
    buildPackBitsFile(mem, {0x03, 0x61, 0x62, 0x63, 0x64}, 2, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2] = {0};
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), 2);
    EXPECT_EQ(out[0], 0x61);
    EXPECT_EQ(out[1], 0x62);
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "PackBitsDecode",
                       {"Discarding", "buffer overrun"}));
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(PackBits, TruncatedReplicateFailsAndZeroFills)
{
    /* A replicate control byte with no value byte. */
    MemoryTiff mem;
    buildPackBitsFile(mem, {0xFF}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0); /* undecoded output is zeroed, not stale */
    }
    EXPECT_FALSE(capture.warnings().empty());
    EXPECT_TRUE(isDiag(capture.warnings()[0], "PackBitsDecode",
                       {"Terminating", "lack of data"}));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PackBitsDecode",
                       {"Not enough data for scanline"}));
    TIFFClose(tif);
}

TEST_F(PackBits, TruncatedLiteralFailsAndZeroFills)
{
    /* A 4-byte literal with only two bytes of payload: nothing is
     * copied, the row is zeroed and the read fails. */
    MemoryTiff mem;
    buildPackBitsFile(mem, {0x03, 0x61, 0x62}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    EXPECT_FALSE(capture.warnings().empty());
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PackBitsDecode",
                       {"Not enough data for scanline"}));
    TIFFClose(tif);
}

TEST_F(PackBits, NopOnlyStreamFailsAndZeroFills)
{
    MemoryTiff mem;
    buildPackBitsFile(mem, {0x80}, 2, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), -1);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[1], 0);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PackBitsDecode",
                       {"Not enough data for scanline"}));
    TIFFClose(tif);
}

TEST_F(PackBits, ScanlinesDecodeRowByRowFromOneStrip)
{
    /* Two self-contained rows in one strip read correctly through the
     * scanline interface, which decodes a row at a time. */
    MemoryTiff mem;
    buildPackBitsFile(mem,
                      {0x03, 0x61, 0x62, 0x63, 0x64, /* row 0 literal */
                       0x81, 0x35},                  /* row 1 clamped run */
                      4, 2, 2);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t row[4] = {0};
    ASSERT_EQ(TIFFReadScanline(tif, row, 0, 0), 1);
    EXPECT_EQ(std::memcmp(row, "\x61\x62\x63\x64", 4), 0);
    ASSERT_EQ(TIFFReadScanline(tif, row, 1, 0), 1);
    for (uint8_t byte : row)
    {
        EXPECT_EQ(byte, 0x35);
    }
    /* The row-1 replicate overran the row and was clamped. */
    EXPECT_FALSE(capture.warnings().empty());
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(PackBits, ScanlineSkipAheadIsRejected)
{
    /* PackBits supports no random access within a strip: skipping a
     * row forward fails, while restarting from row 0 succeeds. */
    constexpr uint32_t kWidth = 4;
    constexpr uint32_t kLength = 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t row[kWidth];
    ASSERT_EQ(TIFFReadScanline(r, row, 0, 0), 1);
    EXPECT_EQ(TIFFReadScanline(r, row, 2, 0), -1); /* forward skip */
    EXPECT_TRUE(capture.errorsContain("does not support random access"));
    /* Restarting the strip from row 0 still works... */
    ASSERT_EQ(TIFFReadScanline(r, row, 0, 0), 1);
    EXPECT_EQ(row[0], 0);
    /* ...and sequential reading reaches the skipped row. */
    ASSERT_EQ(TIFFReadScanline(r, row, 1, 0), 1);
    ASSERT_EQ(TIFFReadScanline(r, row, 2, 0), 1);
    EXPECT_EQ(row[0], 2 * kWidth);
    TIFFClose(r);
}

TEST_F(PackBits, ReadFromUserBufferDecodesSuppliedBytes)
{
    constexpr uint32_t kWidth = 6;
    std::vector<uint8_t> pixels = {9, 9, 9, 1, 2, 3};

    MemoryTiff mem;
    const std::vector<uint8_t> wire = encodeRows(mem, pixels, kWidth, 1);
    ASSERT_FALSE(wire.empty());

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> raw = wire; /* caller-owned raw bytes */
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadFromUserBuffer(
                  r, 0, raw.data(), static_cast<tmsize_t>(raw.size()),
                  out.data(), static_cast<tmsize_t>(out.size())),
              1);
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(PackBits, WriteFaultFailsEncodedStrip)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 1, 1);
    std::vector<uint8_t> pixels = {1, 2, 3, 4, 5, 6, 7, 8};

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

TEST_F(PackBits, TinyUserRawBufferIsRejectedCleanly)
{
    /* A caller-supplied 4-byte raw buffer cannot hold a carried
     * literal plus the next unit; the encoder refuses rather than
     * writing past the end (see the check in PackBitsEncode). */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 6, 1, 1);
    static uint8_t rawBuffer[4];
    ASSERT_EQ(TIFFWriteBufferSetup(w, rawBuffer, sizeof(rawBuffer)), 1);

    std::vector<uint8_t> pixels = {1, 2, 3, 4, 5, 6}; /* one long literal */
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("too small for PackBits encoding"));
    TIFFClose(w);
}

/* ported from test/test_packbits_small_write_buffer.c
 *
 * The PackBits encoder never writes past the end of a small raw data
 * buffer installed with TIFFWriteBufferSetup(), on either the scanline
 * path or the strip path.  For every buffer size from 1 to kSwbMaxBuf
 * the image is written into a buffer followed by a guard region.  The
 * write must either report an error, or succeed and read back identical
 * pixels.  The guard must stay untouched in both cases. */

namespace
{

constexpr uint32_t kSwbWidth = 64;
constexpr uint32_t kSwbHeight = 2;
constexpr size_t kSwbMaxBuf = 200;
/* Buffer sizes from here up must succeed and read back identically. */
constexpr size_t kSwbSafeMin = kSwbWidth + 3;
constexpr size_t kSwbGuard = 256;
constexpr uint8_t kSwbGuardByte = 0xA5;

/* Literal-heavy rows: a single long literal is what overflowed the
 * buffer. */
void swbFillImage(uint8_t *img)
{
    for (uint32_t y = 0; y < kSwbHeight; y++)
    {
        for (uint32_t x = 0; x < kSwbWidth; x++)
        {
            img[y * kSwbWidth + x] =
                (uint8_t)(x * 37u + y * 11u + (x * x) / 5u);
        }
    }
}

void swbTestSize(size_t size, bool stripMode)
{
    uint8_t img[kSwbWidth * kSwbHeight];
    uint8_t readback[kSwbWidth * kSwbHeight];
    swbFillImage(img);

    std::vector<uint8_t> buf(size + kSwbGuard);
    memset(buf.data() + size, kSwbGuardByte, kSwbGuard);

    MemoryTiff mem;
    ErrorCapture cap;
    bool wroteOk = true;
    {
        TIFF *tif = mem.open("w", cap.options());
        ASSERT_NE(tif, nullptr);
        setFields(tif, kSwbWidth, kSwbHeight, kSwbHeight);
        ASSERT_EQ(TIFFWriteBufferSetup(tif, buf.data(), (tmsize_t)size), 1)
            << "size " << size;
        if (stripMode)
        {
            wroteOk =
                TIFFWriteEncodedStrip(tif, 0, img, (tmsize_t)sizeof(img)) != -1;
        }
        else
        {
            for (uint32_t y = 0; y < kSwbHeight && wroteOk; y++)
            {
                wroteOk = TIFFWriteScanline(
                              tif, img + static_cast<size_t>(y) * kSwbWidth, y,
                              0) == 1;
            }
        }
        TIFFClose(tif);
    }

    for (size_t i = 0; i < kSwbGuard; i++)
    {
        ASSERT_EQ(buf[size + i], kSwbGuardByte)
            << "size " << size << (stripMode ? " (strip)" : " (scanline)")
            << ": write past the end of the raw buffer";
    }

    if (!wroteOk)
    {
        ASSERT_LT(size, kSwbSafeMin)
            << "size " << size << (stripMode ? " (strip)" : " (scanline)")
            << ": write refused, but this size must succeed";
        return; /* refused with an error below the safe size: acceptable */
    }

    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    if (stripMode)
    {
        ASSERT_NE(
            TIFFReadEncodedStrip(tif, 0, readback, (tmsize_t)sizeof(readback)),
            -1)
            << "size " << size
            << " (strip): reported success but cannot be read";
    }
    else
    {
        for (uint32_t y = 0; y < kSwbHeight; y++)
        {
            ASSERT_EQ(
                TIFFReadScanline(
                    tif, readback + static_cast<size_t>(y) * kSwbWidth, y, 0),
                1)
                << "size " << size << " (scanline): reported success but row "
                << y << " cannot be read";
        }
    }
    TIFFClose(tif);
    ASSERT_EQ(memcmp(readback, img, sizeof(img)), 0)
        << "size " << size << (stripMode ? " (strip)" : " (scanline)")
        << ": reported success but the data differ";
}

} // namespace

TEST_F(PackBits, SmallWriteBufferNeverOverflowsOnScanlines)
{
    for (size_t size = 1; size <= kSwbMaxBuf; size++)
    {
        ASSERT_NO_FATAL_FAILURE(swbTestSize(size, false)) << size;
    }
}

TEST_F(PackBits, SmallWriteBufferNeverOverflowsOnStrips)
{
    for (size_t size = 1; size <= kSwbMaxBuf; size++)
    {
        ASSERT_NO_FATAL_FAILURE(swbTestSize(size, true)) << size;
    }
}
