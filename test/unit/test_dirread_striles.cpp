/*
 * Black-box tests of strip/tile offset and byte-count array handling at
 * directory-read time (tif_dirread.c): StripByteCounts estimation when
 * the tag is missing or bogus, strip chopping of large uncompressed
 * strips (ChopUpSingleUncompressedStrip and TryChopUpUncompressedBigTiff),
 * and the deferred ('D') and lazy ('O') strile-loading open flags, through
 * TIFFGetStrileOffset/TIFFGetStrileByteCount and their WithErr variants.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * The write side of strile-array deferral (TIFFDeferStrileArrayWriting,
 * TIFFForceStrileArrayWriting) is covered in test_dirwrite_robustness.cpp;
 * this suite only writes files as fixtures for the read-side checks.
 *
 * Chopping tests open with an explicit 'C' or 'c' mode flag so that the
 * expectations do not depend on the build-time STRIPCHOP_DEFAULT.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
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

/* True if any of msgs is a diagnostic from module containing phrases. */
bool hasDiag(const std::vector<std::string> &msgs, const std::string &module,
             std::initializer_list<std::string> phrases)
{
    for (const auto &m : msgs)
    {
        if (isDiag(m, module, phrases))
        {
            return true;
        }
    }
    return false;
}

/* All the given messages, one per line, for failure output. */
std::string joined(const std::vector<std::string> &v)
{
    std::string out;
    for (const auto &s : v)
    {
        out += s + "\n";
    }
    return out;
}

uint32_t howMany(uint32_t total, uint32_t per)
{
    return (total + per - 1) / per;
}

/* The pixel of the deterministic grey test pattern. */
uint8_t patternPixel(uint32_t x, uint32_t y)
{
    return static_cast<uint8_t>(x * 7 + y * 13);
}

std::vector<uint8_t> patternPixels(uint32_t width, uint32_t length)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * length);
    for (uint32_t y = 0; y < length; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            pixels[static_cast<size_t>(y) * width + x] = patternPixel(x, y);
        }
    }
    return pixels;
}

/*
 * Write a width x length 8-bit grey image with the given strip layout
 * through the ordinary writer, and return the pixels written (empty on
 * failure).
 */
std::vector<uint8_t> writeGreyFile(MemoryTiff &mem, uint32_t width,
                                   uint32_t length, uint32_t rowsPerStrip,
                                   uint16_t compression)
{
    std::vector<uint8_t> pixels = patternPixels(width, length);

    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    EXPECT_EQ(
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}),
        1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, compression), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);

    const uint32_t nstrips = howMany(length, rowsPerStrip);
    for (uint32_t s = 0; s < nstrips; s++)
    {
        const uint32_t rows = std::min(rowsPerStrip, length - s * rowsPerStrip);
        const tmsize_t size = static_cast<tmsize_t>(rows) * width;
        EXPECT_EQ(TIFFWriteEncodedStrip(
                      tif, s,
                      &pixels[static_cast<size_t>(s) * rowsPerStrip * width],
                      size),
                  size)
            << "strip " << s;
    }
    TIFFClose(tif);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    return pixels;
}

/* Read the whole image strip by strip and compare with the pattern. */
void expectImageReadsBack(TIFF *tif, uint32_t width, uint32_t length,
                          const std::vector<uint8_t> &pixels)
{
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    if (rps == 0 || rps > length)
    {
        rps = length;
    }
    const uint32_t nstrips = TIFFNumberOfStrips(tif);
    ASSERT_EQ(nstrips, howMany(length, rps));
    std::vector<uint8_t> out(pixels.size(), 0xEE);
    for (uint32_t s = 0; s < nstrips; s++)
    {
        const uint32_t rows = std::min(rps, length - s * rps);
        const tmsize_t expected = static_cast<tmsize_t>(rows) * width;
        ASSERT_EQ(TIFFReadEncodedStrip(
                      tif, s, &out[static_cast<size_t>(s) * rps * width],
                      static_cast<tmsize_t>(-1)),
                  expected)
            << "strip " << s;
    }
    EXPECT_EQ(out, pixels);
}

/* Encode an array of values in the given byte order, for entryRaw(). */
std::vector<uint8_t> packLong(RawTiff::ByteOrder order,
                              const std::vector<uint32_t> &values)
{
    std::vector<uint8_t> out;
    out.reserve(values.size() * 4);
    for (uint32_t v : values)
    {
        for (int b = 0; b < 4; b++)
        {
            const int shift =
                order == RawTiff::ByteOrder::little ? 8 * b : 8 * (3 - b);
            out.push_back(static_cast<uint8_t>(v >> shift));
        }
    }
    return out;
}

std::vector<uint8_t> packLong8(RawTiff::ByteOrder order,
                               const std::vector<uint64_t> &values)
{
    std::vector<uint8_t> out;
    out.reserve(values.size() * 8);
    for (uint64_t v : values)
    {
        for (int b = 0; b < 8; b++)
        {
            const int shift =
                order == RawTiff::ByteOrder::little ? 8 * b : 8 * (7 - b);
            out.push_back(static_cast<uint8_t>(v >> shift));
        }
    }
    return out;
}

/* ===================================================================
 * StripByteCounts estimation (EstimateStripByteCounts)
 * =================================================================== */

constexpr uint32_t kEstWidth = 4;
constexpr uint32_t kEstLength = 2;
const uint8_t kEstPixels[kEstWidth * kEstLength] = {1, 2, 3, 4, 5, 6, 7, 8};

TEST(ByteCountEstimation, MissingByteCountsSingleStripEstimated)
{
    /* An uncompressed single-strip file without StripByteCounts: the
     * reader warns and estimates the byte count from the image size. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kEstPixels, sizeof(kEstPixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kEstWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kEstLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kEstLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
    });

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(hasDiag(cap.warnings(), "TIFFReadDirectory",
                        {"StripByteCounts", "calculating from imagelength"}))
        << joined(cap.warnings());

    /* The estimate for uncompressed data is scanline size times rows. */
    EXPECT_EQ(TIFFGetStrileOffset(tif, 0), strip);
    EXPECT_EQ(TIFFGetStrileByteCount(tif, 0), sizeof(kEstPixels));

    uint8_t out[sizeof(kEstPixels)] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, sizeof(out)),
              static_cast<tmsize_t>(sizeof(out)));
    EXPECT_EQ(std::memcmp(out, kEstPixels, sizeof(out)), 0);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    TIFFClose(tif);
}

TEST(ByteCountEstimation, MissingByteCountsMultiStripFailsOpen)
{
    /* With more than one strip there is nothing safe to estimate: the
     * directory is rejected as missing a required field. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kEstPixels, sizeof(kEstPixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kEstWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kEstLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS,
                      {static_cast<uint32_t>(strip),
                       static_cast<uint32_t>(strip + kEstWidth)}),
    });

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(hasDiag(cap.errors(), "MissingRequired", {"StripByteCounts"}))
        << joined(cap.errors());
}

TEST(ByteCountEstimation, MissingByteCountsPackBitsEstimated)
{
    /* For compressed data the estimate cannot come from the image size;
     * the reader guesses the file size minus the metadata, which here is
     * exactly the data block.  The decode succeeds because PackBits
     * stops once the strip's output is full. */
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits codec not configured";
    }

    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    /* Two rows of eight 0xAA bytes: one run per row. */
    const uint8_t stream[] = {0xF9, 0xAA, 0xF9, 0xAA};

    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(stream, sizeof(stream));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_PACKBITS}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
    });

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(hasDiag(cap.warnings(), "TIFFReadDirectory",
                        {"StripByteCounts", "calculating from imagelength"}))
        << joined(cap.warnings());

    /* The estimate is the file size minus the header, IFD and out-of-line
     * values, i.e. all of the file that could be strip data.  In this
     * file that is exactly the 4-byte PackBits stream. */
    EXPECT_EQ(TIFFGetStrileByteCount(tif, 0), sizeof(stream));

    uint8_t out[kWidth * kLength] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, sizeof(out)),
              static_cast<tmsize_t>(sizeof(out)));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0xAA);
    }
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    TIFFClose(tif);
}

TEST(ByteCountEstimation, ZeroByteCountAmongSeveralIsKept)
{
    /* A zero byte count for one strip of several is kept as-is: the
     * single-strip estimation does not apply, and the multi-strip
     * wrong-bytecounts heuristic requires the first two counts to be
     * nonzero, so the zero itself disables it.  No diagnostic at all is
     * reported at directory-read time. */
    constexpr uint32_t kWidth = 4;
    constexpr uint32_t kRows = 3;
    const uint8_t pixels[kWidth * kRows] = {1, 2, 3, 4,  5,  6,
                                            7, 8, 9, 10, 11, 12};

    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(pixels, sizeof(pixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kRows}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(
            TIFFTAG_STRIPOFFSETS,
            {static_cast<uint32_t>(data), static_cast<uint32_t>(data + kWidth),
             static_cast<uint32_t>(data + 2 * static_cast<uint64_t>(kWidth))}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {kWidth, 0, kWidth}),
    });

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());

    EXPECT_EQ(TIFFGetStrileByteCount(tif, 0), kWidth);
    int err = -1;
    EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif, 1, &err), 0u);
    EXPECT_EQ(err, 0); /* a stored zero is a value, not an error */
    EXPECT_EQ(TIFFGetStrileByteCount(tif, 2), kWidth);

    /* The intact strips still read back. */
    uint8_t row[kWidth] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, row, kWidth), kWidth);
    EXPECT_EQ(std::memcmp(row, pixels, kWidth), 0);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 2, row, kWidth), kWidth);
    EXPECT_EQ(
        std::memcmp(row, pixels + 2 * static_cast<size_t>(kWidth), kWidth), 0);
    TIFFClose(tif);
}

TEST(ByteCountEstimation, OversizedByteCountSingleStripReestimated)
{
    /* A single-strip byte count far larger than the file is detected at
     * directory-read time ("Bogus" warning) and recalculated from the
     * image dimensions. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kEstPixels, sizeof(kEstPixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kEstWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kEstLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kEstLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {uint32_t{1} << 30}),
    });

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(
        hasDiag(cap.warnings(), "TIFFReadDirectory",
                {"Bogus", "StripByteCounts", "calculating from imagelength"}))
        << joined(cap.warnings());
    EXPECT_EQ(TIFFGetStrileByteCount(tif, 0), sizeof(kEstPixels));

    uint8_t out[sizeof(kEstPixels)] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, sizeof(out)),
              static_cast<tmsize_t>(sizeof(out)));
    EXPECT_EQ(std::memcmp(out, kEstPixels, sizeof(out)), 0);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    TIFFClose(tif);
}

/* ===================================================================
 * Strip chopping (ChopUpSingleUncompressedStrip)
 * =================================================================== */

/* The default strip size target (STRIP_SIZE_DEFAULT).  The build systems
 * pass the configured value in TIFFTEST_STRIP_SIZE_DEFAULT; the fallback
 * is the library's own default, used when strip chopping is disabled. */
#ifndef TIFFTEST_STRIP_SIZE_DEFAULT
#define TIFFTEST_STRIP_SIZE_DEFAULT 8192
#endif

/* A single-strip image of twice the strip size target (at least two
 * rows), so that reading with chopping splits it.  The expectations are
 * derived from the reported RowsPerStrip.  A strip size target too large
 * for an in-memory image skips the tests that need it. */
constexpr uint32_t kChopWidth = 128;
constexpr uint64_t kChopRows = std::max<uint64_t>(
    2, 2 * uint64_t{TIFFTEST_STRIP_SIZE_DEFAULT} / kChopWidth);
constexpr uint64_t kChopMaxBytes = 64 * 1024 * 1024;
constexpr bool kChopTooLarge = kChopRows * kChopWidth > kChopMaxBytes;
constexpr uint32_t kChopLength =
    kChopTooLarge ? 2 : static_cast<uint32_t>(kChopRows);

TEST(StripChopping, SingleUncompressedStripIsChopped)
{
    if (kChopTooLarge)
    {
        GTEST_SKIP() << "the configured strip size is too large for this test";
    }
    MemoryTiff mem;
    const std::vector<uint8_t> pixels = writeGreyFile(
        mem, kChopWidth, kChopLength, kChopLength, COMPRESSION_NONE);
    ASSERT_FALSE(pixels.empty());

    ErrorCapture cap;
    TIFF *tif = mem.open("rC", cap.options());
    ASSERT_NE(tif, nullptr);

    const uint32_t nstrips = TIFFNumberOfStrips(tif);
    EXPECT_GT(nstrips, 1u);
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_GT(rps, 0u);
    EXPECT_LT(rps, kChopLength); /* RowsPerStrip is rewritten by the chop */
    EXPECT_EQ(nstrips, howMany(kChopLength, rps));

    /* The chopped strips are contiguous slices of the original strip. */
    const uint64_t offset0 = TIFFGetStrileOffset(tif, 0);
    EXPECT_NE(offset0, 0u);
    for (uint32_t s = 1; s < nstrips; s++)
    {
        EXPECT_EQ(TIFFGetStrileOffset(tif, s),
                  TIFFGetStrileOffset(tif, s - 1) +
                      TIFFGetStrileByteCount(tif, s - 1))
            << "strip " << s;
    }

    ASSERT_NO_FATAL_FAILURE(
        expectImageReadsBack(tif, kChopWidth, kChopLength, pixels));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    TIFFClose(tif);
}

TEST(StripChopping, ChoppingDisabledKeepsSingleStrip)
{
    if (kChopTooLarge)
    {
        GTEST_SKIP() << "the configured strip size is too large for this test";
    }
    MemoryTiff mem;
    const std::vector<uint8_t> pixels = writeGreyFile(
        mem, kChopWidth, kChopLength, kChopLength, COMPRESSION_NONE);
    ASSERT_FALSE(pixels.empty());

    ErrorCapture cap;
    TIFF *tif = mem.open("rc", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(tif), 1u);
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_EQ(rps, kChopLength);
    ASSERT_NO_FATAL_FAILURE(
        expectImageReadsBack(tif, kChopWidth, kChopLength, pixels));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    TIFFClose(tif);
}

TEST(StripChopping, CompressedStripIsNotChopped)
{
    if (kChopTooLarge)
    {
        GTEST_SKIP() << "the configured strip size is too large for this test";
    }
    /* Chopping requires uncompressed data: a PackBits strip of the same
     * size stays a single strip even with chopping requested. */
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits codec not configured";
    }

    MemoryTiff mem;
    const std::vector<uint8_t> pixels = writeGreyFile(
        mem, kChopWidth, kChopLength, kChopLength, COMPRESSION_PACKBITS);
    ASSERT_FALSE(pixels.empty());

    ErrorCapture cap;
    TIFF *tif = mem.open("rC", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(tif), 1u);
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_EQ(rps, kChopLength);
    ASSERT_NO_FATAL_FAILURE(
        expectImageReadsBack(tif, kChopWidth, kChopLength, pixels));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    TIFFClose(tif);
}

/* ===================================================================
 * TryChopUpUncompressedBigTiff
 * =================================================================== */

/*
 * A BigTIFF whose uncompressed strips are ~3 GB each, built from
 * metadata only (the strip data need not exist in the file: the re-chop
 * happens entirely at directory-read time).  TIFFStripSize64 exceeds
 * 2 GB - 1, which is the trigger for TryChopUpUncompressedBigTiff.
 */
constexpr uint32_t kHugeWidth = 1000000; /* scanline = 1 MB */
constexpr uint32_t kHugeRps = 3000;
constexpr uint64_t kHugeStripBytes =
    uint64_t{kHugeRps} * kHugeWidth; /* 3 GB > 0x7FFFFFFF */
constexpr uint64_t kHugeBase = 1024;
/* The re-chop aims for 512 MB strips; this mirrors the source constant. */
constexpr uint32_t kRechopRows = 536870912u / kHugeWidth; /* 536 */
constexpr uint64_t kRechopBytes = uint64_t{kRechopRows} * kHugeWidth;

void buildHugeStripFile(MemoryTiff &mem, uint32_t length, uint32_t rowsPerStrip,
                        const std::vector<uint64_t> &offsets,
                        const std::vector<uint64_t> &counts)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::bigtiff);
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kHugeWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        RawTiff::entryRaw(TIFFTAG_STRIPOFFSETS, TIFF_LONG8, offsets.size(),
                          packLong8(RawTiff::ByteOrder::little, offsets)),
        RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG8, counts.size(),
                          packLong8(RawTiff::ByteOrder::little, counts)),
    });
    mem.data() = raw.bytes();
}

/* The strip layout allocChoppedUpStripArrays produces: the span from the
 * first offset to the end of the last strip, re-sliced contiguously. */
struct Chopped
{
    std::vector<uint64_t> offsets;
    std::vector<uint64_t> counts;
};

Chopped expectedRechop(uint64_t firstOffset, uint64_t span, uint32_t length,
                       uint32_t rowsPerStrip, uint64_t stripBytes)
{
    Chopped c;
    uint64_t offset = firstOffset;
    uint64_t remaining = span;
    for (uint32_t i = 0; i < howMany(length, rowsPerStrip); i++)
    {
        if (stripBytes > remaining)
        {
            stripBytes = remaining;
        }
        c.counts.push_back(stripBytes);
        c.offsets.push_back(stripBytes != 0 ? offset : 0);
        offset += stripBytes;
        remaining -= stripBytes;
    }
    return c;
}

void expectStrileLayout(TIFF *tif, const Chopped &expected)
{
    ASSERT_EQ(TIFFNumberOfStrips(tif),
              static_cast<uint32_t>(expected.offsets.size()));
    for (uint32_t s = 0; s < expected.offsets.size(); s++)
    {
        EXPECT_EQ(TIFFGetStrileOffset(tif, s), expected.offsets[s])
            << "strip " << s;
        EXPECT_EQ(TIFFGetStrileByteCount(tif, s), expected.counts[s])
            << "strip " << s;
    }
}

TEST(BigTiffChopping, HugeContiguousStripsAreRechopped)
{
    constexpr uint32_t kLength = 6000; /* two 3 GB strips */
    MemoryTiff mem;
    buildHugeStripFile(mem, kLength, kHugeRps,
                       {kHugeBase, kHugeBase + kHugeStripBytes},
                       {kHugeStripBytes, kHugeStripBytes});

    ErrorCapture cap;
    TIFF *tif = mem.open("rC", cap.options());
    ASSERT_NE(tif, nullptr);

    /* 12 virtual strips of 536 rows (512 MB / scanline) each. */
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_EQ(rps, kRechopRows);
    const Chopped expected = expectedRechop(kHugeBase, 2 * kHugeStripBytes,
                                            kLength, kRechopRows, kRechopBytes);
    ASSERT_NO_FATAL_FAILURE(expectStrileLayout(tif, expected));
    /* Every virtual strip is now manageable by 32-bit-size code. */
    for (uint64_t count : expected.counts)
    {
        EXPECT_LE(count, uint64_t{0x7FFFFFFF});
    }
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    TIFFClose(tif);
}

// Check the unchanged strip layout when it fits in tmsize_t. Otherwise,
// opening the directory must fail because the full strip cannot be read.
void expectUnchoppedHugeStripFile(uint32_t length,
                                  const std::vector<uint64_t> &offsets,
                                  const char *mode)
{
    MemoryTiff mem;
    const std::vector<uint64_t> counts(offsets.size(), kHugeStripBytes);
    buildHugeStripFile(mem, length, kHugeRps, offsets, counts);

    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open(mode, cap.options()));
    if (kHugeStripBytes > static_cast<uint64_t>(TIFF_TMSIZE_T_MAX))
    {
        EXPECT_EQ(tif, nullptr);
        EXPECT_TRUE(
            hasDiag(cap.errors(), "TIFFStripSize", {"Integer overflow"}))
            << joined(cap.errors());
        return;
    }

    ASSERT_NE(tif, nullptr) << joined(cap.errors());
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_EQ(rps, kHugeRps);
    expectStrileLayout(tif.get(), {offsets, counts});
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST(BigTiffChopping, GapBetweenMiddleStripsPreventsRechop)
{
    /* A hole between strip 0 and strip 1 fails the contiguity guard, and
     * the original three strips are kept. */
    constexpr uint32_t kLength = 9000;
    constexpr uint64_t kGap = 4096;
    const std::vector<uint64_t> offsets = {
        kHugeBase, kHugeBase + kHugeStripBytes + kGap,
        kHugeBase + 2 * kHugeStripBytes + kGap};
    expectUnchoppedHugeStripFile(kLength, offsets, "rC");
}

TEST(BigTiffChopping, GapBeforeLastStripPreventsRechop)
{
    /*
     * TryChopUpUncompressedBigTiff's contiguity guard used to compare
     * offsets only for strips other than the last, so a gap between the
     * second-to-last and last strips -- and with two strips, any gap at
     * all -- went undetected and the re-chop absorbed the gap bytes into
     * the virtual strips (issue #1027).  The last strip is now checked
     * too, so the huge strips are kept as they are.
     */
    constexpr uint32_t kLength = 6000;
    constexpr uint64_t kGap = 4096;
    const std::vector<uint64_t> offsets = {kHugeBase,
                                           kHugeBase + kHugeStripBytes + kGap};
    expectUnchoppedHugeStripFile(kLength, offsets, "rC");
}

TEST(BigTiffChopping, GapBeforeLastOfThreeStripsPreventsRechop)
{
    /* As above, with the gap between the second and the last of three
     * strips (issue #1027). */
    constexpr uint32_t kLength = 9000;
    constexpr uint64_t kGap = 4096;
    const std::vector<uint64_t> offsets = {
        kHugeBase, kHugeBase + kHugeStripBytes,
        kHugeBase + 2 * kHugeStripBytes + kGap};
    expectUnchoppedHugeStripFile(kLength, offsets, "rC");
}

TEST(BigTiffChopping, ChoppingDisabledKeepsHugeStrips)
{
    constexpr uint32_t kLength = 6000;
    const std::vector<uint64_t> offsets = {kHugeBase,
                                           kHugeBase + kHugeStripBytes};
    expectUnchoppedHugeStripFile(kLength, offsets, "rc");
}

/* ===================================================================
 * Deferred ('D') and lazy ('O') strile loading, read side
 * =================================================================== */

/* An 8-strip file whose strile arrays are out of line (count > 4), so
 * that the lazy ('O') code path is exercised. */
constexpr uint32_t kDefWidth = 16;
constexpr uint32_t kDefLength = 8;
constexpr uint32_t kDefStrips = kDefLength; /* one row per strip */

TEST(StrileLoading, DeferredAndLazyModesReadIdentically)
{
    MemoryTiff mem;
    const std::vector<uint8_t> pixels =
        writeGreyFile(mem, kDefWidth, kDefLength, 1, COMPRESSION_NONE);
    ASSERT_FALSE(pixels.empty());

    std::vector<uint64_t> refOffsets;
    std::vector<uint64_t> refCounts;
    for (const char *mode : {"r", "rD", "rO"})
    {
        SCOPED_TRACE(mode);
        ErrorCapture cap;
        TIFF *tif = mem.open(mode, cap.options());
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFNumberOfStrips(tif), kDefStrips);

        std::vector<uint64_t> offsets;
        std::vector<uint64_t> counts;
        for (uint32_t s = 0; s < kDefStrips; s++)
        {
            int err = -1;
            offsets.push_back(TIFFGetStrileOffsetWithErr(tif, s, &err));
            EXPECT_EQ(err, 0) << "strip " << s;
            err = -1;
            counts.push_back(TIFFGetStrileByteCountWithErr(tif, s, &err));
            EXPECT_EQ(err, 0) << "strip " << s;
            EXPECT_EQ(counts.back(), kDefWidth) << "strip " << s;
        }
        if (refOffsets.empty())
        {
            refOffsets = std::move(offsets);
            refCounts = std::move(counts);
        }
        else
        {
            EXPECT_EQ(offsets, refOffsets);
            EXPECT_EQ(counts, refCounts);
        }

        ASSERT_NO_FATAL_FAILURE(
            expectImageReadsBack(tif, kDefWidth, kDefLength, pixels));
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
        TIFFClose(tif);
    }
}

TEST(StrileLoading, OutOfRangeStrileIndexFailsCleanly)
{
    MemoryTiff mem;
    const std::vector<uint8_t> pixels =
        writeGreyFile(mem, kDefWidth, kDefLength, 1, COMPRESSION_NONE);
    ASSERT_FALSE(pixels.empty());

    for (const char *mode : {"r", "rD", "rO"})
    {
        SCOPED_TRACE(mode);
        ErrorCapture cap;
        TIFF *tif = mem.open(mode, cap.options());
        ASSERT_NE(tif, nullptr);
        for (uint32_t strile : {kDefStrips, UINT32_MAX})
        {
            int err = -1;
            EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, strile, &err), 0u);
            EXPECT_EQ(err, 1);
            err = -1;
            EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif, strile, &err), 0u);
            EXPECT_EQ(err, 1);
            /* The err-less variants return 0 for the same indexes. */
            EXPECT_EQ(TIFFGetStrileOffset(tif, strile), 0u);
            EXPECT_EQ(TIFFGetStrileByteCount(tif, strile), 0u);
        }
        /* The range check reports through pbErr, not a diagnostic. */
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
        TIFFClose(tif);
    }
}

/*
 * A hand-built file with enough strips that the strile arrays span
 * several of the 4096-byte regions the lazy loader reads at a time
 * (2500 LONG values = 10000 bytes; 2500 LONG8 values = 20000 bytes).
 * Returns the offset of the strip data block; strip i's data is the
 * kManyWidth bytes at base + i * kManyWidth.
 */
constexpr uint32_t kManyWidth = 4;
constexpr uint32_t kManyStrips = 2500;

uint64_t buildManyStripFile(MemoryTiff &mem, RawTiff::ByteOrder order,
                            RawTiff::Variant variant)
{
    RawTiff raw(order, variant);
    std::vector<uint8_t> data(size_t{kManyWidth} * kManyStrips);
    for (size_t i = 0; i < data.size(); i++)
    {
        data[i] = static_cast<uint8_t>(i * 3 + 1);
    }
    const uint64_t base = raw.addData(data.data(), data.size());

    RawTiff::Entry offsetsEntry;
    RawTiff::Entry countsEntry;
    if (variant == RawTiff::Variant::bigtiff)
    {
        std::vector<uint64_t> offsets;
        std::vector<uint64_t> counts;
        for (uint32_t i = 0; i < kManyStrips; i++)
        {
            offsets.push_back(base + uint64_t{i} * kManyWidth);
            counts.push_back(kManyWidth);
        }
        offsetsEntry =
            RawTiff::entryRaw(TIFFTAG_STRIPOFFSETS, TIFF_LONG8, kManyStrips,
                              packLong8(order, offsets));
        countsEntry = RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG8,
                                        kManyStrips, packLong8(order, counts));
    }
    else
    {
        std::vector<uint32_t> offsets;
        std::vector<uint32_t> counts;
        for (uint32_t i = 0; i < kManyStrips; i++)
        {
            offsets.push_back(static_cast<uint32_t>(base) + i * kManyWidth);
            counts.push_back(kManyWidth);
        }
        offsetsEntry = RawTiff::entryRaw(TIFFTAG_STRIPOFFSETS, TIFF_LONG,
                                         kManyStrips, packLong(order, offsets));
        countsEntry = RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG,
                                        kManyStrips, packLong(order, counts));
    }

    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kManyWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kManyStrips}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        std::move(offsetsEntry),
        std::move(countsEntry),
    });
    mem.data() = raw.bytes();
    return base;
}

struct Format
{
    const char *name;
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class StrileLoadingFormat : public ::testing::TestWithParam<Format>
{
};

INSTANTIATE_TEST_SUITE_P(
    Formats, StrileLoadingFormat,
    ::testing::Values(Format{"ClassicLE", RawTiff::ByteOrder::little,
                             RawTiff::Variant::classic},
                      Format{"ClassicBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::classic},
                      Format{"BigTiffLE", RawTiff::ByteOrder::little,
                             RawTiff::Variant::bigtiff},
                      Format{"BigTiffBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::bigtiff}),
    [](const ::testing::TestParamInfo<Format> &info)
    { return std::string(info.param.name); });

TEST_P(StrileLoadingFormat, ArraysSpanningPagesMatchEagerValues)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    const uint64_t base = buildManyStripFile(mem, format.order, format.variant);

    for (const char *mode : {"r", "rD", "rO"})
    {
        SCOPED_TRACE(mode);
        ErrorCapture cap;
        TIFF *tif = mem.open(mode, cap.options());
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFNumberOfStrips(tif), kManyStrips);

        /* Access the last strile first, so that the lazy loader fetches
         * the pages out of order as well as sequentially. */
        int err = -1;
        EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, kManyStrips - 1, &err),
                  base + uint64_t{kManyStrips - 1} * kManyWidth);
        EXPECT_EQ(err, 0);

        for (uint32_t s = 0; s < kManyStrips; s++)
        {
            ASSERT_EQ(TIFFGetStrileOffset(tif, s),
                      base + uint64_t{s} * kManyWidth)
                << "strip " << s;
            ASSERT_EQ(TIFFGetStrileByteCount(tif, s), kManyWidth)
                << "strip " << s;
        }

        /* Strip data reads through the loaded values. */
        uint8_t row[kManyWidth] = {0};
        ASSERT_EQ(TIFFReadEncodedStrip(tif, kManyStrips - 1, row, kManyWidth),
                  kManyWidth);
        for (uint32_t x = 0; x < kManyWidth; x++)
        {
            const size_t i = size_t{kManyStrips - 1} * kManyWidth + x;
            EXPECT_EQ(row[x], static_cast<uint8_t>(i * 3 + 1)) << x;
        }
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
        TIFFClose(tif);
    }
}

TEST(StrileLoading, DeferredLoadReadFaultsSurfaceErrors)
{
    /* With deferred loading, the strile arrays are read on the first
     * strile access: fail that read at every position and check that the
     * failure surfaces as an error, never a crash. */
    MemoryTiff mem;
    const std::vector<uint8_t> pixels =
        writeGreyFile(mem, kDefWidth, kDefLength, 1, COMPRESSION_NONE);
    ASSERT_FALSE(pixels.empty());

    std::vector<uint64_t> refOffsets;
    std::vector<uint64_t> refCounts;
    {
        ErrorCapture cap;
        TIFF *tif = mem.open("r", cap.options());
        ASSERT_NE(tif, nullptr);
        for (uint32_t s = 0; s < kDefStrips; s++)
        {
            refOffsets.push_back(TIFFGetStrileOffset(tif, s));
            refCounts.push_back(TIFFGetStrileByteCount(tif, s));
        }
        TIFFClose(tif);
    }

    for (uint64_t n = 0; n <= 5; n++)
    {
        SCOPED_TRACE("reads allowed after open: " + std::to_string(n));
        mem.resetFaults();
        ErrorCapture cap;
        TIFF *tif = mem.open("rD", cap.options());
        ASSERT_NE(tif, nullptr);
        mem.failReadsAfter(n);

        int offErr = -1;
        const uint64_t off = TIFFGetStrileOffsetWithErr(tif, 0, &offErr);
        int cntErr = -1;
        const uint64_t cnt = TIFFGetStrileByteCountWithErr(tif, 0, &cntErr);

        /* A failed array load reports through pbErr and a diagnostic.
         * When only one of the two arrays loaded, the loaded one's real
         * value is returned alongside pbErr = 1. */
        if (offErr == 0)
        {
            EXPECT_EQ(off, refOffsets[0]);
        }
        else
        {
            EXPECT_TRUE(off == 0 || off == refOffsets[0]) << off;
        }
        if (cntErr == 0)
        {
            EXPECT_EQ(cnt, refCounts[0]);
        }
        else
        {
            EXPECT_TRUE(cnt == 0 || cnt == refCounts[0]) << cnt;
        }
        if (offErr != 0 || cntErr != 0)
        {
            EXPECT_FALSE(cap.errors().empty());
        }

        /* A strip read either succeeds completely or fails cleanly. */
        std::vector<uint8_t> row(kDefWidth, 0xEE);
        const tmsize_t got = TIFFReadEncodedStrip(
            tif, 0, row.data(), static_cast<tmsize_t>(row.size()));
        EXPECT_TRUE(got == static_cast<tmsize_t>(kDefWidth) || got == -1)
            << got;

        if (n == 0)
        {
            /* A failed load is remembered: clearing the fault does not
             * make later accesses on the same handle succeed, and they
             * keep reporting through pbErr. */
            mem.resetFaults();
            int err = -1;
            EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, 0, &err), 0u);
            EXPECT_EQ(err, 1);
        }

        mem.resetFaults();
        TIFFClose(tif);
    }

    /* Without faults the deferred open returns the reference values. */
    ErrorCapture cap;
    TIFF *tif = mem.open("rD", cap.options());
    ASSERT_NE(tif, nullptr);
    for (uint32_t s = 0; s < kDefStrips; s++)
    {
        EXPECT_EQ(TIFFGetStrileOffset(tif, s), refOffsets[s]) << "strip " << s;
        EXPECT_EQ(TIFFGetStrileByteCount(tif, s), refCounts[s])
            << "strip " << s;
    }
    ASSERT_NO_FATAL_FAILURE(
        expectImageReadsBack(tif, kDefWidth, kDefLength, pixels));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    TIFFClose(tif);
}

TEST(StrileLoading, LazyTransientReadFaultIsRetried)
{
    /*
     * With lazy loading ('O'), a strile whose on-demand page read fails
     * keeps its "not loaded" marker in the cache.  The failing call
     * reports the error (pbErr = 1 and a diagnostic), and a later call for
     * the same strile -- after the I/O problem has gone away -- retries
     * the read and returns the true value.  (Issue #1028: the failure used
     * to be cached as the value 0, which a later call returned with
     * pbErr = 0, as if the file said the offset were zero.)
     */
    MemoryTiff mem;
    const uint64_t base = buildManyStripFile(mem, RawTiff::ByteOrder::little,
                                             RawTiff::Variant::classic);

    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);

    /* A healthy access to strile 0 (a different 4096-byte page from
     * strile 2499, so the later fetch still needs its own read). */
    int err = -1;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, 0, &err), base);
    EXPECT_EQ(err, 0);

    mem.failReadsAfter(0);
    err = -1;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, kManyStrips - 1, &err), 0u);
    EXPECT_EQ(err, 1);
    EXPECT_TRUE(hasDiag(cap.errors(), "_TIFFPartialReadStripArray",
                        {"Cannot read offset/size"}))
        << joined(cap.errors());

    /* While the fault persists, every query fails again. */
    err = -1;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, kManyStrips - 1, &err), 0u);
    EXPECT_EQ(err, 1);

    mem.resetFaults();
    /* Once it has cleared, the same query reads the true offset. */
    err = -1;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, kManyStrips - 1, &err),
              base + static_cast<uint64_t>(kManyStrips - 1) * kManyWidth);
    EXPECT_EQ(err, 0);
    err = -1;
    EXPECT_EQ(TIFFGetStrileByteCountWithErr(tif, kManyStrips - 1, &err),
              kManyWidth);
    EXPECT_EQ(err, 0);

    /* Striles in untouched pages are unaffected. */
    err = -1;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, 1, &err), base + kManyWidth);
    EXPECT_EQ(err, 0);
    TIFFClose(tif);
}

} // namespace

/* ===================================================================== */
/* ported from test/defer_strile_loading.c                               */
/*                                                                       */
/* The 'D' (deferred strile loading) and 'O' (on-demand loading) open    */
/* flags, over classic and BigTIFF, striped and tiled, including a       */
/* 2-million-strip sparse file, with a raw cross-check that reads the    */
/* strile bytes straight from the underlying file contents.              */
/* ===================================================================== */

namespace
{

void runDeferStrileLoading(bool classic, int height, bool tiled)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        /* 'O' should be ignored in write mode. */
        TiffPtr tif = adopt(mem.open(classic ? "wDO" : "w8DO", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, height), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        if (tiled)
        {
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILEWIDTH, 16), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, 16), 1);
            for (int j = 0; j < (height + 15) / 16; j++)
            {
                unsigned char tilebuffer[256];
                memset(tilebuffer, (unsigned char)j, 256);
                ASSERT_EQ(TIFFWriteEncodedTile(t, (uint32_t)j, tilebuffer, 256),
                          256);
            }
        }
        else
        {
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
            for (int i = 0; i < height; i++)
            {
                unsigned char c = (unsigned char)i;
                ASSERT_EQ(TIFFWriteEncodedStrip(t, (uint32_t)i, &c, 1), 1);
                if (i == 1 && height > 100000)
                {
                    i = height - 2;
                }
            }
        }
    }

    /* The raw cross-check of the C program read the file with stdio; here
     * the underlying bytes are the fixture's buffer. */
    const std::vector<uint8_t> &raw = mem.data();

    for (int i = 0; i < 2; i++)
    {
        SCOPED_TRACE(i == 0 ? "rD" : "rO");
        TiffPtr tif = adopt(mem.open(i == 0 ? "rD" : "rO", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        if (tiled)
        {
            for (int j = 0; j < (height + 15) / 16; j++)
            {
                const unsigned char expected = (unsigned char)j;
                for (int retry = 0; retry < 2; retry++)
                {
                    unsigned char tilebuffer[256];
                    memset(tilebuffer, 0, 256);
                    ASSERT_EQ(
                        TIFFReadEncodedTile(t, (uint32_t)j, tilebuffer, 256),
                        256);
                    ASSERT_EQ(tilebuffer[0], expected) << "tile " << j;
                    ASSERT_EQ(tilebuffer[255], expected) << "tile " << j;
                }

                int err = 0;
                const uint64_t offset =
                    TIFFGetStrileOffsetWithErr(t, (uint32_t)j, &err);
                ASSERT_NE(offset, 0u);
                ASSERT_EQ(err, 0);
                const uint64_t size =
                    TIFFGetStrileByteCountWithErr(t, (uint32_t)j, &err);
                ASSERT_EQ(size, 256u);
                ASSERT_EQ(err, 0);

                ASSERT_LE(offset + 256, raw.size());
                unsigned char inputbuffer[256];
                memcpy(inputbuffer, raw.data() + offset, 256);
                unsigned char tilebuffer[256];
                memset(tilebuffer, 0, 256);
                ASSERT_EQ(TIFFReadFromUserBuffer(t, (uint32_t)j, inputbuffer,
                                                 256, tilebuffer, 256),
                          1);
                ASSERT_EQ(tilebuffer[0], expected) << "tile " << j;
                ASSERT_EQ(tilebuffer[255], expected) << "tile " << j;
            }
        }
        else
        {
            for (int j = 0; j < height; j++)
            {
                const unsigned char expected = (unsigned char)j;
                for (int retry = 0; retry < 2; retry++)
                {
                    unsigned char c = 0;
                    ASSERT_EQ(TIFFReadEncodedStrip(t, (uint32_t)j, &c, 1), 1);
                    ASSERT_EQ(c, expected) << "line " << j;
                }

                int err = 0;
                const uint64_t offset =
                    TIFFGetStrileOffsetWithErr(t, (uint32_t)j, &err);
                ASSERT_NE(offset, 0u);
                ASSERT_EQ(err, 0);
                const uint64_t size =
                    TIFFGetStrileByteCountWithErr(t, (uint32_t)j, &err);
                ASSERT_EQ(size, 1u);
                ASSERT_EQ(err, 0);

                ASSERT_LT(offset, raw.size());
                unsigned char inputbuffer[1] = {raw[(size_t)offset]};
                unsigned char tilebuffer[1] = {0};
                ASSERT_EQ(TIFFReadFromUserBuffer(t, (uint32_t)j, inputbuffer, 1,
                                                 tilebuffer, 1),
                          1);
                ASSERT_EQ(tilebuffer[0], expected) << "line " << j;

                if (j == 1 && height > 100000)
                {
                    j = height - 2;
                }
            }

            if (height > 100000)
            {
                /* A missing strip reads back as zero without an error. */
                int err = 0;
                EXPECT_EQ(TIFFGetStrileOffsetWithErr(t, 2, &err), 0u);
                EXPECT_EQ(err, 0);
                EXPECT_EQ(TIFFGetStrileByteCountWithErr(t, 2, &err), 0u);
                EXPECT_EQ(err, 0);
            }
        }

        /* An out-of-range strile index reports an error. */
        {
            int err = 0;
            EXPECT_EQ(TIFFGetStrileOffsetWithErr(t, 0xFFFFFFFFU, &err), 0u);
            EXPECT_EQ(err, 1);
            EXPECT_EQ(TIFFGetStrileByteCountWithErr(t, 0xFFFFFFFFU, &err), 0u);
            EXPECT_EQ(err, 1);
        }

        /* The whole offset and byte-count arrays stay consistent. */
        {
            toff_t *offsets = nullptr;
            toff_t *bytecounts = nullptr;
            ASSERT_EQ(TIFFGetField(
                          t, tiled ? TIFFTAG_TILEOFFSETS : TIFFTAG_STRIPOFFSETS,
                          &offsets),
                      1);
            ASSERT_NE(offsets, nullptr);
            ASSERT_EQ(TIFFGetField(t,
                                   tiled ? TIFFTAG_TILEBYTECOUNTS
                                         : TIFFTAG_STRIPBYTECOUNTS,
                                   &bytecounts),
                      1);
            ASSERT_NE(bytecounts, nullptr);
            if (tiled)
            {
                EXPECT_EQ(bytecounts[0], 256u);
            }
            else
            {
                EXPECT_EQ(bytecounts[0], 1u);
                if (height > 1 && height <= 100000)
                {
                    EXPECT_EQ(offsets[1], offsets[0] + (toff_t)1);
                    EXPECT_EQ(offsets[height - 1],
                              offsets[0] + (toff_t)(height - 1));
                }
                EXPECT_EQ(bytecounts[height - 1], 1u);
            }
        }
    }
}

} // namespace

TEST(DeferStrileLoading, AllConfigurations)
{
    for (const bool classic : {true, false})
    {
        SCOPED_TRACE(classic ? "classic" : "bigtiff");
        for (const bool tiled : {false, true})
        {
            SCOPED_TRACE(tiled ? "tiled" : "striped");
            for (const int height : {1, 8192})
            {
                SCOPED_TRACE("height " + std::to_string(height));
                ASSERT_NO_FATAL_FAILURE(
                    runDeferStrileLoading(classic, height, tiled));
            }
        }
        /* The 2-million-strip sparse file: slow but bounded. */
        SCOPED_TRACE("sparse 2000000");
        ASSERT_NO_FATAL_FAILURE(runDeferStrileLoading(classic, 2000000, false));
    }
}

namespace
{

struct VirtualSparseSource
{
    std::vector<uint8_t> head;
    uint64_t virtualSize = 0;
    uint64_t pos = 0;
};

tmsize_t virtualSparseRead(thandle_t h, void *buf, tmsize_t size)
{
    auto *src = static_cast<VirtualSparseSource *>(h);
    if (size < 0 || src->pos >= src->virtualSize)
    {
        return 0;
    }
    const uint64_t avail = src->virtualSize - src->pos;
    const uint64_t req = static_cast<uint64_t>(size);
    const uint64_t n = std::min(req, avail);
    auto *dst = static_cast<uint8_t *>(buf);
    if (src->pos < src->head.size())
    {
        const uint64_t fromHead =
            std::min<uint64_t>(n, src->head.size() - src->pos);
        std::memcpy(dst, src->head.data() + static_cast<size_t>(src->pos),
                    static_cast<size_t>(fromHead));
        if (n > fromHead)
        {
            std::memset(dst + static_cast<size_t>(fromHead), 0,
                        static_cast<size_t>(n - fromHead));
        }
    }
    else
    {
        std::memset(dst, 0, static_cast<size_t>(n));
    }
    src->pos += n;
    return static_cast<tmsize_t>(n);
}

tmsize_t virtualSparseWrite(thandle_t, void *, tmsize_t) { return -1; }

toff_t virtualSparseSeek(thandle_t h, toff_t off, int whence)
{
    auto *src = static_cast<VirtualSparseSource *>(h);
    uint64_t next;
    if (whence == SEEK_SET)
    {
        next = off;
    }
    else if (whence == SEEK_CUR)
    {
        next = src->pos + off;
    }
    else if (whence == SEEK_END)
    {
        next = src->virtualSize + off;
    }
    else
    {
        return static_cast<toff_t>(-1);
    }
    src->pos = next;
    return next;
}

int virtualSparseClose(thandle_t) { return 0; }

toff_t virtualSparseSize(thandle_t h)
{
    return static_cast<VirtualSparseSource *>(h)->virtualSize;
}

int virtualSparseMap(thandle_t, void **, toff_t *) { return 0; }

void virtualSparseUnmap(thandle_t, void *, toff_t) {}

} // namespace

TEST(DeferStrileLoading, OversizedStrileArrayGrowthRejected)
{
    /* Build a minimal Classic TIFF whose StripOffsets and StripByteCounts
     * declare 0x20000000 strips backed by a virtual 3 GiB file.  Fetching
     * strip 0 allocates the initial 8 MiB strile arrays; requesting strip
     * 0x08000000 then attempts to grow each array past 2 GiB (INT32_MAX). */
    constexpr uint32_t kStripCount = 0x20000000U;
    constexpr uint32_t kHugeStrile = 0x08000000U;
    constexpr uint64_t kGrownBytes = static_cast<uint64_t>(sizeof(uint64_t)) *
                                     (static_cast<uint64_t>(kHugeStrile) + 1U) *
                                     2U;

    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const std::vector<uint8_t> offsetBytes = {0x08, 0x00, 0x00, 0x00,
                                              0x08, 0x00, 0x00, 0x00};
    const std::vector<uint8_t> countBytes = {0x01, 0x00, 0x00, 0x00,
                                             0x01, 0x00, 0x00, 0x00};
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kStripCount}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        RawTiff::entryRaw(TIFFTAG_STRIPOFFSETS, TIFF_LONG, kStripCount,
                          offsetBytes),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG, kStripCount,
                          countBytes),
    });

    VirtualSparseSource src;
    src.head = raw.bytes();
    src.virtualSize = uint64_t{3} << 30;

    ErrorCapture cap;
    TiffPtr tif = adopt(TIFFClientOpenExt("virtual-strile-growth", "rO", &src,
                                          virtualSparseRead, virtualSparseWrite,
                                          virtualSparseSeek, virtualSparseClose,
                                          virtualSparseSize, virtualSparseMap,
                                          virtualSparseUnmap, cap.options()));
    ASSERT_NE(tif, nullptr) << joined(cap.errors());

    int err = 0;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif.get(), 0, &err), 8u);
    EXPECT_EQ(err, 0);

    if (kGrownBytes <= static_cast<uint64_t>(TIFF_TMSIZE_T_MAX))
    {
        GTEST_SKIP() << "grown strile array fits in tmsize_t on this platform";
    }

    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif.get(), kHugeStrile, &err), 0u);
    EXPECT_EQ(err, 1);
    EXPECT_TRUE(hasDiag(cap.errors(), "_TIFFFetchStrileValue",
                        {"Cannot allocate strip offset and bytecount arrays"}))
        << joined(cap.errors());
}
