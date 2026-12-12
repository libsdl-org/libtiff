/*
 * Black-box tests of the LZMA2 codec (tif_lzma.c) through the public
 * API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  The encoder wraps each strip in an .xz container
 * (lzma_stream_encoder) holding a delta filter followed by LZMA2, with
 * no integrity check; the compressed bytes liblzma produces may change
 * between liblzma releases, so no test pins encoder output bytes.
 * Error-path assertions pin only libtiff's own module names and message
 * prefixes, plus lzma_ret descriptions from the codec's own strerror
 * table in tif_lzma.c (libtiff formats the code itself and never passes
 * liblzma-generated text through).
 *
 * Deterministic decoder input is hand-built: an .xz stream of LZMA2
 * uncompressed chunks, whose bytes are fixed by the xz file format
 * specification and decode identically under every liblzma.  The
 * decoder is the generic .xz stream decoder, so the hand-built streams
 * can use a plain LZMA2 filter chain without the delta filter the
 * encoder adds.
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
class Lzma : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LZMA))
        {
            GTEST_SKIP() << "LZMA codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale LZMA image.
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZMA), 1);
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

// CRC-32 (IEEE, reflected), as used by the xz container headers.
uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
        {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

void append32le(std::vector<uint8_t> &out, uint32_t v)
{
    for (int i = 0; i < 4; i++)
    {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

// xz variable-length integer: 7 bits per byte, high bit continues.
void appendVli(std::vector<uint8_t> &out, uint64_t v)
{
    while (v >= 0x80)
    {
        out.push_back(static_cast<uint8_t>(v & 0x7F) | 0x80);
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

/*
 * Wrap `payload` (non-empty) in an .xz stream of LZMA2 uncompressed
 * chunks: stream header (check type none), one block with a plain LZMA2
 * filter chain, index and stream footer.  Every byte is fixed by the xz
 * file format specification, so the stream decodes to exactly `payload`
 * under any liblzma.
 */
std::vector<uint8_t> xzStored(const std::vector<uint8_t> &payload)
{
    /* Stream header: magic, flags {0x00, check id 0x00 = none}, CRC-32
     * of the two flag bytes. */
    std::vector<uint8_t> out = {0xFD, '7', 'z', 'X', 'Z', 0x00, 0x00, 0x00};
    append32le(out, crc32(&out[6], 2));

    /* Block header, 12 bytes: encoded size (0x02 -> (2+1)*4), flags
     * (one filter, no size fields), filter id 0x21 (LZMA2), one
     * property byte (0x00 -> 4 KiB dictionary), padding, CRC-32. */
    std::vector<uint8_t> block = {0x02, 0x00, 0x21, 0x01,
                                  0x00, 0x00, 0x00, 0x00};
    append32le(block, crc32(block.data(), block.size()));

    /* LZMA2 chunks: control 0x01 (uncompressed, dictionary reset),
     * 16-bit big-endian size-1, raw bytes; 0x00 ends the block data.
     * The block is sized first and then filled, because growing it with
     * range inserts gives GCC 13 -O3 false -Wstringop-overflow warnings. */
    const size_t maxChunk = size_t{1} << 16;
    const size_t chunks = (payload.size() + maxChunk - 1) / maxChunk;
    size_t at = block.size();
    block.resize(at + (3 * chunks) + payload.size() + 1);
    for (size_t pos = 0; pos < payload.size(); pos += maxChunk)
    {
        const size_t n = std::min(payload.size() - pos, maxChunk);
        block[at++] = 0x01;
        block[at++] = static_cast<uint8_t>((n - 1) >> 8);
        block[at++] = static_cast<uint8_t>((n - 1) & 0xFF);
        std::copy_n(payload.data() + pos, n, block.data() + at);
        at += n;
    }
    block[at] = 0x00;

    /* The index records the block's size (header plus data, no check
     * here) before its padding. */
    const uint64_t unpaddedSize = block.size();
    while (block.size() % 4)
    {
        block.push_back(0x00);
    }
    out.insert(out.end(), block.begin(), block.end());

    /* Index: indicator, record count, {unpadded size, uncompressed
     * size}, padding to a multiple of four, CRC-32. */
    std::vector<uint8_t> index = {0x00};
    appendVli(index, 1);
    appendVli(index, unpaddedSize);
    appendVli(index, payload.size());
    while (index.size() % 4)
    {
        index.push_back(0x00);
    }
    append32le(index, crc32(index.data(), index.size()));

    /* Stream footer: CRC-32 of backward size and flags, backward size
     * ((index size / 4) - 1), the stream flags again, magic "YZ". */
    std::vector<uint8_t> tail;
    append32le(tail, static_cast<uint32_t>(index.size() / 4 - 1));
    tail.push_back(0x00);
    tail.push_back(0x00);
    out.insert(out.end(), index.begin(), index.end());
    append32le(out, crc32(tail.data(), tail.size()));
    out.insert(out.end(), tail.begin(), tail.end());
    out.push_back('Y');
    out.push_back('Z');
    return out;
}

// Build a one-IFD LZMA file around a hand-assembled strip.
void buildLzmaFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip,
                   uint32_t byteCount)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LZMA}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {byteCount}),
    });
    mem.data() = raw.bytes();
}

void buildLzmaFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    buildLzmaFile(mem, strip, width, length, rowsPerStrip,
                  static_cast<uint32_t>(strip.size()));
}

// Write `pixels` as a single-strip image and close the file.
void writeLzmaImage(MemoryTiff &mem, const std::vector<uint8_t> &pixels,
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

// Round-trip `pixels` as a single strip through the open write handle's
// file and expect them back unchanged.
void expectRoundTrip(MemoryTiff &mem, TIFF *w,
                     const std::vector<uint8_t> &pixels)
{
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

} // namespace

TEST_F(Lzma, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_LZMA);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "LZMA");
}

TEST_F(Lzma, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* The anti-decompression-bomb heuristic for LZMA2 streams. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 7000u);
    TIFFClose(tif);
}

TEST_F(Lzma, PresetDefaultSetGetAndRoundTrips)
{
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    {
        MemoryTiff mem;
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        int preset = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_LZMAPRESET, &preset), 1);
        EXPECT_EQ(preset, 6); /* LZMA_PRESET_DEFAULT */
        TIFFClose(w);
    }

    /* The whole level range encodes and decodes.  Level 9 uses a 64 MiB
     * dictionary, so the image is kept tiny. */
    for (int level : {1, 9})
    {
        SCOPED_TRACE(level);
        MemoryTiff mem;
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_LZMAPRESET, level), 1);
        int preset = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_LZMAPRESET, &preset), 1);
        EXPECT_EQ(preset, level);
        expectRoundTrip(mem, w, pixels);
    }
}

TEST_F(Lzma, OutOfRangePresetsAreRejectedAndExtremeAccepted)
{
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    /* Regression test for #1024: level 10 exceeds the maximum level 9,
     * so lzma_lzma_preset() rejects it.  TIFFSetField() reports the error
     * and fails, and the previous preset stays in effect.  An unknown flag
     * bit is rejected the same way. */
    {
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("wl", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_LZMAPRESET, 3), 1);
        EXPECT_EQ(TIFFSetField(w, TIFFTAG_LZMAPRESET, 10), 0);
        ASSERT_EQ(capture.errors().size(), 1u);
        EXPECT_TRUE(isDiag(capture.errors()[0], "LZMAVSetField",
                           {"Invalid LZMA2 preset", "10"}));
        EXPECT_EQ(TIFFSetField(w, TIFFTAG_LZMAPRESET, 0x40000003), 0);
        EXPECT_EQ(capture.errors().size(), 2u);
        int preset = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_LZMAPRESET, &preset), 1);
        EXPECT_EQ(preset, 3);
        EXPECT_TRUE(capture.warnings().empty());
        expectRoundTrip(mem, w, pixels);
        EXPECT_EQ(capture.errors().size(), 2u);
    }

    /* The liblzma extreme flag (LZMA_PRESET_EXTREME, 1u << 31) can be
     * ORed into the preset; as the tag is an int it arrives negative. */
    {
        MemoryTiff mem;
        const int extreme1 = static_cast<int>(0x80000001u);
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_LZMAPRESET, extreme1), 1);
        int preset = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_LZMAPRESET, &preset), 1);
        EXPECT_EQ(preset, extreme1);
        expectRoundTrip(mem, w, pixels);
    }
}

namespace
{

struct Format
{
    const char *name;
    const char *mode;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class LzmaFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LZMA))
        {
            GTEST_SKIP() << "LZMA codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, LzmaFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(LzmaFormat, MultiStripRoundTrip)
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
    EXPECT_EQ(compression, COMPRESSION_LZMA);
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

TEST_F(Lzma, SixteenBitSamplesRoundTripBothOrders)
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

TEST_F(Lzma, HorizontalPredictorRoundTrip)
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

TEST_F(Lzma, HandBuiltXzStreamDecodesExactly)
{
    /* A hand-built .xz stream of LZMA2 uncompressed chunks decodes to
     * exactly the payload bytes. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    buildLzmaFile(mem, xzStored(pixels), kWidth, kLength, kLength);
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

TEST_F(Lzma, GarbageStreamFailsAndZeroFills)
{
    /* Bytes that are not an .xz stream: the read fails, LZMADecode
     * diagnoses the lzma_ret code with the codec's own description
     * ("file format not recognized" is libtiff's string, not
     * liblzma's), and the whole output buffer is zeroed, not stale. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                          0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

    MemoryTiff mem;
    buildLzmaFile(mem, garbage, kWidth, kLength, kLength);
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
    ASSERT_GE(capture.errors().size(), 2u);
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "LZMADecode",
               {"Decoding error at scanline", "file format not recognized"}));
    /* The decode loop then reports the undecoded remainder as well. */
    EXPECT_TRUE(isDiag(capture.errors()[1], "LZMADecode",
                       {"Not enough data at scanline"}));
    TIFFClose(r);
}

TEST_F(Lzma, TruncatedStreamFailsAndZeroFills)
{
    /* A valid stream cut off inside the 12-byte stream header: nothing
     * can be decoded, the read fails and the buffer is zeroed.  The
     * lzma_ret description embedded in the message is liblzma-version
     * dependent (LZMA_BUF_ERROR today), so only the stable prefix is
     * pinned. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    std::vector<uint8_t> wire =
        xzStored(patternPixels(static_cast<size_t>(kWidth) * kLength));
    wire.resize(8);

    MemoryTiff mem;
    buildLzmaFile(mem, wire, kWidth, kLength, kLength);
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
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZMADecode",
                       {"Decoding error at scanline"}));
    TIFFClose(r);
}

TEST_F(Lzma, ShortStreamKeepsPrefixAndZeroFillsRemainder)
{
    /* A complete, valid stream holding one row in a file that declares
     * two: the decoded prefix is kept, the remainder is zeroed, and
     * the shortfall is diagnosed. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> row = patternPixels(kWidth);

    MemoryTiff mem;
    buildLzmaFile(mem, xzStored(row), kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_EQ(std::memcmp(out.data(), row.data(), row.size()), 0);
    for (size_t i = row.size(); i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZMADecode",
                       {"Not enough data at scanline"}));
    TIFFClose(r);
}

TEST_F(Lzma, ZeroByteCountStripFailsToRead)
{
    /* A zero strip byte count is rejected before the codec runs, so
     * the output buffer is not touched. */
    MemoryTiff mem;
    buildLzmaFile(mem, {}, 8, 1, 1, 0);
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

TEST_F(Lzma, ScanlineReadsFromMultiRowStrip)
{
    /* Scanline reads decode one row of the strip's stream at a time. */
    constexpr uint32_t kWidth = 17;
    constexpr uint32_t kLength = 5;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeLzmaImage(mem, pixels, kWidth, kLength);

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

TEST_F(Lzma, ScanlineFailureIsStickyWithinStrip)
{
    /* A one-row stream in a three-row strip: row 0 decodes, row 1 runs
     * out of data, and row 2 is refused outright with a "previous
     * error" diagnostic rather than decoding garbage. */
    constexpr uint32_t kWidth = 4;
    constexpr uint32_t kLength = 3;
    const std::vector<uint8_t> row0 = patternPixels(kWidth);

    MemoryTiff mem;
    buildLzmaFile(mem, xzStored(row0), kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> row(kWidth, 0xAA);
    ASSERT_EQ(TIFFReadScanline(r, row.data(), 0, 0), 1);
    EXPECT_EQ(std::memcmp(row.data(), row0.data(), kWidth), 0);

    EXPECT_EQ(TIFFReadScanline(r, row.data(), 1, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "LZMADecode",
                       {"Not enough data at scanline"}));
    for (uint8_t byte : row)
    {
        EXPECT_EQ(byte, 0);
    }

    const size_t errorsAfterFirst = capture.errors().size();
    EXPECT_EQ(TIFFReadScanline(r, row.data(), 2, 0), -1);
    ASSERT_GT(capture.errors().size(), errorsAfterFirst);
    EXPECT_TRUE(capture.errorsContain("previous error"));
    TIFFClose(r);
}

TEST_F(Lzma, PartialEncodedStripReadReturnsPrefix)
{
    /* TIFFReadEncodedStrip with a buffer smaller than the decoded
     * strip returns just that many bytes. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeLzmaImage(mem, pixels, kWidth, kLength);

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

TEST_F(Lzma, WriteFaultFailsEncodedStrip)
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

TEST_F(Lzma, ReadFaultFailsEncodedStrip)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeLzmaImage(mem, pixels, kWidth, kLength);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failReadsAfter(0);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    /* The failure is not sticky: once reads succeed again the strip
     * loads and decodes. */
    mem.resetFaults();
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}
