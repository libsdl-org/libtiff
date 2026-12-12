/*
 * Black-box tests of the Deflate (zip) codec (tif_zip.c) through the
 * public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  The codec has two sub-codec flavours: plain zlib, and
 * libdeflate (LIBDEFLATE_SUPPORT) which handles whole-strip/tile encode
 * and decode while zlib remains the fallback for streaming (scanline)
 * access.  zlib and libdeflate produce different (both valid) compressed
 * streams and different diagnostics on some error paths, so these tests
 * never pin exact encoder output bytes, and error-path assertions are
 * limited to the contract common to both flavours; flavour-sensitive
 * expectations are noted in comments.
 *
 * Deterministic decoder input is hand-built from deflate "stored"
 * (uncompressed) blocks in a zlib wrapper, whose bytes are fixed by
 * RFC 1950/1951 and therefore decode identically under either inflater.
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
class Zip : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE))
        {
            GTEST_SKIP() << "Deflate codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale Deflate image.
void setFields(TIFF *tif, uint32_t width, uint32_t length,
               uint32_t rowsPerStrip,
               uint16_t compression = COMPRESSION_ADOBE_DEFLATE)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, compression), 1);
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

// Adler-32 of `data`, as used by the zlib stream trailer (RFC 1950).
uint32_t adler32(const std::vector<uint8_t> &data)
{
    uint32_t a = 1;
    uint32_t b = 0;
    for (uint8_t byte : data)
    {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

/*
 * Wrap `payload` in a zlib stream of deflate "stored" (BTYPE=00) blocks.
 * Stored blocks copy the payload verbatim, so the whole stream is fixed
 * by the spec and decodes identically under zlib and libdeflate.
 */
std::vector<uint8_t> zlibStored(const std::vector<uint8_t> &payload)
{
    /* CMF/FLG: 32K window deflate, fastest-compression hint, no preset
     * dictionary; (0x78 * 256 + 0x01) % 31 == 0 as required. */
    std::vector<uint8_t> out = {0x78, 0x01};
    size_t pos = 0;
    do
    {
        const size_t n = std::min<size_t>(payload.size() - pos, 65535);
        const bool final = pos + n == payload.size();
        out.push_back(final ? 0x01 : 0x00);            /* BFINAL, BTYPE=00 */
        out.push_back(static_cast<uint8_t>(n & 0xFF)); /* LEN, LE */
        out.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(~n & 0xFF)); /* NLEN */
        out.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
        out.insert(out.end(), payload.begin() + static_cast<ptrdiff_t>(pos),
                   payload.begin() + static_cast<ptrdiff_t>(pos + n));
        pos += n;
    } while (pos < payload.size());
    const uint32_t sum = adler32(payload); /* trailer, big-endian */
    out.push_back(static_cast<uint8_t>(sum >> 24));
    out.push_back(static_cast<uint8_t>(sum >> 16));
    out.push_back(static_cast<uint8_t>(sum >> 8));
    out.push_back(static_cast<uint8_t>(sum));
    return out;
}

// Build a one-IFD Deflate file around a hand-assembled strip.
void buildZipFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                  uint32_t width, uint32_t length, uint32_t rowsPerStrip,
                  uint32_t byteCount)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_ADOBE_DEFLATE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {rowsPerStrip}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {byteCount}),
    });
    mem.data() = raw.bytes();
}

void buildZipFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                  uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    buildZipFile(mem, strip, width, length, rowsPerStrip,
                 static_cast<uint32_t>(strip.size()));
}

// Write `pixels` as a single-strip image and close the file.
void writeZipImage(MemoryTiff &mem, const std::vector<uint8_t> &pixels,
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

TEST_F(Zip, CodecsAreRegistered)
{
    /* Both compression codes, the legacy private code (32946) and the
     * Adobe one (8), are backed by the same codec module. */
    const TIFFCodec *adobe = TIFFFindCODEC(COMPRESSION_ADOBE_DEFLATE);
    ASSERT_NE(adobe, nullptr);
    EXPECT_STREQ(adobe->name, "AdobeDeflate");
    const TIFFCodec *legacy = TIFFFindCODEC(COMPRESSION_DEFLATE);
    ASSERT_NE(legacy, nullptr);
    EXPECT_STREQ(legacy->name, "Deflate");
}

TEST_F(Zip, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* The anti-decompression-bomb heuristic for zlib streams. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 1032u);
    TIFFClose(tif);
}

TEST_F(Zip, DefaultCodecTagValuesArePinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    int quality = 42;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ZIPQUALITY, &quality), 1);
    EXPECT_EQ(quality, -1); /* Z_DEFAULT_COMPRESSION */
    /* The default sub-codec is build-dependent: libdeflate when the
     * library was built with it, zlib otherwise. */
    int subcodec = 42;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_DEFLATE_SUBCODEC, &subcodec), 1);
    EXPECT_TRUE(subcodec == DEFLATE_SUBCODEC_ZLIB ||
                subcodec == DEFLATE_SUBCODEC_LIBDEFLATE)
        << subcodec;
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

class ZipFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE))
        {
            GTEST_SKIP() << "Deflate codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, ZipFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(ZipFormat, MultiStripRoundTrip)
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
    EXPECT_EQ(compression, COMPRESSION_ADOBE_DEFLATE);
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

TEST_F(Zip, LegacyDeflateWriteWarnsAndRoundTrips)
{
    /* The legacy, pre-Adobe compression code (32946) still encodes and
     * decodes, but writing a directory with it warns that the Adobe
     * code is more widely supported. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    ErrorCapture writeCapture;
    TIFF *w = mem.open("wl", writeCapture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength, COMPRESSION_DEFLATE);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);
    EXPECT_TRUE(writeCapture.errors().empty());
    ASSERT_EQ(writeCapture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(writeCapture.warnings()[0], "TIFFWriteDirectorySec",
                       {"legacy Deflate", "COMPRESSION_ADOBE_DEFLATE"}));

    ErrorCapture readCapture;
    TIFF *r = mem.open("r", readCapture.options());
    ASSERT_NE(r, nullptr);
    uint16_t compression = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_DEFLATE); /* kept, not rewritten */
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    /* Reading the legacy code is silent. */
    EXPECT_TRUE(readCapture.errors().empty());
    EXPECT_TRUE(readCapture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zip, ZipQualityLevelsRoundTrip)
{
    /* Levels 1 and 9 are plain zlib levels; 10..12 are accepted for
     * libdeflate and are capped to 9 when zlib does the encoding.  The
     * compressed streams differ between flavours, so only the round
     * trip is asserted, never the encoded bytes. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    for (int level : {1, 9, 12})
    {
        SCOPED_TRACE(level);
        MemoryTiff mem;
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kLength);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_ZIPQUALITY, level), 1);
        int quality = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZIPQUALITY, &quality), 1);
        EXPECT_EQ(quality, level); /* reported uncapped */
        ASSERT_EQ(TIFFWriteEncodedStrip(w, 0,
                                        const_cast<uint8_t *>(pixels.data()),
                                        static_cast<tmsize_t>(pixels.size())),
                  static_cast<tmsize_t>(pixels.size()));
        TIFFClose(w);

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

TEST_F(Zip, ZipQualityRangeIsValidated)
{
    /* The accepted range is [-1, 12] in every build: the libdeflate
     * maximum is part of the tag's contract even when the library was
     * built with zlib only (the level is capped at encode time). */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);

    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZIPQUALITY, -1), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZIPQUALITY, 12), 1);
    EXPECT_TRUE(capture.errors().empty());

    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZIPQUALITY, -2), 0);
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPVSetField",
                       {"Invalid ZipQuality value"}));
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ZIPQUALITY, 13), 0);
    ASSERT_EQ(capture.errors().size(), 2u);

    /* A rejected value is not stored: the last accepted level stays in
     * effect (#1023). */
    int quality = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ZIPQUALITY, &quality), 1);
    EXPECT_EQ(quality, 12);
    TIFFClose(tif);
}

TEST_F(Zip, InvalidSubcodecIsRejected)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1);
    /* Only DEFLATE_SUBCODEC_ZLIB and DEFLATE_SUBCODEC_LIBDEFLATE are
     * valid.  (Setting LIBDEFLATE is itself rejected in zlib-only
     * builds, so it is not asserted here.) */
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_DEFLATE_SUBCODEC, DEFLATE_SUBCODEC_ZLIB), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_DEFLATE_SUBCODEC, 2), 0);
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPVSetField",
                       {"Invalid DeflateCodec value"}));
    /* The rejected value is not stored (#1023). */
    int subcodec = -1;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_DEFLATE_SUBCODEC, &subcodec), 1);
    EXPECT_EQ(subcodec, DEFLATE_SUBCODEC_ZLIB);
    TIFFClose(tif);
}

TEST_F(Zip, ZlibSubcodecRoundTrip)
{
    /* Forcing the zlib sub-codec is valid in every build, and in a
     * libdeflate build exercises the zlib whole-strip path. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_DEFLATE_SUBCODEC, DEFLATE_SUBCODEC_ZLIB),
              1);
    int subcodec = -1;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_DEFLATE_SUBCODEC, &subcodec), 1);
    EXPECT_EQ(subcodec, DEFLATE_SUBCODEC_ZLIB);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_DEFLATE_SUBCODEC, DEFLATE_SUBCODEC_ZLIB),
              1);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Zip, HorizontalPredictorRoundTrip)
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

TEST_F(Zip, StoredBlockStreamDecodesExactly)
{
    /* A hand-built zlib stream of stored blocks decodes to exactly the
     * payload bytes under either inflater. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    buildZipFile(mem, zlibStored(pixels), kWidth, kLength, kLength);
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

TEST_F(Zip, ShortStreamFailsWithError)
{
    /* A valid, complete zlib stream holding fewer bytes than the strip
     * needs.  The two flavours differ here: zlib reports "Not enough
     * data" and keeps the decoded prefix, zeroing only the remainder,
     * while libdeflate reports a decoding error and zeroes the whole
     * buffer.  Only the common contract is asserted: the read fails,
     * an error is reported by ZIPDecode, and the bytes beyond the
     * supplied data are zeroed, not stale. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> half = patternPixels(kWidth);

    MemoryTiff mem;
    buildZipFile(mem, zlibStored(half), kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (size_t i = half.size(); i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPDecode", {}));
    TIFFClose(r);
}

TEST_F(Zip, ShortStreamZlibSubcodecKeepsPrefixAndZeroFills)
{
    /* The same short stream read with the zlib sub-codec forced, which
     * is deterministic in every build: the decoded prefix is kept, the
     * remainder is zeroed, and the shortfall is diagnosed. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> half = patternPixels(kWidth);

    MemoryTiff mem;
    buildZipFile(mem, zlibStored(half), kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_DEFLATE_SUBCODEC, DEFLATE_SUBCODEC_ZLIB),
              1);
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
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPDecode", {"Not enough data"}));
    TIFFClose(r);
}

TEST_F(Zip, GarbageStreamFailsAndZeroFills)
{
    /* Bytes that are not a zlib stream (bad header).  Both flavours
     * fail the read, report through ZIPDecode and zero the whole
     * output buffer; the message wording differs between them. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                          0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

    MemoryTiff mem;
    buildZipFile(mem, garbage, kWidth, kLength, kLength);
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
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPDecode", {}));
    TIFFClose(r);
}

TEST_F(Zip, TruncatedStreamFailsDecode)
{
    /* A stored block cut mid-payload (no block end, no Adler-32).
     * Both flavours fail the read with a ZIPDecode error; what ends up
     * in the buffer before the failure differs (zlib copies the bytes
     * it saw, libdeflate zeroes everything), so only the tail beyond
     * the truncation point is asserted zero. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);
    std::vector<uint8_t> wire = zlibStored(pixels);
    wire.resize(2 + 5 + 4); /* header, block header, 4 payload bytes */

    MemoryTiff mem;
    buildZipFile(mem, wire, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (size_t i = 4; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0) << i;
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPDecode", {}));
    TIFFClose(r);
}

TEST_F(Zip, ZeroByteCountStripFailsToRead)
{
    /* A zero strip byte count is rejected before the codec runs, so
     * the output buffer is not touched. */
    MemoryTiff mem;
    buildZipFile(mem, {}, 8, 1, 1, 0);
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

TEST_F(Zip, ScanlineReadsFromMultiRowStrip)
{
    /* Scanline reads decode a row at a time, which always uses the
     * zlib streaming path, even in a libdeflate build. */
    constexpr uint32_t kWidth = 17;
    constexpr uint32_t kLength = 5;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeZipImage(mem, pixels, kWidth, kLength);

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

TEST_F(Zip, ScanlineFailureIsStickyWithinStrip)
{
    /* Once a scanline decode fails, further reads in the same strip
     * are refused with a "previous error" diagnostic rather than
     * decoding garbage. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02,
                                          0x03, 0x04, 0x05, 0x06, 0x07, 0x08};

    MemoryTiff mem;
    buildZipFile(mem, garbage, kWidth, kLength, kLength);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> row(kWidth, 0xAA);
    EXPECT_EQ(TIFFReadScanline(r, row.data(), 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "ZIPDecode", {}));

    const size_t errorsAfterFirst = capture.errors().size();
    EXPECT_EQ(TIFFReadScanline(r, row.data(), 1, 0), -1);
    ASSERT_GT(capture.errors().size(), errorsAfterFirst);
    EXPECT_TRUE(capture.errorsContain("previous error"));
    TIFFClose(r);
}

TEST_F(Zip, PartialEncodedStripReadReturnsPrefix)
{
    /* TIFFReadEncodedStrip with a buffer smaller than the decoded
     * strip returns just that many bytes.  A partial request can never
     * use libdeflate (which needs the whole strip), so this is the
     * zlib path in every build. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels =
        patternPixels(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    writeZipImage(mem, pixels, kWidth, kLength);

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

TEST_F(Zip, SixteenBitSamplesRoundTripBothOrders)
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

TEST_F(Zip, WriteFaultFailsEncodedStrip)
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

/* ported from test/test_deflate_extra_data.c
 *
 * A stored zlib block that expands to more bytes than the strip holds:
 * the libdeflate fast path must still fill the whole strip with the
 * decoded data rather than leaving part of it uninitialized. */
TEST_F(Zip, LibdeflateStreamWithExtraDataFillsTheWholeStrip)
{
    /* A stored zlib block that expands to 64 'A' bytes. */
    static const unsigned char kOversizedStream[] = {
        0x78, 0x01, 0x01, 0x40, 0x00, 0xbf, 0xff, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
        0x41, 0x41, 0x41, 0x41, 0x41, 0x10, 0x7e, 0x10, 0x41,
    };

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TIFF *w = mem.open("w", cap.options());
        ASSERT_NE(w, nullptr);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, 16), 1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, 2), 1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_ROWSPERSTRIP, 2), 1);
        ASSERT_EQ(
            TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE), 1);
        ASSERT_EQ(TIFFWriteRawStrip(
                      w, 0, const_cast<unsigned char *>(kOversizedStream),
                      (tmsize_t)sizeof(kOversizedStream)),
                  (tmsize_t)sizeof(kOversizedStream));
        TIFFClose(w);
    }

    TIFF *r = mem.open("r", cap.options());
    ASSERT_NE(r, nullptr);
    /* Skip when this build does not contain the affected fast path. */
    if (!TIFFSetField(r, TIFFTAG_DEFLATE_SUBCODEC, DEFLATE_SUBCODEC_LIBDEFLATE))
    {
        TIFFClose(r);
        GTEST_SKIP() << "libdeflate subcodec not available";
    }
    unsigned char strip[32];
    memset(strip, 0xaa, sizeof(strip));
    const tmsize_t size =
        TIFFReadEncodedStrip(r, 0, strip, (tmsize_t)sizeof(strip));
    TIFFClose(r);
    ASSERT_EQ(size, (tmsize_t)sizeof(strip));
    for (size_t i = 0; i < sizeof(strip); ++i)
    {
        ASSERT_EQ(strip[i], 'A')
            << "decoded strip differs at offset " << i
            << (strip[i] == 0xaa ? " (uninitialized)" : "");
    }
}
