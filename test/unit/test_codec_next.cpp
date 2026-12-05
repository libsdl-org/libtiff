/*
 * Black-box tests of the NeXT codec (tif_next.c) through the public API.
 *
 * COMPRESSION_NEXT is a decode-only RLE scheme for 2-bit greyscale data
 * (NeXTPreDecode requires BitsPerSample 2 and, unless the planar
 * configuration is separate, SamplesPerPixel 1; the photometric
 * interpretation is not checked).  NeXTDecode first fills the output
 * with 0xff -- "white", in the min-is-black sense its comment assumes --
 * and then reads one control byte per row:
 *
 *   0x00 (LITERALROW)   the next scanline-size bytes are the row.
 *   0x40 (LITERALSPAN)  a four-byte header of big-endian 16-bit byte
 *                       offset and byte count, then that many literal
 *                       bytes copied into the row; the rest stays white.
 *   anything else       run mode: each byte holds a grey level in the
 *                       top two bits and a repeat count in the low six,
 *                       until the image width is reached.  Pixels pack
 *                       four per byte, first pixel in the top two bits.
 *
 * When a row fails to decode, that row and every row after it are zeroed;
 * rows decoded before it are kept.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  All input files are hand-assembled with RawTiff, since
 * the library cannot write NeXT-compressed data; expected output bytes
 * are computed by hand.  Where behaviour is surprising it is recorded
 * with a comment rather than asserting what might be preferable.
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

// Every test skips when the codec is not compiled in.
class NeXT : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_NEXT))
        {
            GTEST_SKIP() << "NeXT codec not configured";
        }
    }
};

// Build a one-IFD NeXT file around a hand-assembled strip: 2-bit
// greyscale, one sample per pixel, min-is-white (the usual photometric
// for NeXT images; the codec itself does not check it).
void buildNextFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {2}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NEXT}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISWHITE}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    });
    mem.data() = raw.bytes();
}

// Decode a single-strip file's strip 0 and expect it to succeed with no
// diagnostics, returning `size` bytes.
std::vector<uint8_t> decodeStrip(MemoryTiff &mem, size_t size)
{
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_NE(tif, nullptr);
    std::vector<uint8_t> out(size, 0xAA);
    if (tif != nullptr)
    {
        EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                       static_cast<tmsize_t>(size)),
                  static_cast<tmsize_t>(size));
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(tif);
    }
    return out;
}

} // namespace

TEST_F(NeXT, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_NEXT);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "NeXT");
}

TEST_F(NeXT, EncodeAttemptFailsAsNotImplemented)
{
    /* The codec is decode-only (TIFFInitNeXT installs no encode
     * procedures), but selecting it on a write handle succeeds; the
     * failure comes from the first encode call.  TIFFWriteScanline
     * returns -1, the value of the _TIFFNoRowEncode stub, rather than
     * the documented error value 0 (cf. issue #1004). */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 2), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_NEXT), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_ROWSPERSTRIP, 1), 1);

    uint8_t row[2] = {0x1B, 0xE4};
    EXPECT_EQ(TIFFWriteScanline(w, row, 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    /* TIFFNoEncode reports under the file name, not a module name. */
    EXPECT_TRUE(isDiag(capture.errors()[0], "memory.tif",
                       {"NeXT", "scanline encoding is not implemented"}));
    TIFFClose(w);
}

TEST_F(NeXT, LiteralRowDecodesByteExact)
{
    /* LITERALROW (0x00): the whole 2-byte scanline follows verbatim. */
    MemoryTiff mem;
    buildNextFile(mem, {0x00, 0x1B, 0xE4}, 8, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 2);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x1B, 0xE4}));
}

TEST_F(NeXT, LiteralSpanLeavesBackgroundWhite)
{
    /* LITERALSPAN (0x40) with byte offset 1 and byte count 2 into a
     * 4-byte row: only the spanned bytes change; the rest keeps the
     * 0xff fill the decoder writes first. */
    MemoryTiff mem;
    buildNextFile(mem, {0x40, 0x00, 0x01, 0x00, 0x02, 0x5A, 0xC3}, 16, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 4);
    EXPECT_EQ(out, (std::vector<uint8_t>{0xFF, 0x5A, 0xC3, 0xFF}));
}

TEST_F(NeXT, ZeroLengthSpanYieldsAllWhiteRow)
{
    /* A span of offset 0 and count 0 copies nothing and is accepted:
     * the row decodes as entirely white. */
    MemoryTiff mem;
    buildNextFile(mem, {0x40, 0x00, 0x00, 0x00, 0x00}, 4, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 1);
    EXPECT_EQ(out, (std::vector<uint8_t>{0xFF}));
}

TEST_F(NeXT, SpanOffsetAndCountAreBigEndian16Bit)
{
    /* A 1040-pixel row has a 260-byte scanline, so a span placed at
     * byte offset 256 (0x01 0x00) needs the full 16-bit big-endian
     * offset field; a little-endian misreading would put it at byte 1.
     * The fields are byte offsets and counts, not pixel counts. */
    constexpr uint32_t kWidth = 1040;
    constexpr size_t kScanline = 260;
    MemoryTiff mem;
    buildNextFile(mem, {0x40, 0x01, 0x00, 0x00, 0x02, 0x12, 0x34}, kWidth, 1,
                  1);
    const std::vector<uint8_t> out = decodeStrip(mem, kScanline);
    ASSERT_EQ(out.size(), kScanline);
    EXPECT_EQ(out[1], 0xFF);
    EXPECT_EQ(out[256], 0x12);
    EXPECT_EQ(out[257], 0x34);
    for (size_t i = 0; i < kScanline; i++)
    {
        if (i != 256 && i != 257)
        {
            ASSERT_EQ(out[i], 0xFF) << "byte " << i;
        }
    }
}

TEST_F(NeXT, RunsCoverAllGreyLevelsAcrossByteBoundaries)
{
    /* Run mode: 0x01 (grey 0 x1) is the row control byte itself, then
     * one pixel each of greys 1, 2 and 3, two more of grey 3 and two of
     * grey 0 -- runs land at every sub-byte position and cross the
     * byte boundary.  Pixels 0,1,2,3,3,3,0,0 pack MSB-first as
     * 0b00011011, 0b11110000. */
    MemoryTiff mem;
    buildNextFile(mem, {0x01, 0x41, 0x81, 0xC1, 0xC2, 0x02}, 8, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 2);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x1B, 0xF0}));
}

TEST_F(NeXT, ZeroCountRunBytesAreNoOps)
{
    /* A zero-count run byte produces no pixels and decoding continues
     * with the next byte.  0x80 (grey 2, count 0) even serves as the
     * row control byte, and 0x00 inside run mode is a zero count, not
     * LITERALROW.  Pixels 1,1,2,2,2,2,2,2 -> 0x5A 0xAA. */
    MemoryTiff mem;
    buildNextFile(mem, {0x80, 0x42, 0x00, 0x86}, 8, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 2);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x5A, 0xAA}));
}

TEST_F(NeXT, OverlongRunIsClampedToWidthSilently)
{
    /* 0xBF asks for 63 pixels of grey 2 in a 4-pixel row.  NeXTDecode
     * stops at the image width and the excess count is discarded with
     * no diagnostic (unlike PackBits, which warns when clamping). */
    MemoryTiff mem;
    buildNextFile(mem, {0xBF}, 4, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 1);
    EXPECT_EQ(out, (std::vector<uint8_t>{0xAA}));
}

TEST_F(NeXT, PartialFinalBytePaddingIsZeroedByRuns)
{
    /* Width 6 leaves a half-filled final byte.  SETPIXEL assigns (not
     * ORs) when it starts a byte, so the first pixel written to the
     * final byte clobbers the 0xff fill: after six pixels of grey 1
     * the pad bits are 0, not white.  0x55 then 0b01010000. */
    MemoryTiff mem;
    buildNextFile(mem, {0x46}, 6, 1, 1);
    const std::vector<uint8_t> out = decodeStrip(mem, 2);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x55, 0x50}));
}

TEST_F(NeXT, MultiRowStripMixesRowForms)
{
    /* Three rows in one strip, each in a different form: a literal
     * row, a one-byte span at offset 1, and a full-width run. */
    MemoryTiff mem;
    buildNextFile(mem,
                  {0x00, 0x12, 0x34,                   /* row 0 literal */
                   0x40, 0x00, 0x01, 0x00, 0x01, 0x9C, /* row 1 span */
                   0xC8},                              /* row 2 grey 3 x8 */
                  8, 3, 3);
    const std::vector<uint8_t> out = decodeStrip(mem, 6);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x12, 0x34, /* literal */
                                         0xFF, 0x9C, /* white + span */
                                         0xFF, 0xFF /* run */}));
}

TEST_F(NeXT, TruncatedOrInvalidStreamsFailWithZeroedOutput)
{
    /* Every malformed stream, the out-of-bounds span included, is
     * reported by NeXTDecode as "Not enough data for scanline" and the
     * read fails.  As with the other decoders, the failed row is zeroed
     * (issue #1021): neither the decoder's white pre-fill nor any pixels
     * decoded before the error are left in the caller's buffer. */
    struct Bad
    {
        const char *name;
        std::vector<uint8_t> strip;
        std::vector<uint8_t> left; /* buffer contents after failure */
    };
    const std::vector<Bad> cases = {
        /* LITERALROW with 1 of 2 row bytes present. */
        {"truncated literal row", {0x00, 0xAA}, {0x00, 0x00}},
        /* LITERALSPAN with 3 of 4 header bytes present. */
        {"truncated span header", {0x40, 0x00, 0x01}, {0x00, 0x00}},
        /* Span of count 2 with only 1 payload byte present. */
        {"truncated span payload",
         {0x40, 0x00, 0x00, 0x00, 0x02, 0xAA},
         {0x00, 0x00}},
        /* Span of offset 1, count 2 overruns the 2-byte scanline; the
         * bounds check rejects it before anything is copied. */
        {"span beyond scanline",
         {0x40, 0x00, 0x01, 0x00, 0x02, 0xAA, 0xBB},
         {0x00, 0x00}},
        /* Run mode delivers 2 of 8 pixels, then the data ends: the two
         * grey-3 pixels written before the failure are zeroed too. */
        {"exhausted run stream", {0xC2}, {0x00, 0x00}},
    };

    for (const Bad &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        buildNextFile(mem, c.strip, 8, 1, 1);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        std::vector<uint8_t> out(2, 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 2), -1);
        EXPECT_EQ(out, c.left);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "NeXTDecode",
                           {"Not enough data for scanline"}));
        TIFFClose(tif);
    }
}

TEST_F(NeXT, FailedRowAndLaterRowsAreZeroed)
{
    /* Three 2-byte rows in one strip: row 0 is a complete literal row,
     * row 1 a run that ends after two pixels, and row 2 is never
     * reached.  The decoded row 0 is kept; the partly decoded row 1 and
     * the white pre-fill of row 2 are zeroed. */
    MemoryTiff mem;
    buildNextFile(mem, {0x00, 0x12, 0x34, 0xC2}, 8, 3, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(6, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 6), -1);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x12, 0x34, 0, 0, 0, 0}));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "NeXTDecode",
                       {"Not enough data for scanline"}));
    TIFFClose(tif);
}

TEST_F(NeXT, ScanlineAccessIsSequentialOnly)
{
    /* Four one-byte rows, each a full-width run of a different grey.
     * Sequential scanline reads work; skipping forward within the
     * strip fails (the codec has no seek procedure); restarting from
     * row 0 refills the strip and decodes again. */
    MemoryTiff mem;
    buildNextFile(mem, {0x04, 0x44, 0x84, 0xC4}, 4, 4, 4);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t row = 0;
    ASSERT_EQ(TIFFReadScanline(tif, &row, 0, 0), 1);
    EXPECT_EQ(row, 0x00);
    ASSERT_EQ(TIFFReadScanline(tif, &row, 1, 0), 1);
    EXPECT_EQ(row, 0x55);
    EXPECT_EQ(TIFFReadScanline(tif, &row, 3, 0), -1); /* forward skip */
    EXPECT_TRUE(capture.errorsContain("does not support random access"));
    /* Restarting the strip from row 0 still works... */
    ASSERT_EQ(TIFFReadScanline(tif, &row, 0, 0), 1);
    EXPECT_EQ(row, 0x00);
    /* ...and sequential reading reaches the skipped rows. */
    ASSERT_EQ(TIFFReadScanline(tif, &row, 1, 0), 1);
    ASSERT_EQ(TIFFReadScanline(tif, &row, 2, 0), 1);
    EXPECT_EQ(row, 0xAA);
    ASSERT_EQ(TIFFReadScanline(tif, &row, 3, 0), 1);
    EXPECT_EQ(row, 0xFF);
    TIFFClose(tif);
}

TEST_F(NeXT, ReadFromUserBufferDecodesSuppliedBytes)
{
    /* TIFFReadFromUserBuffer decodes caller-owned raw bytes, not the
     * file's strip: the file holds a literal row, the user buffer a
     * run stream (greys 3,3,3,3,0,0,0,0, packing as 0xFF 0x00), and
     * the run stream's pixels come back. */
    MemoryTiff mem;
    buildNextFile(mem, {0x00, 0x12, 0x34}, 8, 1, 1);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> raw = {0xC4, 0x04};
    std::vector<uint8_t> out(2, 0xAA);
    ASSERT_EQ(TIFFReadFromUserBuffer(
                  tif, 0, raw.data(), static_cast<tmsize_t>(raw.size()),
                  out.data(), static_cast<tmsize_t>(out.size())),
              1);
    EXPECT_EQ(out, (std::vector<uint8_t>{0xFF, 0x00}));
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}
