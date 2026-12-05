/*
 * Black-box tests of the ThunderScan codec (tif_thunder.c) through the
 * public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  ThunderScan is a decode-only codec for 4-bit samples;
 * every input file is hand-assembled with RawTiff and the expected
 * pixel nibbles are computed by hand from the bitstream rules below.
 * Where behaviour is surprising it is recorded with a comment rather
 * than asserting what might be preferable.
 *
 * The bitstream (from ThunderDecode): each code byte carries a 2-bit
 * opcode in its top two bits.
 *   0x00 RUN         replicate the last decoded pixel n times, where n
 *                    is the low 6 bits (n == 0 is a no-op).
 *   0x40 2BITDELTAS  three 2-bit delta slots in bits 5-4, 3-2, 1-0;
 *                    deltas {0, +1, skip, -1}, slot value 2 emits no
 *                    pixel (the skip code).
 *   0x80 3BITDELTAS  two 3-bit delta slots in bits 5-3 and 2-0;
 *                    deltas {0, +1, +2, +3, skip, -3, -2, -1}, slot
 *                    value 4 emits no pixel.
 *   0xC0 RAW         one literal pixel in the low 4 bits.
 * Delta arithmetic is modulo 16 (the new pixel is masked with 0xf),
 * and the last-pixel state starts at 0 for each row.  Output pixels
 * are packed two per byte, high nibble first (SETPIXEL).
 */

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"
#include <memory>

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

namespace
{

// Every test skips when the codec is not compiled in.
class Thunder : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_THUNDERSCAN))
        {
            GTEST_SKIP() << "ThunderScan codec not configured";
        }
    }
};

// Build a one-IFD ThunderScan file around a hand-assembled strip.
// bitsPerSample is a parameter so that the decoder's rejection of
// anything other than 4 can be exercised.
void buildThunderFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                      uint32_t width, uint32_t length, uint32_t rowsPerStrip,
                      uint16_t bitsPerSample = 4)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {bitsPerSample}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_THUNDERSCAN}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    });
    mem.data() = raw.bytes();
}

// Decode strip 0 of a built file and expect exactly `expected`; the
// output buffer is pre-filled with 0xAA so untouched bytes show up.
void expectDecode(MemoryTiff &mem, const std::vector<uint8_t> &expected)
{
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(expected.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, expected);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

} // namespace

TEST_F(Thunder, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_THUNDERSCAN);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "ThunderScan");
}

TEST_F(Thunder, EncodingIsNotImplemented)
{
    /* TIFFInitThunderScan installs only decode methods, so a write
     * falls through to the library's _TIFFNoRowEncode stub.  That stub
     * reports through tif->tif_name rather than a function name, so
     * the diagnostic module is the file name.  TIFFWriteScanline
     * forwards the stub's -1 (not 0; scanline error returns are
     * inconsistent across the library, see issue #1004). */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 4), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_THUNDERSCAN),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1), 1);

    uint8_t row[2] = {0x12, 0x34};
    EXPECT_EQ(TIFFWriteScanline(tif, row, 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "memory.tif",
                       {"ThunderScan", "encoding is not implemented"}));
    TIFFClose(tif);
}

TEST_F(Thunder, DecodesRawNibblesAtEvenWidth)
{
    /* Four RAW codes; pixels pack two per byte, high nibble first. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC1, 0xC5, 0xC9, 0xCF}, 4, 1, 1);
    expectDecode(mem, {0x15, 0x9F}); /* pixels 1,5,9,15 */
}

TEST_F(Thunder, OddWidthLeavesZeroPaddingNibble)
{
    /* At odd width the final pixel lands in a high nibble; SETPIXEL
     * writes the whole byte (lastpixel << 4), so the padding nibble is
     * zero, not stale buffer contents. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC1, 0xC5, 0xC9}, 3, 1, 1);
    expectDecode(mem, {0x15, 0x90}); /* pixels 1,5,9 + zero pad */
}

TEST_F(Thunder, RunsReplicateTheLastPixel)
{
    /* RAW 3, run of 2 (starting at an odd pixel index), RAW 7, run of
     * 2 (starting at an even index) to exactly the row end.  A run
     * repeats the most recently decoded pixel; it has no value of its
     * own. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC3, 0x02, 0xC7, 0x02}, 6, 1, 1);
    expectDecode(mem, {0x33, 0x37, 0x77}); /* pixels 3,3,3,7,7,7 */
}

TEST_F(Thunder, OddLengthRunTrimsTheTrailingNibble)
{
    /* RAW 9 then a run of 4 ending exactly at an odd row end: the run
     * writes whole bytes and then masks the surplus low nibble back to
     * zero (the n == -1 case in ThunderDecode), so the padding nibble
     * is zero here too. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC9, 0x04}, 5, 1, 1);
    expectDecode(mem, {0x99, 0x99, 0x90}); /* pixels 9,9,9,9,9 */
}

TEST_F(Thunder, OverlongRunFailsAsTooMuchData)
{
    /* RAW 1 then a run of 63 into a 4-pixel row.  The run is not
     * clamped: ThunderDecode counts the whole run, stops, and reports
     * "Too much data"; the strip read fails and the entire row comes
     * back zero-filled (ThunderDecodeRow clears the row on failure),
     * including the pixels decoded before the bad run. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC1, 0x3F}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), -1);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[1], 0);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ThunderDecode",
                       {"Too much", "data at scanline"}));
    TIFFClose(tif);
}

TEST_F(Thunder, TwoBitDeltasApplyTableAndSkip)
{
    /* RAW 8, then 0x5B = deltas (+1, skip, -1), then 0x4A = deltas
     * (0, skip, skip).  The slot value 2 (DELTA2_SKIP) emits nothing;
     * the other slots map through {0, +1, ., -1}. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC8, 0x5B, 0x4A}, 4, 1, 1);
    expectDecode(mem, {0x89, 0x88}); /* pixels 8,9,8,8 */
}

TEST_F(Thunder, ThreeBitDeltasApplyTableAndSkip)
{
    /* RAW 5, then 3-bit delta pairs: 0x8A = (+1, +2), 0x9F = (+3, -1),
     * 0xAE = (-3, -2), 0x84 = (0, skip).  The slot value 4
     * (DELTA3_SKIP) emits nothing; the others map through
     * {0, +1, +2, +3, ., -3, -2, -1}. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC5, 0x8A, 0x9F, 0xAE, 0x84}, 8, 1, 1);
    expectDecode(mem, {0x56, 0x8B, 0xA7, 0x55});
    /* pixels 5, 6, 8, 11, 10, 7, 5, 5 */
}

TEST_F(Thunder, DeltaArithmeticWrapsModulo16)
{
    /* The last-pixel state starts at 0, so a leading 2-bit -1 delta
     * (0x7A, other slots skipped) wraps to 15; a further +1 (0x5A)
     * wraps 15 back to 0; a 3-bit -3 (0xAC) wraps 0 to 13.  Deltas are
     * applied modulo 16 with no saturation or diagnostic. */
    MemoryTiff mem;
    buildThunderFile(mem, {0x7A, 0x5A, 0xAC}, 3, 1, 1);
    expectDecode(mem, {0xF0, 0xD0}); /* pixels 15,0,13 */
}

TEST_F(Thunder, LastPixelResetsPerRow)
{
    /* Two rows in one strip: row 0 is RAW 5 plus a run of 1; row 1 is
     * only a run of 2.  ThunderDecode starts each row with a last
     * pixel of 0, so row 1 decodes to zeros; were the row-0 state
     * carried over, it would decode to 5s. */
    MemoryTiff mem;
    buildThunderFile(mem,
                     {0xC5, 0x01, /* row 0: pixels 5,5 */
                      0x02},      /* row 1: run with reset state */
                     2, 2, 2);
    expectDecode(mem, {0x55, 0x00});
}

TEST_F(Thunder, TruncatedStreamFailsAsNotEnoughDataAndZeroFills)
{
    /* A strip holding one RAW pixel for a 4-pixel row: the decoder
     * runs out of input, reports "Not enough data", and the row comes
     * back zero-filled (the decoded pixel included). */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC1}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), -1);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[1], 0);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ThunderDecode",
                       {"Not enough", "data at scanline"}));
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(Thunder, WrongBitsPerSampleIsRejectedAtSetup)
{
    /* The decoder handles only 4-bit samples; an 8-bit IFD opens fine
     * but the first read fails in ThunderSetupDecode. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC1, 0xC5, 0xC9, 0xCF}, 4, 1, 1, 8);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[4];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out, 4), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ThunderSetupDecode",
                       {"Wrong bitspersample", "4bits per sample"}));
    TIFFClose(tif);
}

TEST_F(Thunder, MappedReadDecodesIdentically)
{
    /* The same stream decodes identically through a memory-mapped
     * handle ("rM"). */
    MemoryTiff mem;
    mem.enableMap(true);
    buildThunderFile(mem, {0xC1, 0xC5, 0xC9, 0xCF}, 4, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("rM", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[2] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, 2), 2);
    EXPECT_EQ(out[0], 0x15);
    EXPECT_EQ(out[1], 0x9F);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    EXPECT_GT(mem.mapCalls(), 0u);
}

TEST_F(Thunder, ReadFromUserBufferDecodesSuppliedBytes)
{
    /* TIFFReadFromUserBuffer() decodes caller-owned raw bytes through
     * the strip decode path. */
    MemoryTiff mem;
    buildThunderFile(mem, {0xC3, 0x02, 0xC7, 0x02}, 6, 1, 1);
    TIFF *tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> raw = {0xC3, 0x02, 0xC7, 0x02};
    std::vector<uint8_t> out(3, 0xAA);
    ASSERT_EQ(TIFFReadFromUserBuffer(
                  tif, 0, raw.data(), static_cast<tmsize_t>(raw.size()),
                  out.data(), static_cast<tmsize_t>(out.size())),
              1);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x33, 0x37, 0x77}));
    TIFFClose(tif);
}

/* ===================================================================== */
/* ported from test/thunder_decode.c                                     */
/*                                                                       */
/* The ThunderScan decoder never reports success over output bytes it    */
/* did not write, and never leaves the caller's buffer untouched when a  */
/* decode fails.  ThunderScan has no encoder, so the inputs are          */
/* assembled byte by byte (little-endian, one IFD).                      */
/* ===================================================================== */

namespace
{

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

constexpr uint8_t kThunderCanary = 0xA5;
constexpr int kThunderEntryCount = 10;
/* 8-byte header + 2-byte entry count + 10 * 12-byte entries + 4-byte
 * next-IFD offset is 134, so the strip cannot start before that. */
constexpr uint32_t kThunderStripArrayOffset = 136;
constexpr uint32_t kThunderStripCountArrayOffset = 148;
constexpr uint32_t kThunderStripOffset = 160;

void thunderPut16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void thunderPut32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void thunderEntry(uint8_t *p, uint16_t tag, uint16_t type, uint32_t count,
                  uint32_t value)
{
    thunderPut16(p, tag);
    thunderPut16(p + 2, type);
    thunderPut32(p + 4, count);
    thunderPut32(p + 8, value);
}

/* A little-endian ThunderScan file with caller-chosen geometry and a
 * caller-supplied raw strip payload. */
void writeThunderTiff(MemoryTiff &mem, uint32_t width, uint32_t length,
                      uint16_t samplesperpixel, uint32_t rowsperstrip,
                      const uint8_t *payload, uint32_t paylen,
                      uint16_t planarconfig, uint32_t nstrips)
{
    uint8_t header[kThunderStripOffset];
    uint8_t *e = header + 10;
    memset(header, 0, sizeof(header));
    header[0] = 'I';
    header[1] = 'I';
    thunderPut16(header + 2, 42);
    thunderPut32(header + 4, 8);
    thunderPut16(header + 8, kThunderEntryCount);

    thunderEntry(e + 0 * 12, TIFFTAG_IMAGEWIDTH, 4 /* LONG */, 1, width);
    thunderEntry(e + 1 * 12, TIFFTAG_IMAGELENGTH, 4, 1, length);
    thunderEntry(e + 2 * 12, TIFFTAG_BITSPERSAMPLE, 3 /* SHORT */, 1, 4);
    thunderEntry(e + 3 * 12, TIFFTAG_COMPRESSION, 3, 1,
                 COMPRESSION_THUNDERSCAN);
    thunderEntry(e + 4 * 12, TIFFTAG_PHOTOMETRIC, 3, 1, PHOTOMETRIC_MINISBLACK);
    if (nstrips == 1)
    {
        thunderEntry(e + 5 * 12, TIFFTAG_STRIPOFFSETS, 4, 1,
                     kThunderStripOffset);
    }
    else
    {
        /* Two or more strips need an array, parked in the unused tail of
         * the header. */
        for (uint32_t i = 0; i < nstrips; i++)
        {
            thunderPut32(header + kThunderStripArrayOffset + i * 4,
                         kThunderStripOffset);
        }
        thunderEntry(e + 5 * 12, TIFFTAG_STRIPOFFSETS, 4, nstrips,
                     kThunderStripArrayOffset);
    }
    thunderEntry(e + 6 * 12, TIFFTAG_SAMPLESPERPIXEL, 3, 1, samplesperpixel);
    thunderEntry(e + 7 * 12, TIFFTAG_ROWSPERSTRIP, 4, 1, rowsperstrip);
    if (nstrips == 1)
    {
        thunderEntry(e + 8 * 12, TIFFTAG_STRIPBYTECOUNTS, 4, 1, paylen);
    }
    else
    {
        for (uint32_t i = 0; i < nstrips; i++)
        {
            thunderPut32(header + kThunderStripCountArrayOffset + i * 4,
                         paylen);
        }
        thunderEntry(e + 8 * 12, TIFFTAG_STRIPBYTECOUNTS, 4, nstrips,
                     kThunderStripCountArrayOffset);
    }
    thunderEntry(e + 9 * 12, TIFFTAG_PLANARCONFIG, 3, 1, planarconfig);

    mem.data().assign(header, header + sizeof(header));
    mem.data().insert(mem.data().end(), payload, payload + paylen);
}

} // namespace

TEST_F(Thunder, ContigMultiSampleIsRejected)
{
    /* TIFFScanlineSize() multiplies by SamplesPerPixel while the decoder
     * only ever writes ImageWidth pixels; accepting such a file would
     * report a full scanline decoded over bytes that were never
     * written. */
    static const uint8_t payload[2] = {0xC1, 0xC2};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeThunderTiff(
        mem, 2, 1, 2, 1, payload, sizeof(payload), PLANARCONFIG_CONTIG, 1));
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const tmsize_t scanline = TIFFScanlineSize(tif.get());
    EXPECT_EQ(scanline, 2);
    unsigned char buf[2];
    memset(buf, kThunderCanary, sizeof(buf));
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf, scanline), -1)
        << "a contiguous multi-sample ThunderScan file was accepted";
}

TEST_F(Thunder, TruncatedStripClearsTheWholeBuffer)
{
    /* 4 rows of 4 pixels, but only enough payload for part of one row:
     * every row is zeroed, not just the one being decoded. */
    static const uint8_t payload[2] = {0xC1, 0xC2};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeThunderTiff(
        mem, 4, 4, 1, 4, payload, sizeof(payload), PLANARCONFIG_CONTIG, 1));
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const tmsize_t stripsize = TIFFStripSize(tif.get());
    ASSERT_EQ(stripsize, 8);
    std::vector<unsigned char> buf((size_t)stripsize, kThunderCanary);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.data(), stripsize), -1)
        << "the truncated strip read did not fail";
    for (tmsize_t i = 0; i < stripsize; i++)
    {
        ASSERT_NE(buf[(size_t)i], kThunderCanary)
            << "byte " << i << " still holds the caller's data after the "
            << "failed decode";
    }
}

TEST_F(Thunder, SeparateScanlineIgnoresSamplesPerPixel)
{
    /* PLANARCONFIG_SEPARATE stays allowed: the separate branch of
     * TIFFScanlineSize64() carries no SamplesPerPixel factor, so the
     * scanline is exactly the ceil(width/2) bytes the decoder writes.
     * This pins why the contiguous guard above is sufficient. */
    static const uint8_t payload[2] = {0xC1, 0xC2};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeThunderTiff(
        mem, 4, 1, 2, 1, payload, sizeof(payload), PLANARCONFIG_SEPARATE, 2));
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* 4 pixels at 4 bits is 2 bytes, whatever SamplesPerPixel says. */
    EXPECT_EQ(TIFFScanlineSize(tif.get()), 2);
}
