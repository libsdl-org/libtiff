/*
 * Black-box tests of the LZW codec (tif_lzw.c) through the public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  Round-trips cover the strip, scanline and tile paths,
 * the code-width transitions and table resets, and the decode->encode
 * transition of update mode.  Decoder robustness is tested with
 * hand-assembled LZW code streams (RawTiff plus a small bit writer),
 * which the library's writer could not produce.  Where behaviour is
 * surprising it is recorded with a comment rather than asserting what
 * might be preferable.
 *
 * Format assumptions for the hand-assembled streams (TIFF 6.0 LZW):
 * codes are written most-significant-bit first, starting at 9 bits and
 * growing to at most 12; code 256 (CODE_CLEAR) resets the string table,
 * code 257 (CODE_EOI) ends the strip, and 258 is the first dynamically
 * assigned code.  Files written by pre-5.0 libtiff instead pack codes
 * least-significant-bit first; LZWPreDecode detects them by a strip
 * whose first byte is 0 and whose second byte has bit 0 set (the split
 * of an initial CODE_CLEAR in that bit order).
 */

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

constexpr unsigned kClear = 256;
constexpr unsigned kEoi = 257;

// Every test skips when the codec is not compiled in.
class Lzw : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
        {
            GTEST_SKIP() << "LZW codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale LZW image.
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

/*
 * Clean-room writer for TIFF LZW code streams: each code's bits are
 * appended most-significant-bit first, and the final partial byte is
 * padded with zero bits, as LZWPostEncode does.
 */
class MsbCodeWriter
{
  public:
    void putCode(unsigned code, int width)
    {
        acc_ = (acc_ << width) | code;
        bits_ += width;
        while (bits_ >= 8)
        {
            bytes_.push_back(
                static_cast<uint8_t>((acc_ >> (bits_ - 8)) & 0xFF));
            bits_ -= 8;
        }
    }

    std::vector<uint8_t> finish()
    {
        if (bits_ > 0)
        {
            bytes_.push_back(
                static_cast<uint8_t>((acc_ << (8 - bits_)) & 0xFF));
        }
        bits_ = 0;
        return bytes_;
    }

  private:
    std::vector<uint8_t> bytes_;
    uint64_t acc_ = 0;
    int bits_ = 0;
};

/* The same, least-significant-bit first: the pre-5.0 libtiff bit order. */
class LsbCodeWriter
{
  public:
    void putCode(unsigned code, int width)
    {
        acc_ |= static_cast<uint64_t>(code) << bits_;
        bits_ += width;
        while (bits_ >= 8)
        {
            bytes_.push_back(static_cast<uint8_t>(acc_ & 0xFF));
            acc_ >>= 8;
            bits_ -= 8;
        }
    }

    std::vector<uint8_t> finish()
    {
        if (bits_ > 0)
        {
            bytes_.push_back(static_cast<uint8_t>(acc_ & 0xFF));
        }
        bits_ = 0;
        return bytes_;
    }

  private:
    std::vector<uint8_t> bytes_;
    uint64_t acc_ = 0;
    int bits_ = 0;
};

// Build a one-IFD LZW file around a hand-assembled strip.
void buildLzwFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                  uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LZW}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    });
    mem.data() = raw.bytes();
}

// Write `pixels` as a single-strip image and read it back.
void roundTripSingleStrip(const std::vector<uint8_t> &pixels, uint32_t width,
                          uint32_t length)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, width, length, length);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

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

} // namespace

TEST_F(Lzw, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_LZW);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "LZW");
}

TEST_F(Lzw, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* The anti-decompression-bomb heuristic for LZW
     * (LZWGetMaxCompressionRatio). */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 1400u);
    TIFFClose(tif);
}

namespace
{

struct Format
{
    const char *name;
    const char *mode;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class LzwFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
        {
            GTEST_SKIP() << "LZW codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, LzwFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(LzwFormat, MultiStripRoundTrip)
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

TEST_F(Lzw, SixteenBitBigEndianRoundTrip)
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

TEST_F(Lzw, TiledRoundTripWithPartialEdgeTile)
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
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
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

TEST_F(Lzw, IncompressibleStripExercisesAllCodeWidths)
{
    /* 64 KiB of xorshift32 bytes: nearly every prefix+byte pair is new,
     * so the encoder adds a table entry per emitted code, walks the code
     * width from 9 through 12 bits, fills the table (entry 4093) and
     * emits CODE_CLEAR several times over the strip; the decoder tracks
     * the same transitions.  The assertion is a bit-exact round-trip. */
    constexpr uint32_t kDim = 256;
    std::vector<uint8_t> pixels(static_cast<size_t>(kDim) * kDim);
    uint32_t x = 0x12345678;
    for (auto &p : pixels)
    {
        /* The left shifts discard high bits by design; doing it
         * explicitly keeps static analysers from reporting an overflow. */
        x ^= static_cast<uint32_t>(uint64_t{x} << 13);
        x ^= x >> 17;
        x ^= static_cast<uint32_t>(uint64_t{x} << 5);
        p = static_cast<uint8_t>(x);
    }
    roundTripSingleStrip(pixels, kDim, kDim);
}

TEST_F(Lzw, CompressibleStripRoundTripsAndShrinks)
{
    /* The other extreme: 64 KiB of 1 KiB runs compresses to a small
     * fraction of the input (repeated codes grow the matched string
     * exponentially within a run). */
    constexpr uint32_t kDim = 256;
    std::vector<uint8_t> pixels(static_cast<size_t>(kDim) * kDim);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i / 1024);
    }
    roundTripSingleStrip(pixels, kDim, kDim);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kDim, kDim, kDim);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    const tmsize_t rawSize = TIFFRawStripSize(r, 0);
    EXPECT_GT(rawSize, 0);
    EXPECT_LT(rawSize, static_cast<tmsize_t>(pixels.size() / 4));
    TIFFClose(r);
}

TEST_F(Lzw, ScanlineSkipAheadIsRejected)
{
    /* LZW supports no random access within a strip: skipping a row
     * forward fails, while restarting from row 0 succeeds. */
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
    /* The seek is refused by _TIFFNoSeek, which reports under the file
     * name rather than a module name. */
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "_TIFFNoSeek",
                       {"memory.tif", "does not support random access"}));
    /* Restarting the strip from row 0 still works... */
    ASSERT_EQ(TIFFReadScanline(r, row, 0, 0), 1);
    EXPECT_EQ(row[0], 0);
    /* ...and sequential reading reaches the skipped row. */
    ASSERT_EQ(TIFFReadScanline(r, row, 1, 0), 1);
    ASSERT_EQ(TIFFReadScanline(r, row, 2, 0), 1);
    EXPECT_EQ(row[0], 2 * kWidth);
    TIFFClose(r);
}

TEST_F(Lzw, HandAssembledStreamDecodes)
{
    /* CLEAR, three literal codes, EOI: decodes to "ABC".  This
     * validates the MSB-first bit writer the corruption tests below
     * rely on. */
    MsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode('A', 9);
    codes.putCode('B', 9);
    codes.putCode('C', 9);
    codes.putCode(kEoi, 9);

    MemoryTiff mem;
    buildLzwFile(mem, codes.finish(), 3, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[3] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, 3), 3);
    EXPECT_EQ(std::memcmp(out, "ABC", 3), 0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(Lzw, CodeBeyondNextFreeEntryFails)
{
    /* After CLEAR and one literal the next free table entry is 258; a
     * code above it cannot have been defined yet.  LZWDecode reports
     * the error_code diagnostic under the file name, not a module
     * name (TIFFErrorExtR is passed tif->tif_name). */
    MsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode('A', 9);
    codes.putCode(300, 9);
    codes.putCode(kEoi, 9);

    MemoryTiff mem;
    buildLzwFile(mem, codes.finish(), 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    /* Output decoded before the bad code is kept; the rest is zeroed. */
    EXPECT_EQ(out[0], 'A');
    EXPECT_EQ(out[1], 0);
    EXPECT_EQ(out[2], 0);
    EXPECT_EQ(out[3], 0);
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZWDecode",
                       {"memory.tif", "code not yet in table"}));
    TIFFClose(tif);
}

TEST_F(Lzw, EoiAfterClearZeroFillsAndFails)
{
    /* EOI directly after CLEAR with four bytes of output still owed:
     * the decoder stops at EOI, zero-fills the remainder and reports
     * how short the scanline is. */
    MsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode(kEoi, 9);

    MemoryTiff mem;
    buildLzwFile(mem, codes.finish(), 4, 1, 1);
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
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZWDecode",
                       {"Not enough data", "short 4 bytes"}));
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(Lzw, TruncationWithoutEoiFails)
{
    /* The stream ends mid-strip with no EOI: decoding stops when the
     * bits run out, zero-fills the remainder and fails.  A second
     * TIFFReadEncodedStrip refills the strip and re-runs LZWPreDecode,
     * which clears the sticky read_error flag, so the original
     * diagnostic repeats rather than the "previous error" one. */
    MsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode('A', 9);

    MemoryTiff mem;
    buildLzwFile(mem, codes.finish(), 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    EXPECT_EQ(out[0], 'A'); /* decoded before truncation */
    EXPECT_EQ(out[1], 0);
    EXPECT_EQ(out[2], 0);
    EXPECT_EQ(out[3], 0);
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "LZWDecode", {"not terminated with EOI"}));

    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    ASSERT_EQ(capture.errors().size(), 2u);
    EXPECT_TRUE(
        isDiag(capture.errors()[1], "LZWDecode", {"not terminated with EOI"}));
    TIFFClose(tif);
}

TEST_F(Lzw, DecodeErrorIsStickyWithinStrip)
{
    /* Scanline reads within one strip do not re-run LZWPreDecode, so
     * after a failed row the read_error flag makes the next row fail
     * with a distinct "previous error" diagnostic.  Restarting from
     * row 0 re-runs LZWPreDecode and reproduces the original error. */
    MsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode('A', 9); /* row 0 needs 2 bytes; stream then ends */

    MemoryTiff mem;
    buildLzwFile(mem, codes.finish(), 2, 2, 2);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t row[2];
    EXPECT_EQ(TIFFReadScanline(tif, row, 0, 0), -1);
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "LZWDecode", {"not terminated with EOI"}));

    EXPECT_EQ(TIFFReadScanline(tif, row, 1, 0), -1);
    ASSERT_EQ(capture.errors().size(), 2u);
    EXPECT_TRUE(isDiag(capture.errors()[1], "LZWDecode",
                       {"cannot be read due to previous error"}));

    EXPECT_EQ(TIFFReadScanline(tif, row, 0, 0), -1);
    ASSERT_EQ(capture.errors().size(), 3u);
    EXPECT_TRUE(
        isDiag(capture.errors()[2], "LZWDecode", {"not terminated with EOI"}));
    TIFFClose(tif);
}

TEST_F(Lzw, OldStyleLsbStreamDecodesWithWarning)
{
    /* Codes packed least-significant-bit first, as written by pre-5.0
     * libtiff.  An initial CODE_CLEAR in that order yields first bytes
     * 0x00 and an odd second byte, which is what LZWPreDecode detects;
     * decoding then goes through LZWDecodeCompat and succeeds. */
    LsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode('A', 9);
    codes.putCode('B', 9);
    codes.putCode(kEoi, 9);
    const std::vector<uint8_t> strip = codes.finish();
    ASSERT_EQ(strip[0], 0x00);
    ASSERT_EQ(strip[1] & 0x1, 0x1);

    MemoryTiff mem;
    buildLzwFile(mem, strip, 2, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), 2);
    EXPECT_EQ(out[0], 'A');
    EXPECT_EQ(out[1], 'B');
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(
        isDiag(capture.warnings()[0], "LZWPreDecode", {"Old-style LZW"}));
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Lzw, OldStyleCodeAfterClearOutsideTableFails)
{
    /* In an old-style (LSB-first) stream, a code above CODE_CLEAR right
     * after a clear refers to a table entry that cannot exist yet.
     * LZWDecodeCompat reports it under its own name, with the file name
     * at the start of the message. */
    LsbCodeWriter codes;
    codes.putCode(kClear, 9);
    codes.putCode(300, 9);
    codes.putCode(kEoi, 9);
    const std::vector<uint8_t> strip = codes.finish();

    MemoryTiff mem;
    buildLzwFile(mem, strip, 2, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2] = {0xEE, 0xEE};
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZWDecodeCompat",
                       {"memory.tif", "Corrupted LZW table at scanline 0"}));
    TIFFClose(tif);
}

TEST_F(Lzw, UpdateModeRewritesStripAfterDecode)
{
    /* Open "r+", decode strip 0, then re-encode it with new data on
     * the same handle: the decode->encode transition on one TIFF*. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    std::vector<uint8_t> before(static_cast<size_t>(kWidth) * kLength);
    std::vector<uint8_t> after(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < before.size(); i++)
    {
        before[i] = static_cast<uint8_t>(i);
        after[i] = static_cast<uint8_t>(0xF0 - i);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, before.data(),
                                    static_cast<tmsize_t>(before.size())),
              static_cast<tmsize_t>(before.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *u = mem.open("r+", capture.options());
    ASSERT_NE(u, nullptr);
    std::vector<uint8_t> out(before.size());
    ASSERT_EQ(TIFFReadEncodedStrip(u, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, before);
    ASSERT_EQ(TIFFWriteEncodedStrip(u, 0, after.data(),
                                    static_cast<tmsize_t>(after.size())),
              static_cast<tmsize_t>(after.size()));
    TIFFClose(u);
    EXPECT_TRUE(capture.errors().empty());

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, after);
    TIFFClose(r);
}

TEST_F(Lzw, WriteFaultFailsEncodedStrip)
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
