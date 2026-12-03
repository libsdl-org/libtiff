/*
 * Black-box tests of the dump-mode codec (tif_dumpmode.c), which backs
 * COMPRESSION_NONE, through the public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring, and cover only what is specific to this codec: the
 * identity encoding, the random scanline access that DumpModeSeek
 * provides (most codecs reject it), the failure modes when a strip
 * holds less raw data than its rows need, and the encoder's chunked
 * flushing through a small caller-supplied write buffer.  Generic
 * uncompressed round-trips are covered by the scanline/strip/tile I/O
 * suites and the codec registry by test_codec, so neither is repeated
 * here.  Where behaviour is surprising it is recorded with a comment
 * rather than asserting what might be preferable.
 *
 * Strips holding less data than their rows need are hand-assembled
 * (RawTiff), as the library's writer could not produce them.
 */

#include <cstdint>
#include <cstring>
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

// Every test skips when the codec is not compiled in.  COMPRESSION_NONE
// is always built, but the guard keeps the codec suites uniform.
class DumpMode : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_NONE))
        {
            GTEST_SKIP() << "DumpMode codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale uncompressed image.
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
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// Position-encoded pixel value, so that reads prove which row and
// column each byte came from.
uint8_t pixelAt(uint32_t y, uint32_t x)
{
    return static_cast<uint8_t>(y * 16 + x);
}

// Write a 4x4 position-encoded image as one 4-row strip.  Small
// uncompressed single strips are not chopped on reading
// (ChopUpSingleUncompressedStrip never lowers RowsPerStrip below what
// fits its 8K target), so scanline reads exercise DumpModeSeek within
// the one strip.
void writeFourByFour(MemoryTiff &mem)
{
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, 4, 4, 4);
    std::vector<uint8_t> pixels(16);
    for (uint32_t y = 0; y < 4; y++)
    {
        for (uint32_t x = 0; x < 4; x++)
        {
            pixels[y * 4 + x] = pixelAt(y, x);
        }
    }
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), 16), 16);
    TIFFClose(w);
}

/*
 * Build a 4x4, 8-bit, two-strip (RowsPerStrip 2) uncompressed file
 * whose first strip declares and holds only strip0Bytes of the 8 bytes
 * its two rows need; the second strip is complete.  Two strips matter:
 * the directory reader treats the byte count of a *single-strip*
 * uncompressed file as untrustworthy and auto-repairs implausible
 * values, so a short count on a one-strip file would be corrected
 * before ever reaching DumpModeSeek or DumpModeDecode.
 */
void buildShortFirstStripFile(MemoryTiff &mem, uint32_t strip0Bytes)
{
    ASSERT_LE(strip0Bytes, 8u);
    std::vector<uint8_t> strip0;
    for (uint32_t i = 0; i < strip0Bytes; i++)
    {
        strip0.push_back(pixelAt(i / 4, i % 4));
    }
    std::vector<uint8_t> strip1;
    for (uint32_t i = 0; i < 8; i++)
    {
        strip1.push_back(pixelAt(2 + i / 4, i % 4));
    }

    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data0 = raw.addData(strip0.data(), strip0.size());
    const uint64_t data1 = raw.addData(strip1.data(), strip1.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {4}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {4}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {2}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data0),
                                             static_cast<uint32_t>(data1)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {strip0Bytes, 8}),
    });
    mem.data() = raw.bytes();
}

} // namespace

TEST_F(DumpMode, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_NONE);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "None");
    EXPECT_TRUE(TIFFIsCODECConfigured(COMPRESSION_NONE));
}

TEST_F(DumpMode, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* Uncompressed data cannot expand: the ratio is 1, installed for
     * COMPRESSION_NONE by TIFFSetCompressionScheme itself rather than
     * by TIFFInitDumpMode. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 1u);
    TIFFClose(tif);
}

TEST_F(DumpMode, RawStripBytesAreThePixelBytes)
{
    /* The "encoding" is the identity: the raw strip is byte-for-byte
     * the pixel data.  Pinned so that any accidental transformation in
     * DumpModeEncode shows up even while the data still round-trips. */
    std::vector<uint8_t> pixels(12);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 7 + 3);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, 12, 1, 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    const tmsize_t rawSize = TIFFRawStripSize(r, 0);
    ASSERT_EQ(rawSize, static_cast<tmsize_t>(pixels.size()));
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    ASSERT_EQ(TIFFReadRawStrip(r, 0, raw.data(), rawSize), rawSize);
    EXPECT_EQ(raw, pixels);
    TIFFClose(r);
}

TEST_F(DumpMode, ScanlineForwardSkipWithinStripWorks)
{
    /* Unlike PackBits (and most codecs), whose forward skip fails with
     * "does not support random access", dump mode installs DumpModeSeek
     * and skipping rows forward within a strip succeeds. */
    MemoryTiff mem;
    writeFourByFour(mem);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t row[4] = {0};
    /* Row 2 first: DumpModeSeek skips rows 0-1 unread. */
    ASSERT_EQ(TIFFReadScanline(r, row, 2, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(2, x)) << x;
    }
    /* And sequential reading continues from there. */
    ASSERT_EQ(TIFFReadScanline(r, row, 3, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(3, x)) << x;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(DumpMode, ScanlineBackwardReadRestartsStrip)
{
    /* Reading an earlier row refills the strip and seeks forward again;
     * with DumpModeSeek this is transparent to the caller. */
    MemoryTiff mem;
    writeFourByFour(mem);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t row[4] = {0};
    ASSERT_EQ(TIFFReadScanline(r, row, 3, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(3, x)) << x;
    }
    /* Backward within the same strip. */
    ASSERT_EQ(TIFFReadScanline(r, row, 1, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(1, x)) << x;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(DumpMode, SeekBeyondRawDataFails)
{
    /* Strip 0 declares 3 bytes, less than one 4-byte row: skipping to
     * row 1 asks DumpModeSeek to move past the available raw data and
     * fails cleanly. */
    MemoryTiff mem;
    buildShortFirstStripFile(mem, 3);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t row[4] = {0};
    EXPECT_EQ(TIFFReadScanline(r, row, 1, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "DumpModeSeek",
                       {"Seek beyond end of raw data buffer"}));
    /* The intact second strip is unaffected. */
    ASSERT_EQ(TIFFReadScanline(r, row, 2, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(2, x)) << x;
    }
    TIFFClose(r);
}

TEST_F(DumpMode, ReadBeyondRawDataFailsAndZeroFills)
{
    /* Decoding a row from a strip with too little raw data fails, and
     * the caller's buffer is zeroed rather than left stale. */
    MemoryTiff mem;
    buildShortFirstStripFile(mem, 3);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t row[4];
    std::memset(row, 0xAA, sizeof(row));
    EXPECT_EQ(TIFFReadScanline(r, row, 0, 0), -1);
    for (uint8_t byte : row)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "DumpModeDecode",
                       {"Not enough data for scanline"}));
    /* The intact second strip is unaffected. */
    ASSERT_EQ(TIFFReadScanline(r, row, 2, 0), 1);
    for (uint32_t x = 0; x < 4; x++)
    {
        EXPECT_EQ(row[x], pixelAt(2, x)) << x;
    }
    TIFFClose(r);
}

TEST_F(DumpMode, SmallWriteBufferFlushesInChunks)
{
    /* DumpModeEncode streams through whatever raw buffer it is given,
     * flushing each time the buffer fills; contrast PackBits, which
     * rejects a buffer smaller than its worst-case row outright.  Two
     * 12-byte scanlines through a 5-byte buffer flush at every 5 bytes:
     * 4 flushes while writing, with 4 bytes left for the close. */
    constexpr uint32_t kWidth = 12;
    constexpr uint32_t kLength = 2;
    std::vector<uint8_t> pixels(kWidth * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i + 1);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    static uint8_t rawBuffer[5];
    ASSERT_EQ(TIFFWriteBufferSetup(w, rawBuffer, sizeof(rawBuffer)), 1);

    const uint64_t writesBefore = mem.writeCalls();
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(w, &pixels[y * kWidth], y, 0), 1) << y;
    }
    EXPECT_EQ(mem.writeCalls() - writesBefore, 4u);
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    for (uint32_t y = 0; y < kLength; y++)
    {
        uint8_t row[kWidth] = {0};
        ASSERT_EQ(TIFFReadScanline(r, row, y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row, &pixels[y * kWidth], kWidth), 0) << y;
    }
    TIFFClose(r);
}

TEST_F(DumpMode, WriteFaultFailsEncodedStrip)
{
    /* A 5-byte buffer forces DumpModeEncode to flush mid-strip, so the
     * injected write failure propagates out of the codec's own flush
     * path.  After resetFaults the same strip writes successfully. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 1, 1);
    static uint8_t rawBuffer[5];
    ASSERT_EQ(TIFFWriteBufferSetup(w, rawBuffer, sizeof(rawBuffer)), 1);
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

TEST_F(DumpMode, ReadFaultFailsEncodedStrip)
{
    /* An I/O failure while filling the strip propagates as a failed
     * read; after resetFaults the same strip reads successfully. */
    std::vector<uint8_t> pixels = {1, 2, 3, 4, 5, 6, 7, 8};

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 1, 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failReadsAfter(0);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Read error"));

    mem.resetFaults();
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}
