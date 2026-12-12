/*
 * Black-box tests of the LERC codec (tif_lerc.c) through the public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  The compression itself is performed by the external
 * liblerc, whose encoded bytes and message wording vary between
 * versions, so unlike the byte-oriented codec suites nothing here pins
 * encoder output bytes or liblerc-generated text.  What is pinned is
 * libtiff's own contract: the accepted sample formats, the codec
 * pseudo-tags, lossless round trips at the default MAXZERROR of 0, the
 * error bound at a nonzero MAXZERROR, and the diagnostics tif_lerc.c
 * itself reports (checked by module name and discriminating phrase).
 *
 * Decoder robustness is tested with hand-assembled files (RawTiff)
 * carrying garbage, truncated or transplanted LERC blobs, which the
 * library's writer could not produce.
 */

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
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
class Lerc : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LERC))
        {
            GTEST_SKIP() << "LERC codec not configured";
        }
    }
};

// Set the fields of a greyscale (or RGB, for samplesPerPixel 3) LERC image.
void setFields(TIFF *tif, uint32_t width, uint32_t length,
               uint32_t rowsPerStrip, uint16_t bitsPerSample,
               uint16_t sampleFormat, uint16_t samplesPerPixel = 1,
               uint16_t planarConfig = PLANARCONFIG_CONTIG)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, sampleFormat), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           samplesPerPixel == 3 ? PHOTOMETRIC_RGB
                                                : PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, planarConfig), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LERC), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// Deterministic, varied sample values of any supported element type.
template <typename T> std::vector<T> makePixels(size_t count)
{
    std::vector<T> pixels(count);
    for (size_t i = 0; i < count; i++)
    {
        if constexpr (std::is_floating_point_v<T>)
        {
            pixels[i] =
                static_cast<T>(i) * static_cast<T>(0.25) - static_cast<T>(100);
        }
        else
        {
            pixels[i] = static_cast<T>(i * 2654435761u + 12345u);
        }
    }
    return pixels;
}

/*
 * Write `pixels` as a single-strip greyscale image and read it back.
 * maxZError 0 keeps the codec's default; additionalCompression -1 keeps
 * LERC_ADD_COMPRESSION_NONE.
 */
template <typename T>
std::vector<T> stripRoundTrip(MemoryTiff &mem, ErrorCapture &capture,
                              const std::vector<T> &pixels, uint32_t width,
                              uint32_t length, uint16_t sampleFormat,
                              double maxZError = 0.0,
                              int additionalCompression = -1)
{
    std::vector<T> out;
    const tmsize_t nbytes =
        static_cast<tmsize_t>(pixels.size()) * static_cast<tmsize_t>(sizeof(T));

    TIFF *w = mem.open("w", capture.options());
    EXPECT_NE(w, nullptr);
    if (w == nullptr)
    {
        return out;
    }
    setFields(w, width, length, length, static_cast<uint16_t>(sizeof(T) * 8),
              sampleFormat);
    if (maxZError != 0.0)
    {
        EXPECT_EQ(TIFFSetField(w, TIFFTAG_LERC_MAXZERROR, maxZError), 1);
    }
    if (additionalCompression >= 0)
    {
        EXPECT_EQ(TIFFSetField(w, TIFFTAG_LERC_ADD_COMPRESSION,
                               additionalCompression),
                  1);
    }
    std::vector<T> src = pixels; /* the writer may alter its input */
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, src.data(), nbytes), nbytes);
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return out;
    }
    out.resize(pixels.size());
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), nbytes), nbytes);
    TIFFClose(r);
    return out;
}

template <typename T> void expectLosslessRoundTrip(uint16_t sampleFormat)
{
    constexpr uint32_t kDim = 8;
    MemoryTiff mem;
    ErrorCapture capture;
    const std::vector<T> pixels = makePixels<T>(kDim * kDim);
    const std::vector<T> out =
        stripRoundTrip(mem, capture, pixels, kDim, kDim, sampleFormat);
    ASSERT_EQ(out.size(), pixels.size());
    EXPECT_EQ(std::memcmp(out.data(), pixels.data(), pixels.size() * sizeof(T)),
              0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

// Encode an 8-bit greyscale image and return the raw LERC blob of strip 0.
std::vector<uint8_t> encodeLercStrip(MemoryTiff &mem,
                                     const std::vector<uint8_t> &pixels,
                                     uint32_t width, uint32_t length)
{
    TIFF *tif = mem.open("wl");
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    setFields(tif, width, length, length, 8, SAMPLEFORMAT_UINT);
    std::vector<uint8_t> src = pixels;
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0, src.data(),
                                    static_cast<tmsize_t>(src.size())),
              static_cast<tmsize_t>(src.size()));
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

// Build a one-IFD 8-bit greyscale LERC file around a hand-assembled strip.
void buildLercFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint32_t rowsPerStrip)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LERC}),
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

TEST_F(Lerc, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_LERC);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "LERC");

    /* tif_lerc.c deliberately defines no maximum compression ratio (the
     * real ratio can reach millions), so the anti-decompression-bomb
     * heuristic reports 0, "unknown". */
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 8, 8, 8, SAMPLEFORMAT_UINT);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 0u);
    TIFFClose(tif);
}

/*
 * GetLercDataType() accepts exactly the 8/16/32-bit signed and unsigned
 * integer formats and 32/64-bit IEEE floats.  At the default MAXZERROR
 * of 0 every one of them round-trips bit-exactly, floats included.
 */
TEST_F(Lerc, AllSupportedSampleTypesRoundTripLosslessly)
{
    {
        SCOPED_TRACE("int8");
        expectLosslessRoundTrip<int8_t>(SAMPLEFORMAT_INT);
    }
    {
        SCOPED_TRACE("uint8");
        expectLosslessRoundTrip<uint8_t>(SAMPLEFORMAT_UINT);
    }
    {
        SCOPED_TRACE("int16");
        expectLosslessRoundTrip<int16_t>(SAMPLEFORMAT_INT);
    }
    {
        SCOPED_TRACE("uint16");
        expectLosslessRoundTrip<uint16_t>(SAMPLEFORMAT_UINT);
    }
    {
        SCOPED_TRACE("int32");
        expectLosslessRoundTrip<int32_t>(SAMPLEFORMAT_INT);
    }
    {
        SCOPED_TRACE("uint32");
        expectLosslessRoundTrip<uint32_t>(SAMPLEFORMAT_UINT);
    }
    {
        SCOPED_TRACE("float32");
        expectLosslessRoundTrip<float>(SAMPLEFORMAT_IEEEFP);
    }
    {
        SCOPED_TRACE("float64");
        expectLosslessRoundTrip<double>(SAMPLEFORMAT_IEEEFP);
    }
}

TEST_F(Lerc, UnsupportedSampleTypesAreRejectedOnWrite)
{
    struct Case
    {
        const char *name;
        uint16_t bitsPerSample;
        uint16_t sampleFormat;
    };
    const Case cases[] = {
        {"1-bit bilevel", 1, SAMPLEFORMAT_UINT},
        {"64-bit integer", 64, SAMPLEFORMAT_INT},
        {"16-bit float", 16, SAMPLEFORMAT_IEEEFP},
    };

    for (const Case &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("w", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, 8, 8, 8, c.bitsPerSample, c.sampleFormat);
        const tmsize_t stripBytes = TIFFStripSize(w);
        ASSERT_GT(stripBytes, 0);
        std::vector<uint8_t> data(static_cast<size_t>(stripBytes), 0x5A);
        EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, data.data(), stripBytes),
                  static_cast<tmsize_t>(-1));
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "GetLercDataType",
                           {"Unsupported combination"}));
        TIFFClose(w);
    }
}

TEST_F(Lerc, FloatMaxZErrorBoundsTheErrorAndQuantizes)
{
    constexpr uint32_t kDim = 32;
    constexpr double kMaxZError = 0.5;
    std::vector<float> pixels(static_cast<size_t>(kDim) * kDim);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = -30.0f + 0.1f * static_cast<float>(i);
    }

    MemoryTiff mem;
    ErrorCapture capture;
    const std::vector<float> out = stripRoundTrip(
        mem, capture, pixels, kDim, kDim, SAMPLEFORMAT_IEEEFP, kMaxZError);
    ASSERT_EQ(out.size(), pixels.size());

    size_t changed = 0;
    for (size_t i = 0; i < pixels.size(); i++)
    {
        EXPECT_LE(std::fabs(static_cast<double>(out[i]) -
                            static_cast<double>(pixels[i])),
                  kMaxZError + 1e-6)
            << i;
        if (std::bit_cast<uint32_t>(out[i]) !=
            std::bit_cast<uint32_t>(pixels[i]))
        {
            changed++;
        }
    }
    /* Values spaced 0.1 apart cannot all survive quantization to a grid
     * coarse enough for a 0.5 error bound, so the round trip is lossy. */
    EXPECT_GT(changed, 0u);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

TEST_F(Lerc, IntegerMaxZErrorStaysWithinBound)
{
    constexpr uint32_t kDim = 16;
    const std::vector<uint16_t> pixels =
        makePixels<uint16_t>(static_cast<size_t>(kDim) * kDim);

    {
        /* A nonzero MAXZERROR is honoured for integer data too, not
         * ignored: the bound applies as for floats.  Below 0.5 it
         * forces exactness, since the decoded samples are integers. */
        MemoryTiff mem;
        ErrorCapture capture;
        const std::vector<uint16_t> out = stripRoundTrip(
            mem, capture, pixels, kDim, kDim, SAMPLEFORMAT_UINT, 0.4);
        ASSERT_EQ(out.size(), pixels.size());
        EXPECT_EQ(std::memcmp(out.data(), pixels.data(),
                              pixels.size() * sizeof(uint16_t)),
                  0);
        EXPECT_TRUE(capture.errors().empty());
    }

    {
        MemoryTiff mem;
        ErrorCapture capture;
        const std::vector<uint16_t> out = stripRoundTrip(
            mem, capture, pixels, kDim, kDim, SAMPLEFORMAT_UINT, 8.0);
        ASSERT_EQ(out.size(), pixels.size());
        for (size_t i = 0; i < pixels.size(); i++)
        {
            EXPECT_LE(std::fabs(static_cast<double>(out[i]) -
                                static_cast<double>(pixels[i])),
                      8.0)
                << i;
        }
        EXPECT_TRUE(capture.errors().empty());
    }
}

TEST_F(Lerc, PseudoTagDefaultsSetGetAndValidation)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 8, 8, 8, SAMPLEFORMAT_UINT);

    /* Defaults. */
    int version = -1;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_VERSION, &version), 1);
    EXPECT_EQ(version, LERC_VERSION_2_4);
    int addComp = -1;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_ADD_COMPRESSION, &addComp), 1);
    EXPECT_EQ(addComp, LERC_ADD_COMPRESSION_NONE);
    double maxZError = -1.0;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_MAXZERROR, &maxZError), 1);
    EXPECT_DOUBLE_EQ(maxZError, 0.0);
    int zipQuality = 0;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZIPQUALITY, &zipQuality), 1);
    EXPECT_EQ(zipQuality, -1); /* Z_DEFAULT_COMPRESSION */

    /* Set/get. */
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_LERC_MAXZERROR, 0.25), 1);
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_MAXZERROR, &maxZError), 1);
    EXPECT_DOUBLE_EQ(maxZError, 0.25);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_LERC_VERSION, LERC_VERSION_2_4), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_ZIPQUALITY, 9), 1);
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZIPQUALITY, &zipQuality), 1);
    EXPECT_EQ(zipQuality, 9);

    /* The LercParameters directory tag carries version and additional
     * compression together, and updates both pseudo-tags. */
    int params[2] = {LERC_VERSION_2_4, LERC_ADD_COMPRESSION_DEFLATE};
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_LERC_PARAMETERS, 2, params), 1);
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_ADD_COMPRESSION, &addComp), 1);
    EXPECT_EQ(addComp, LERC_ADD_COMPRESSION_DEFLATE);

    /* Invalid values are rejected and leave the previous value. */
    EXPECT_EQ(TIFFSetField(w, TIFFTAG_LERC_VERSION, 999), 0);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors().back(), "LERCVSetField",
                       {"Invalid value for LercVersion"}));
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_VERSION, &version), 1);
    EXPECT_EQ(version, LERC_VERSION_2_4);

    EXPECT_EQ(TIFFSetField(w, TIFFTAG_LERC_ADD_COMPRESSION, 3), 0);
    EXPECT_TRUE(isDiag(capture.errors().back(), "LERCVSetField",
                       {"Invalid value for LercAdditionalCompression"}));
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_LERC_ADD_COMPRESSION, &addComp), 1);
    EXPECT_EQ(addComp, LERC_ADD_COMPRESSION_DEFLATE);

    int shortParams[1] = {LERC_VERSION_2_4};
    EXPECT_EQ(TIFFSetField(w, TIFFTAG_LERC_PARAMETERS, 1, shortParams), 0);
    EXPECT_TRUE(isDiag(capture.errors().back(), "LERCVSetField",
                       {"Invalid count for LercParameters"}));

    EXPECT_EQ(TIFFSetField(w, TIFFTAG_ZIPQUALITY, 13), 0);
    EXPECT_TRUE(isDiag(capture.errors().back(), "LERCVSetField",
                       {"Invalid ZipQuality value"}));
    /* The rejected ZipQuality is not stored, so the previous level stays
     * in effect (#1023). */
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZIPQUALITY, &zipQuality), 1);
    EXPECT_EQ(zipQuality, 9);

    if (TIFFIsCODECConfigured(COMPRESSION_ZSTD))
    {
        int level = 0;
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZSTD_LEVEL, &level), 1);
        EXPECT_EQ(level, 9); /* the codec's default */
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_ZSTD_LEVEL, 5), 1);
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZSTD_LEVEL, &level), 1);
        EXPECT_EQ(level, 5);
        /* An out-of-range zstd level is stored with a warning, as in the
         * ZSTD codec; libzstd clamps the level when compressing. */
        EXPECT_EQ(TIFFSetField(w, TIFFTAG_ZSTD_LEVEL, 1000), 1);
        ASSERT_FALSE(capture.warnings().empty());
        EXPECT_TRUE(
            isDiag(capture.warnings().back(), "LERCVSetField", {"ZSTD_LEVEL"}));
        ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZSTD_LEVEL, &level), 1);
        EXPECT_EQ(level, 1000);
        ASSERT_EQ(TIFFSetField(w, TIFFTAG_ZSTD_LEVEL, 9), 1);
    }

    /* The handle is still usable for writing after the rejections. */
    std::vector<uint8_t> pixels = makePixels<uint8_t>(64);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), 64), 64);
    TIFFClose(w);
}

TEST_F(Lerc, RejectedZipQualityDoesNotBreakDeflateWrites)
{
    /* Regression test for #1023: a ZipQuality rejected by TIFFSetField()
     * used to be stored anyway, after which every DEFLATE-compressed
     * write failed with "Cannot allocate compressor" (libdeflate) or used
     * the rejected level (zlib). */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, 8, 8, 8, 8, SAMPLEFORMAT_UINT);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_LERC_ADD_COMPRESSION,
                           LERC_ADD_COMPRESSION_DEFLATE),
              1);

    EXPECT_EQ(TIFFSetField(w, TIFFTAG_ZIPQUALITY, 9999), 0);
    ASSERT_EQ(capture.errors().size(), 1u);
    int zipQuality = 0;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_ZIPQUALITY, &zipQuality), 1);
    EXPECT_EQ(zipQuality, -1); /* the default is kept */

    std::vector<uint8_t> pixels = makePixels<uint8_t>(64);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), 64), 64);
    EXPECT_EQ(capture.errors().size(), 1u);
    ASSERT_TRUE(TIFFWriteDirectory(w));
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(64);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), 64), 64);
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(Lerc, AdditionalCompressionRoundTripsAndPersists)
{
    struct Case
    {
        const char *name;
        int value;
        bool available;
    };
    const Case cases[] = {
        {"deflate", LERC_ADD_COMPRESSION_DEFLATE, true},
        {"zstd", LERC_ADD_COMPRESSION_ZSTD,
         TIFFIsCODECConfigured(COMPRESSION_ZSTD) != 0},
    };

    for (const Case &c : cases)
    {
        SCOPED_TRACE(c.name);
        if (!c.available)
        {
            continue;
        }

        MemoryTiff mem;
        ErrorCapture capture;
        constexpr uint32_t kDim = 16;
        const std::vector<uint16_t> pixels =
            makePixels<uint16_t>(static_cast<size_t>(kDim) * kDim);
        const std::vector<uint16_t> out = stripRoundTrip(
            mem, capture, pixels, kDim, kDim, SAMPLEFORMAT_UINT, 0.0, c.value);
        ASSERT_EQ(out.size(), pixels.size());
        EXPECT_EQ(std::memcmp(out.data(), pixels.data(),
                              pixels.size() * sizeof(uint16_t)),
                  0);

        /* The choice persists in the file through the LercParameters
         * directory tag and is visible on a plain reading handle. */
        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        int addComp = -1;
        ASSERT_EQ(TIFFGetField(r, TIFFTAG_LERC_ADD_COMPRESSION, &addComp), 1);
        EXPECT_EQ(addComp, c.value);
        int version = -1;
        ASSERT_EQ(TIFFGetField(r, TIFFTAG_LERC_VERSION, &version), 1);
        EXPECT_EQ(version, LERC_VERSION_2_4);
        TIFFClose(r);

        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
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

class LercFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LERC))
        {
            GTEST_SKIP() << "LERC codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, LercFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(LercFormat, MultiStripSixteenBitRoundTrip)
{
    constexpr uint32_t kWidth = 7;
    constexpr uint32_t kLength = 5; /* 3 strips of 2, 2 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 2;

    std::vector<uint16_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            pixels[y * kWidth + x] = static_cast<uint16_t>(y * 4096 + x * 17);
        }
    }

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kRowsPerStrip, 16, SAMPLEFORMAT_UINT);
    for (uint32_t y = 0; y < kLength; y++)
    {
        /* Copy each row: scanline writes may swab the given buffer. */
        std::vector<uint16_t> row(&pixels[static_cast<size_t>(y) * kWidth],
                                  &pixels[static_cast<size_t>(y) * kWidth] +
                                      kWidth);
        ASSERT_EQ(TIFFWriteScanline(w, row.data(), y, 0), 1) << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(r), 3u);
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
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Lerc, TiledBigEndianInt32RoundTripWithPartialEdgeTile)
{
    constexpr uint32_t kWidth = 20; /* two 16x16 tiles, second 4 wide */
    constexpr uint32_t kLength = 12;
    constexpr uint32_t kTileDim = 16;

    MemoryTiff mem;
    TIFF *w = mem.open("wb");
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 32), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_INT), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_LERC), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILEWIDTH, kTileDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILELENGTH, kTileDim), 1);

    const tmsize_t tileSize = TIFFTileSize(w);
    ASSERT_EQ(tileSize, static_cast<tmsize_t>(kTileDim * kTileDim * 4));
    const std::vector<int32_t> tile0 =
        makePixels<int32_t>(static_cast<size_t>(kTileDim) * kTileDim);
    std::vector<int32_t> tile1(static_cast<size_t>(kTileDim) * kTileDim);
    for (size_t i = 0; i < tile1.size(); i++)
    {
        tile1[i] = static_cast<int32_t>(i * 9973) - 70000;
    }
    /* Write copies: TIFFWriteTile swabs the supplied buffer in place when
     * the file byte order differs from the host. */
    std::vector<int32_t> scratch = tile0;
    ASSERT_EQ(TIFFWriteTile(w, scratch.data(), 0, 0, 0, 0), tileSize);
    scratch = tile1;
    ASSERT_EQ(TIFFWriteTile(w, scratch.data(), kTileDim, 0, 0, 0), tileSize);
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfTiles(r), 2u);
    std::vector<int32_t> out(static_cast<size_t>(kTileDim) * kTileDim);
    ASSERT_EQ(TIFFReadTile(r, out.data(), 0, 0, 0, 0), tileSize);
    EXPECT_EQ(
        std::memcmp(out.data(), tile0.data(), static_cast<size_t>(tileSize)),
        0);
    ASSERT_EQ(TIFFReadTile(r, out.data(), kTileDim, 0, 0, 0), tileSize);
    EXPECT_EQ(
        std::memcmp(out.data(), tile1.data(), static_cast<size_t>(tileSize)),
        0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Lerc, ContigRgbRoundTripsLosslessly)
{
    constexpr uint32_t kWidth = 10;
    constexpr uint32_t kLength = 6;
    constexpr uint16_t kSamples = 3;

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength, 8, SAMPLEFORMAT_UINT, kSamples);
    std::vector<uint8_t> pixels =
        makePixels<uint8_t>(static_cast<size_t>(kWidth) * kLength * kSamples);
    const tmsize_t nbytes = static_cast<tmsize_t>(pixels.size());
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), nbytes), nbytes);
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), nbytes), nbytes);
    EXPECT_EQ(out, pixels);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Lerc, SeparatePlanarRoundTripsLosslessly)
{
    constexpr uint32_t kWidth = 6;
    constexpr uint32_t kLength = 4;
    constexpr uint16_t kSamples = 3;
    constexpr size_t kPlanePixels = static_cast<size_t>(kWidth) * kLength;

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength, 16, SAMPLEFORMAT_UINT, kSamples,
              PLANARCONFIG_SEPARATE);
    /* One strip per plane: each is an independent single-band segment. */
    EXPECT_EQ(TIFFNumberOfStrips(w), 3u);

    std::vector<uint16_t> pixels =
        makePixels<uint16_t>(kPlanePixels * kSamples);
    const tmsize_t planeBytes = static_cast<tmsize_t>(kPlanePixels) * 2;
    for (uint16_t s = 0; s < kSamples; s++)
    {
        ASSERT_EQ(
            TIFFWriteEncodedStrip(w, s, &pixels[s * kPlanePixels], planeBytes),
            planeBytes)
            << s;
    }
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    for (uint16_t s = 0; s < kSamples; s++)
    {
        std::vector<uint16_t> plane(kPlanePixels);
        ASSERT_EQ(TIFFReadEncodedStrip(r, s, plane.data(), planeBytes),
                  planeBytes)
            << s;
        EXPECT_EQ(std::memcmp(plane.data(), &pixels[s * kPlanePixels],
                              static_cast<size_t>(planeBytes)),
                  0)
            << s;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Lerc, GarbageStripFailsAtPreDecode)
{
    std::vector<uint8_t> garbage(32);
    for (size_t i = 0; i < garbage.size(); i++)
    {
        garbage[i] = static_cast<uint8_t>(0x21 * (i + 3));
    }

    MemoryTiff mem;
    buildLercFile(mem, garbage, 4, 4, 4);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(16, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 16), -1);
    /* The failed read zero-fills the destination, so no stale bytes
     * leak through. */
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "LERCPreDecode",
                       {"lerc_getBlobInfo() failed"}));
    TIFFClose(tif);
}

TEST_F(Lerc, TruncatedOrPaddedStripFailsAtPreDecode)
{
    MemoryTiff src;
    const std::vector<uint8_t> blob =
        encodeLercStrip(src, makePixels<uint8_t>(64), 8, 8);
    ASSERT_GT(blob.size(), 8u);

    {
        /* Truncation is caught inside liblerc's own blob validation. */
        SCOPED_TRACE("truncated");
        std::vector<uint8_t> truncated = blob;
        truncated.resize(truncated.size() - 4);
        MemoryTiff mem;
        buildLercFile(mem, truncated, 8, 8, 8);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        std::vector<uint8_t> out(64, 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 64), -1);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "LERCPreDecode",
                           {"lerc_getBlobInfo() failed"}));
        TIFFClose(tif);
    }

    {
        /* Trailing padding parses, but the size recorded in the blob
         * header no longer matches the strip's byte count. */
        SCOPED_TRACE("padded");
        std::vector<uint8_t> padded = blob;
        padded.insert(padded.end(), 8, 0x00);
        MemoryTiff mem;
        buildLercFile(mem, padded, 8, 8, 8);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        std::vector<uint8_t> out(64, 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 64), -1);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "LERCPreDecode",
                           {"Unexpected blobSize"}));
        TIFFClose(tif);
    }
}

TEST_F(Lerc, BlobDimensionMismatchIsRejected)
{
    /* A valid 4x4 blob transplanted into a file declaring 8x8: the
     * decoder cross-checks the blob header against the directory and
     * refuses, rather than trusting either side. */
    MemoryTiff src;
    const std::vector<uint8_t> blob =
        encodeLercStrip(src, makePixels<uint8_t>(16), 4, 4);
    ASSERT_FALSE(blob.empty());

    MemoryTiff mem;
    buildLercFile(mem, blob, 8, 8, 8);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(64, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 64), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "LERCPreDecode", {"Unexpected nCols"}));
    TIFFClose(tif);
}

TEST_F(Lerc, ZeroByteCountStripFailsCleanly)
{
    /* Two strips so that the single-strip byte-count estimation
     * heuristic does not rewrite the zero count at directory read. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t data0 = raw.addData(junk, sizeof(junk));
    const uint64_t data1 = raw.addData(junk, sizeof(junk));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {4}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {4}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LERC}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {2}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data0),
                                             static_cast<uint32_t>(data1)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {0, 8}),
    });
    MemoryTiff mem;
    mem.data() = raw.bytes();

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(8, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), 8), -1);
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0); /* the failed read zero-fills the output */
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFillStrip",
                       {"Invalid strip byte count"}));
    TIFFClose(tif);
}

TEST_F(Lerc, OversizeTileIsRejectedBeforeAllocation)
{
    /* A 65536x65536 tile needs a 4 GiB uncompressed buffer, which does
     * not fit the codec's unsigned int size accounting.  SetupBuffers()
     * computes the size at 64 bits and refuses anything over UINT_MAX
     * before allocating.  The other 32-bit size products in tif_lerc.c
     * (the pixel count, the mask size and the per-band buffer sizes) are
     * either bounded by this check or need a segment of more than 4G
     * pixels, so they cannot be exercised safely through the public API
     * with modest allocations. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint8_t stub[16] = {0};
    const uint64_t data = raw.addData(stub, sizeof(stub));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {65536}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {65536}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LERC}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_TILEWIDTH, {65536}),
        raw.entryLong(TIFFTAG_TILELENGTH, {65536}),
        raw.entryLong(TIFFTAG_TILEOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_TILEBYTECOUNTS, {16}),
    });
    MemoryTiff mem;
    mem.data() = raw.bytes();

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint8_t out[16];
    std::memset(out, 0xAA, sizeof(out));
    EXPECT_EQ(TIFFReadEncodedTile(tif, 0, out, sizeof(out)), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "LERCPreDecode",
                       {"Too large uncompressed strip/tile"}));
    TIFFClose(tif);
}

TEST_F(Lerc, IoFaultsSurfaceAsErrors)
{
    /* Write fault: the encoded blob is flushed from within
     * LERCPostEncode, so the injected failure fails the strip write. */
    {
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("w", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, 8, 8, 8, 8, SAMPLEFORMAT_UINT);
        std::vector<uint8_t> pixels = makePixels<uint8_t>(64);

        mem.failWritesAfter(0);
        EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), 64),
                  static_cast<tmsize_t>(-1));
        EXPECT_FALSE(capture.errors().empty());
        mem.resetFaults();
        TIFFClose(w);
    }

    /* Read fault: filling the strip fails and the read reports it. */
    {
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("w", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, 8, 8, 8, 8, SAMPLEFORMAT_UINT);
        std::vector<uint8_t> pixels = makePixels<uint8_t>(64);
        ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), 64), 64);
        TIFFClose(w);

        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        mem.failReadsAfter(0);
        std::vector<uint8_t> out(64, 0xAA);
        EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), 64), -1);
        EXPECT_TRUE(capture.errorsContain("Read error"));
        mem.resetFaults();
        TIFFClose(r);
    }
}
