/*
 * Black-box tests of the PixarLog codec (tif_pixarlog.c) through the
 * public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  PixarLog compands its input (float, 16-bit or 8-bit
 * linear samples) into an 11-bit log representation, horizontally
 * differences it, and deflates the resulting 16-bit codewords with
 * zlib.  The compressed byte stream is deliberately not pinned (it may
 * vary between zlib builds); decoded pixel values and directory
 * metadata are pinned instead.  Where behaviour is surprising or a
 * filed issue is involved, it is pinned with a comment citing the
 * issue rather than asserting what might be preferable.
 *
 * The conversion is lossless for 8-bit data and lossy for 16-bit and
 * float data; the tolerances asserted below are empirical, measured on
 * this suite's ramps (see the comments at expectNear16/expectNearF).
 */

#include <algorithm>
#include <bit>
#include <cmath>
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
class PixarLog : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_PIXARLOG))
        {
            GTEST_SKIP() << "PixarLog codec not configured";
        }
    }
};

// Set the fields of a width x length contiguous PixarLog image.
void setFields(TIFF *tif, uint32_t width, uint32_t length, uint16_t spp,
               uint16_t bps, uint32_t rowsPerStrip)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           spp >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// A 16-bit ramp covering the full range, 0 and 65535 included.
std::vector<uint16_t> ramp16(size_t n)
{
    std::vector<uint16_t> v(n);
    for (size_t i = 0; i < n; i++)
    {
        v[i] = static_cast<uint16_t>((i * 65535) / (n - 1));
    }
    return v;
}

// Write an 8-bit single-strip greyscale image and return the file.
void writeGrey8(MemoryTiff &mem, const std::vector<uint8_t> &pixels,
                uint32_t width, uint32_t length, const char *mode = "w")
{
    TIFF *w = mem.open(mode);
    ASSERT_NE(w, nullptr);
    setFields(w, width, length, 1, 8, length);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);
}

/*
 * The 11-bit log representation quantizes with a nominal step ratio of
 * 1.004 above a linear bottom segment, and 16-bit input additionally
 * loses its two low bits on the way in.  Observed on the ramps used
 * here: at most 4 out for values below 2048, at most 0.215% relative
 * error above (129 at 65535).  0 and 65535 round-trip exactly.
 */
void expectNear16(const std::vector<uint16_t> &got,
                  const std::vector<uint16_t> &want)
{
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < want.size(); i++)
    {
        const int diff =
            std::abs(static_cast<int>(got[i]) - static_cast<int>(want[i]));
        if (want[i] < 2048)
        {
            EXPECT_LE(diff, 5) << "sample " << i << " in " << want[i];
        }
        else
        {
            EXPECT_LE(diff, want[i] * 0.0025) << "sample " << i;
        }
    }
}

/*
 * Float tolerance, observed on a 0..2 ramp: absolute error at most
 * 5.3e-5 below 0.02 (the linear segment), at most 0.32% relative
 * above.  0.0 and 1.0 (the token for exactly 1.0) round-trip exactly.
 */
void expectNearF(const std::vector<float> &got, const std::vector<float> &want)
{
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < want.size(); i++)
    {
        const double diff = std::fabs(static_cast<double>(got[i]) -
                                      static_cast<double>(want[i]));
        if (want[i] < 0.02f)
        {
            EXPECT_LE(diff, 1e-4) << "sample " << i << " in " << want[i];
        }
        else
        {
            EXPECT_LE(diff, want[i] * 0.004) << "sample " << i;
        }
    }
}

} // namespace

TEST_F(PixarLog, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_PIXARLOG);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "PixarLog");
}

TEST_F(PixarLog, MaxCompressionRatioIsPinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 1, 1, 8, 1);
    /* The anti-decompression-bomb heuristic: four times the deflate
     * maximum of 1032, "as I don't understand what this codec does". */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 4128u);
    TIFFClose(tif);
}

TEST_F(PixarLog, WriterRewritesDirectoryToEightBit)
{
    /* Whatever the in-memory format, the writer rewrites BitsPerSample
     * and SampleFormat on close so that the directory claims plain
     * 8-bit unsigned data, "so the decode just works" for readers that
     * know nothing of PixarLog.  The on-disk BitsPerSample therefore
     * differs from what was written. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint16_t> pixels =
        ramp16(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 16, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_16BIT),
              1);
    /* Setting the data format rewrote the in-memory BitsPerSample. */
    uint16_t bps = 0;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_BITSPERSAMPLE, &bps), 1);
    EXPECT_EQ(bps, 16);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint16_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size() * 2)),
              static_cast<tmsize_t>(pixels.size() * 2));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    bps = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_BITSPERSAMPLE, &bps), 1);
    EXPECT_EQ(bps, 8);
    uint16_t format = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(r, TIFFTAG_SAMPLEFORMAT, &format), 1);
    EXPECT_EQ(format, SAMPLEFORMAT_UINT);
    /* Until the data format is chosen (or the first decode guesses it
     * from the directory), the pseudo-tag reads back as the codec's
     * internal "unknown" sentinel, -1, which has no public name. */
    int datafmt = 99;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_PIXARLOGDATAFMT, &datafmt), 1);
    EXPECT_EQ(datafmt, -1);
    TIFFClose(r);
}

TEST_F(PixarLog, DataFmtMustBeSetBeforeSizeQueries)
{
    /* Because the directory always claims 8-bit data, the size queries
     * are computed for 8-bit samples until TIFFTAG_PIXARLOGDATAFMT is
     * set: a reader wanting 16-bit or float output must set the format
     * before sizing its buffers. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    const std::vector<uint16_t> pixels =
        ramp16(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 16, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint16_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size() * 2)),
              static_cast<tmsize_t>(pixels.size() * 2));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFScanlineSize(r), static_cast<tmsize_t>(kWidth));
    EXPECT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(kWidth * kLength));
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_16BIT),
              1);
    EXPECT_EQ(TIFFScanlineSize(r), static_cast<tmsize_t>(kWidth * 2));
    EXPECT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(kWidth * kLength * 2));
    TIFFClose(r);
}

TEST_F(PixarLog, SixteenBitRgbRoundTripSingleStrip)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    constexpr uint16_t kSpp = 3;
    const std::vector<uint16_t> pixels =
        ramp16(static_cast<size_t>(kWidth) * kLength * kSpp);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    /* No TIFFTAG_PIXARLOGDATAFMT: 16 bits per sample with no
     * SampleFormat makes the encoder guess PIXARLOGDATAFMT_16BIT. */
    setFields(w, kWidth, kLength, kSpp, 16, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint16_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size() * 2)),
              static_cast<tmsize_t>(pixels.size() * 2));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_16BIT),
              1);
    ASSERT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(pixels.size() * 2));
    std::vector<uint16_t> out(pixels.size(), 0xAAAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size() * 2)),
              static_cast<tmsize_t>(out.size() * 2));
    expectNear16(out, pixels);
    /* The range endpoints are exact. */
    EXPECT_EQ(out.front(), 0);
    EXPECT_EQ(out.back(), 65535);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(PixarLog, SixteenBitMultiStripScanlineRoundTrip)
{
    constexpr uint32_t kWidth = 7;
    constexpr uint32_t kLength = 5; /* 3 strips of 2, 2 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 2;
    const std::vector<uint16_t> pixels =
        ramp16(static_cast<size_t>(kWidth) * kLength);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 16, kRowsPerStrip);
    for (uint32_t y = 0; y < kLength; y++)
    {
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
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_16BIT),
              1);
    std::vector<uint16_t> out(pixels.size(), 0xAAAA);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(
            TIFFReadScanline(r, &out[static_cast<size_t>(y) * kWidth], y, 0), 1)
            << y;
    }
    expectNear16(out, pixels);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(PixarLog, FloatRoundTripWithinTolerance)
{
    /* Float input covers 0..2: values above 1.0 ("hot" highlights) are
     * representable up to about 25. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 4;
    std::vector<float> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = 2.0f * static_cast<float>(i) /
                    static_cast<float>(pixels.size() - 1);
    }
    pixels[1] = 1.0f;

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    /* 32 bits per sample and SAMPLEFORMAT_IEEEFP make the encoder
     * guess PIXARLOGDATAFMT_FLOAT without the pseudo-tag. */
    setFields(w, kWidth, kLength, 1, 32, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size() * 4)),
              static_cast<tmsize_t>(pixels.size() * 4));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_FLOAT),
              1);
    ASSERT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(pixels.size() * 4));
    std::vector<float> out(pixels.size(), -1.0f);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size() * 4)),
              static_cast<tmsize_t>(out.size() * 4));
    expectNearF(out, pixels);
    /* 0.0 and 1.0 (the latter has an exact token) are exact. */
    EXPECT_EQ(out[0], 0.0f);
    EXPECT_EQ(out[1], 1.0f);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(PixarLog, SixteenBitFileReadsBackAsEightBit)
{
    /* Cross-format read: a file written from 16-bit data decoded with
     * PIXARLOGDATAFMT_8BIT.  For inputs that are exact 8-bit multiples
     * (k * 257) the 8-bit output is exact (observed: no deviation). */
    constexpr uint32_t kWidth = 128;
    constexpr uint32_t kLength = 2;
    std::vector<uint16_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint16_t>((i & 0xFF) * 257);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 16, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size() * 2)),
              static_cast<tmsize_t>(pixels.size() * 2));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BIT),
              1);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    for (size_t i = 0; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], pixels[i] / 257) << i;
    }
    TIFFClose(r);
}

TEST_F(PixarLog, ElevenBitLogExposesRawLogCodes)
{
    /* PIXARLOGDATAFMT_11BITLOG returns the internal 11-bit log codes in
     * 16-bit containers.  For an 8-bit ramp the codes are monotone,
     * bounded by the 11-bit code space, 0 maps to code 0, and 255
     * (linear 1.0) maps to code 1250, the codec's exact token for 1.0. */
    constexpr uint32_t kWidth = 256;
    std::vector<uint8_t> pixels(kWidth);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i);
    }

    MemoryTiff mem;
    writeGrey8(mem, pixels, kWidth, 1);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(
        TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_11BITLOG), 1);
    /* The format switch resized the strip to 16-bit samples. */
    ASSERT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(kWidth * 2));
    std::vector<uint16_t> codes(kWidth, 0xAAAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, codes.data(),
                                   static_cast<tmsize_t>(codes.size() * 2)),
              static_cast<tmsize_t>(codes.size() * 2));
    EXPECT_EQ(codes[0], 0);
    EXPECT_EQ(codes[255], 1250);
    for (size_t i = 1; i < codes.size(); i++)
    {
        EXPECT_LE(codes[i], 2047) << i;
        EXPECT_GE(codes[i], codes[i - 1]) << i;
    }
    TIFFClose(r);
}

TEST_F(PixarLog, TwelveBitPicioDecodes)
{
    /* PIXARLOGDATAFMT_12BITPICIO scales linear 1.0 to 2048 and clamps
     * at 3071, in 16-bit containers. */
    constexpr uint32_t kWidth = 256;
    std::vector<uint8_t> pixels(kWidth);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i);
    }

    MemoryTiff mem;
    writeGrey8(mem, pixels, kWidth, 1);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(
        TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_12BITPICIO),
        1);
    ASSERT_EQ(TIFFStripSize(r), static_cast<tmsize_t>(kWidth * 2));
    std::vector<uint16_t> out(kWidth, 0xAAAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size() * 2)),
              static_cast<tmsize_t>(out.size() * 2));
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[255], 2048);
    for (size_t i = 1; i < out.size(); i++)
    {
        EXPECT_LE(out[i], 3071) << i;
        EXPECT_GE(out[i], out[i - 1]) << i;
    }
    TIFFClose(r);
}

TEST_F(PixarLog, QualityPseudoTagAcceptedAndHarmless)
{
    /* TIFFTAG_PIXARLOGQUALITY is the zlib compression level.  The
     * default reads back as -1 (Z_DEFAULT_COMPRESSION); setting it is
     * accepted and does not affect the decoded pixels. */
    constexpr uint32_t kWidth = 64;
    std::vector<uint8_t> pixels(kWidth);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 7) & 0xFF);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, 1, 1, 8, 1);
    int quality = 99;
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_PIXARLOGQUALITY, &quality), 1);
    EXPECT_EQ(quality, -1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PIXARLOGQUALITY, 9), 1);
    ASSERT_EQ(TIFFGetField(w, TIFFTAG_PIXARLOGQUALITY, &quality), 1);
    EXPECT_EQ(quality, 9);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    /* 8-bit data round-trips losslessly, whatever the zlib level. */
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

namespace
{

struct Format
{
    const char *name;
    const char *mode;
    bool fileLittleEndian;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class PixarLogFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_PIXARLOG))
        {
            GTEST_SKIP() << "PixarLog codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, PixarLogFormat,
                         ::testing::Values(Format{"ClassicLE", "wl", true},
                                           Format{"ClassicBE", "wb", false},
                                           Format{"BigTiffLE", "w8l", true},
                                           Format{"BigTiffBE", "w8b", false}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(PixarLogFormat, EightBitRoundTrip)
{
    /* #1014: the code words are stored in file byte order, so an image
     * written into a file of either byte order round-trips losslessly.
     * Before the fix, the encoder stored host-order code words, which
     * the decoder byte-swapped when the file byte order differed from
     * the host's, silently corrupting the pixels. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 8;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            pixels[y * kWidth + x] = static_cast<uint8_t>((x * 31 + y * 5));
        }
    }

    MemoryTiff mem;
    writeGrey8(mem, pixels, kWidth, kLength, GetParam().mode);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFIsBigEndian(r) == 0, GetParam().fileLittleEndian);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_P(PixarLogFormat, SixteenBitRoundTripLeavesInputUnchanged)
{
    /* #1014: 16-bit samples are passed in host byte order whatever the
     * file byte order.  The write path must not byte-swap the caller's
     * buffer (in place) before encoding, as it does for uncompressed
     * data, and the code words must be stored in file byte order.
     * Scanline and strip writes take different routes to the encoder;
     * cover both. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    constexpr uint16_t kSpp = 3;
    const std::vector<uint16_t> pixels =
        ramp16(static_cast<size_t>(kWidth) * kLength * kSpp);
    const size_t rowSamples = static_cast<size_t>(kWidth) * kSpp;

    for (const bool scanlines : {false, true})
    {
        SCOPED_TRACE(scanlines ? "scanlines" : "strip");
        MemoryTiff mem;
        TIFF *w = mem.open(GetParam().mode);
        ASSERT_NE(w, nullptr);
        setFields(w, kWidth, kLength, kSpp, 16, kLength);
        std::vector<uint16_t> in(pixels);
        if (scanlines)
        {
            for (uint32_t y = 0; y < kLength; y++)
            {
                ASSERT_EQ(TIFFWriteScanline(w, &in[y * rowSamples], y, 0), 1)
                    << y;
            }
        }
        else
        {
            ASSERT_EQ(
                TIFFWriteEncodedStrip(w, 0, in.data(),
                                      static_cast<tmsize_t>(in.size() * 2)),
                static_cast<tmsize_t>(in.size() * 2));
        }
        EXPECT_EQ(in, pixels);
        TIFFClose(w);

        ErrorCapture capture;
        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        ASSERT_EQ(
            TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_16BIT), 1);
        std::vector<uint16_t> out(pixels.size(), 0xAAAA);
        ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                       static_cast<tmsize_t>(out.size() * 2)),
                  static_cast<tmsize_t>(out.size() * 2));
        expectNear16(out, pixels);
        EXPECT_EQ(out.front(), 0);
        EXPECT_EQ(out.back(), 65535);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(r);
    }
}

TEST_P(PixarLogFormat, FloatRoundTripLeavesInputUnchanged)
{
    /* #1014: as above, for host-order float samples. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 2;
    std::vector<float> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = 2.0f * static_cast<float>(i) /
                    static_cast<float>(pixels.size() - 1);
    }
    pixels[1] = 1.0f;

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 32, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP), 1);
    std::vector<float> in(pixels);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, in.data(),
                                    static_cast<tmsize_t>(in.size() * 4)),
              static_cast<tmsize_t>(in.size() * 4));
    EXPECT_EQ(in, pixels);
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_FLOAT),
              1);
    std::vector<float> out(pixels.size(), -1.0f);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size() * 4)),
              static_cast<tmsize_t>(out.size() * 4));
    expectNearF(out, pixels);
    EXPECT_EQ(out[0], 0.0f);
    EXPECT_EQ(out[1], 1.0f);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(r);
}

TEST_F(PixarLog, CodeWordsAreStoredInFileByteOrder)
{
    /* #1014: the same image written little- and big-endian has its
     * code words in different byte orders, so the compressed strips
     * differ (before the fix, both held host-order code words and were
     * identical). */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 8;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 13);
    }

    std::vector<uint8_t> raw[2];
    const char *modes[2] = {"wl", "wb"};
    for (int i = 0; i < 2; i++)
    {
        SCOPED_TRACE(modes[i]);
        MemoryTiff mem;
        writeGrey8(mem, pixels, kWidth, kLength, modes[i]);
        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        raw[i].resize(static_cast<size_t>(TIFFRawStripSize(r, 0)));
        ASSERT_EQ(TIFFReadRawStrip(r, 0, raw[i].data(),
                                   static_cast<tmsize_t>(raw[i].size())),
                  static_cast<tmsize_t>(raw[i].size()));
        TIFFClose(r);
    }
    EXPECT_NE(raw[0], raw[1]);
}

namespace
{

// Write an 8-bit RGB (three-sample) single-strip PixarLog image of
// kAbgrWidth x kAbgrLength pixels whose sample i is (i * 7) & 0xFF.
constexpr uint32_t kAbgrWidth = 8;
constexpr uint32_t kAbgrLength = 4;

std::vector<uint8_t> writeRgb8(MemoryTiff &mem)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(kAbgrWidth) * kAbgrLength *
                                3);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 7) & 0xFF);
    }
    TIFF *w = mem.open("w");
    EXPECT_NE(w, nullptr);
    if (w == nullptr)
    {
        return pixels;
    }
    setFields(w, kAbgrWidth, kAbgrLength, 3, 8, kAbgrLength);
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);
    return pixels;
}

// Expect the first rows of out to hold pixels (RGB) expanded to ABGR
// with a zero alpha byte.
void expectAbgrRows(const std::vector<uint8_t> &out,
                    const std::vector<uint8_t> &pixels, uint32_t rows)
{
    ASSERT_GE(out.size(), static_cast<size_t>(rows) * kAbgrWidth * 4);
    for (size_t pixel = 0; pixel < static_cast<size_t>(rows) * kAbgrWidth;
         pixel++)
    {
        EXPECT_EQ(out[pixel * 4 + 0], 0) << pixel;
        EXPECT_EQ(out[pixel * 4 + 1], pixels[pixel * 3 + 2]) << pixel;
        EXPECT_EQ(out[pixel * 4 + 2], pixels[pixel * 3 + 1]) << pixel;
        EXPECT_EQ(out[pixel * 4 + 3], pixels[pixel * 3 + 0]) << pixel;
    }
}

} // namespace

TEST_F(PixarLog, AbgrReadOfRgbFileExpandsToAbgr)
{
    /* #1015: three-sample (RGB) data read as PIXARLOGDATAFMT_8BITABGR
     * is expanded to four bytes per pixel: a zero alpha byte, then
     * blue, green and red.  TIFFReadFromUserBuffer() passes the output
     * size to the codec unchanged, so a buffer of exactly the expanded
     * strip size decodes the whole strip.  Each buffer is allocated at
     * exactly the size passed, so a write past it is caught by ASan. */
    MemoryTiff mem;
    const std::vector<uint8_t> pixels = writeRgb8(mem);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(
        TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BITABGR), 1);
    std::vector<uint8_t> raw(static_cast<size_t>(TIFFRawStripSize(r, 0)));
    ASSERT_EQ(
        TIFFReadRawStrip(r, 0, raw.data(), static_cast<tmsize_t>(raw.size())),
        static_cast<tmsize_t>(raw.size()));

    /* Whole strip, and fewer whole rows than the strip holds. */
    for (const uint32_t rows : {kAbgrLength, kAbgrLength - 1, 1u})
    {
        SCOPED_TRACE(rows);
        std::vector<uint8_t> in(raw);
        std::vector<uint8_t> out(static_cast<size_t>(rows) * kAbgrWidth * 4,
                                 0xAA);
        ASSERT_EQ(TIFFReadFromUserBuffer(
                      r, 0, in.data(), static_cast<tmsize_t>(in.size()),
                      out.data(), static_cast<tmsize_t>(out.size())),
                  1);
        expectAbgrRows(out, pixels, rows);
    }
    TIFFClose(r);
}

TEST_F(PixarLog, AbgrReadOfRgbFileRejectsBadOutputSizes)
{
    /* #1015, next to the #824/#828 out-of-bounds guard: an output size
     * that is not a whole number of expanded (four bytes per pixel)
     * rows, or that asks for more rows than the strip holds, is
     * rejected with the requested output zero-filled.  Each buffer is
     * allocated at exactly the size passed, so a write past it is
     * caught by ASan. */
    MemoryTiff mem;
    writeRgb8(mem);

    struct Case
    {
        size_t occ;
        const char *message;
    };
    const size_t expanded = static_cast<size_t>(kAbgrWidth) * kAbgrLength * 4;
    const size_t row = static_cast<size_t>(kAbgrWidth) * 4;
    for (const Case &c : {
             Case{row - 1, "Output buffer too small"},
             Case{expanded - 1, "Fractional scanline"},
             Case{expanded + 1, "Fractional scanline"},
             Case{expanded + row, "avail_out > sp->tbuf_size"},
         })
    {
        SCOPED_TRACE(c.occ);
        ErrorCapture capture;
        TIFF *r = mem.open("r", capture.options());
        ASSERT_NE(r, nullptr);
        ASSERT_EQ(
            TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BITABGR),
            1);
        std::vector<uint8_t> raw(static_cast<size_t>(TIFFRawStripSize(r, 0)));
        ASSERT_EQ(TIFFReadRawStrip(r, 0, raw.data(),
                                   static_cast<tmsize_t>(raw.size())),
                  static_cast<tmsize_t>(raw.size()));
        std::vector<uint8_t> out(c.occ, 0xAA);
        EXPECT_EQ(TIFFReadFromUserBuffer(
                      r, 0, raw.data(), static_cast<tmsize_t>(raw.size()),
                      out.data(), static_cast<tmsize_t>(out.size())),
                  0);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "PixarLogDecode", {c.message}));
        for (size_t i = 0; i < out.size(); i++)
        {
            EXPECT_EQ(out[i], 0) << i;
        }
        TIFFClose(r);
    }
}

TEST_F(PixarLog, AbgrReadEncodedStripOfRgbFileIsLimitedToStripSize)
{
    /* TIFFReadEncodedStrip() limits the decode to the strip size, which
     * the directory still computes at three bytes per pixel (W*H*3).
     * With a whole-image expanded buffer (W*H*4), that is 3 of the 4
     * rows here: they decode correctly and the rest of the buffer is
     * left untouched.  A strip size that is not a whole number of
     * expanded rows is rejected.  To read whole expanded strips, use
     * TIFFReadFromUserBuffer() as above. */
    MemoryTiff mem;
    const std::vector<uint8_t> pixels = writeRgb8(mem);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(
        TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BITABGR), 1);
    const size_t stripSize = static_cast<size_t>(TIFFStripSize(r));
    ASSERT_EQ(stripSize, static_cast<size_t>(kAbgrWidth) * kAbgrLength * 3);
    std::vector<uint8_t> out(static_cast<size_t>(kAbgrWidth) * kAbgrLength * 4,
                             0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(stripSize));
    expectAbgrRows(out, pixels, 3);
    for (size_t i = stripSize; i < out.size(); i++)
    {
        EXPECT_EQ(out[i], 0xAA) << i;
    }
    TIFFClose(r);
}

TEST_F(PixarLog, AbgrReadOfRgbaFileReversesChannelOrder)
{
    /* Four-sample (RGBA) data read as PIXARLOGDATAFMT_8BITABGR works,
     * and reverses the channel order of each pixel exactly. */
    constexpr uint32_t kWidth = 4;
    constexpr uint32_t kLength = 2;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength * 4);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 7) & 0xFF);
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 4, 8, kLength);
    const uint16_t extra[] = {EXTRASAMPLE_ASSOCALPHA};
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_EXTRASAMPLES, 1, extra), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    ASSERT_EQ(
        TIFFSetField(r, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BITABGR), 1);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    for (size_t pixel = 0; pixel < out.size() / 4; pixel++)
    {
        for (size_t channel = 0; channel < 4; channel++)
        {
            EXPECT_EQ(out[pixel * 4 + channel],
                      pixels[pixel * 4 + (3 - channel)])
                << pixel << "/" << channel;
        }
    }
    TIFFClose(r);
}

TEST_F(PixarLog, TiledRoundTripWithPartialEdgeTile)
{
    /* Regression cover for tiled PixarLog (fixed on master by
     * 40ae4dafd and fe4ee34d4): two 16x16 RGB tiles, the second only
     * 4 pixels wide in the 20x12 image. */
    constexpr uint32_t kWidth = 20;
    constexpr uint32_t kLength = 12;
    constexpr uint32_t kTileDim = 16;

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILEWIDTH, kTileDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILELENGTH, kTileDim), 1);

    const tmsize_t tileSize = TIFFTileSize(w);
    ASSERT_EQ(tileSize, static_cast<tmsize_t>(kTileDim * kTileDim * 3));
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

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfTiles(r), 2u);
    std::vector<uint8_t> out(static_cast<size_t>(tileSize), 0xAA);
    ASSERT_EQ(TIFFReadTile(r, out.data(), 0, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile0); /* 8-bit data: lossless */
    ASSERT_EQ(TIFFReadTile(r, out.data(), kTileDim, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile1);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(PixarLog, GarbageStripFailsAndZeroFills)
{
    /* A strip that is not a zlib stream: the decode fails with a
     * Z_DATA_ERROR diagnostic and the output buffer is zeroed, not
     * left stale. */
    const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF,
                                          0x01, 0x02, 0x03, 0x04};
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(garbage.data(), garbage.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {8}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {2}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_PIXARLOG}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {2}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(garbage.size())}),
    });
    MemoryTiff mem;
    mem.data() = raw.bytes();

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(16, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "PixarLogDecode", {"Decoding error"}));
    TIFFClose(r);
}

TEST_F(PixarLog, TruncatedStripFailsAndZeroFills)
{
    /* A valid zlib stream cut in half: inflate() runs out of input,
     * the decode fails with a ZLib error and the buffer is zeroed. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 13) & 0xFF);
    }

    MemoryTiff mem;
    writeGrey8(mem, pixels, kWidth, kLength);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    const tmsize_t rawSize = TIFFRawStripSize(r, 0);
    ASSERT_GT(rawSize, 2);
    std::vector<uint8_t> rawStrip(static_cast<size_t>(rawSize));
    ASSERT_EQ(TIFFReadRawStrip(r, 0, rawStrip.data(), rawSize), rawSize);
    TIFFClose(r);

    /* Rebuild the file around the truncated stream. */
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 8, kLength);
    ASSERT_EQ(TIFFWriteRawStrip(w, 0, rawStrip.data(), rawSize / 2),
              rawSize / 2);
    TIFFClose(w);

    ErrorCapture capture;
    r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PixarLogDecode", {"ZLib error"}));
    TIFFClose(r);
}

TEST_F(PixarLog, UpdateHandleWritesAfterReading)
{
    /* #987: on an "r+" handle, a read sets the zlib stream up for
     * decoding.  A following write must set it up for encoding, rather
     * than fail silently resetting the inflate stream as a deflate
     * stream, and closing must end the stream in the direction it was
     * last set up for (LSan reports a leaked inflate state otherwise).
     * Setting the quality must not apply it to an inflate stream. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> first(static_cast<size_t>(kWidth) * kLength,
                                     0x10);
    const std::vector<uint8_t> second(static_cast<size_t>(kWidth) * kLength,
                                      0x20);

    MemoryTiff mem;
    writeGrey8(mem, first, kWidth, kLength);

    ErrorCapture capture;
    TIFF *u = mem.open("r+", capture.options());
    ASSERT_NE(u, nullptr);
    std::vector<uint8_t> out(first.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(u, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, first);
    EXPECT_EQ(TIFFSetField(u, TIFFTAG_PIXARLOGQUALITY, 9), 1);
    std::vector<uint8_t> in(second);
    EXPECT_EQ(TIFFWriteEncodedStrip(u, 0, in.data(),
                                    static_cast<tmsize_t>(in.size())),
              static_cast<tmsize_t>(in.size()));
    /* And back again: read the rewritten strip on the same handle. */
    std::fill(out.begin(), out.end(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(u, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, second);
    TIFFClose(u);
    EXPECT_TRUE(capture.errors().empty());

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::fill(out.begin(), out.end(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, second);
    TIFFClose(r);
}

TEST_F(PixarLog, WriteHandleReadsBackWrittenStrips)
{
    /* #987: on a "w" handle, reading a strip back after writing it must
     * set the stream up for decoding, rather than fail silently
     * resetting the deflate stream as an inflate stream, and a further
     * write must set it up for encoding again.  The second strip is
     * shorter, so the decoder's staging buffer is sized afresh for each
     * read. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 7;
    constexpr uint32_t kRowsPerStrip = 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 3);
    }
    const size_t stripBytes = static_cast<size_t>(kWidth) * kRowsPerStrip;

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, 1, 8, kRowsPerStrip);
    for (uint32_t strip = 0; strip < 2; strip++)
    {
        SCOPED_TRACE(strip);
        const size_t offset = strip * stripBytes;
        const size_t size = std::min(stripBytes, pixels.size() - offset);
        std::vector<uint8_t> in(&pixels[offset], &pixels[offset] + size);
        ASSERT_EQ(TIFFWriteEncodedStrip(w, strip, in.data(),
                                        static_cast<tmsize_t>(in.size())),
                  static_cast<tmsize_t>(in.size()));
        std::vector<uint8_t> out(size, 0xAA);
        ASSERT_EQ(TIFFReadEncodedStrip(w, strip, out.data(),
                                       static_cast<tmsize_t>(out.size())),
                  static_cast<tmsize_t>(out.size()));
        EXPECT_EQ(out, in);
    }
    TIFFClose(w);
    EXPECT_TRUE(capture.errors().empty());

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    for (uint32_t strip = 0; strip < 2; strip++)
    {
        const size_t offset = strip * stripBytes;
        const size_t size = std::min(stripBytes, pixels.size() - offset);
        ASSERT_EQ(TIFFReadEncodedStrip(r, strip, &out[offset],
                                       static_cast<tmsize_t>(size)),
                  static_cast<tmsize_t>(size))
            << strip;
    }
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(PixarLog, WriteFaultFailsEncodedStrip)
{
    /* PixarLog buffers deflate output and flushes it when the strip is
     * finished; a failing client write surfaces as a failed
     * TIFFWriteEncodedStrip().  After clearing the fault the same strip
     * can be written again. */
    constexpr uint32_t kWidth = 32;
    std::vector<uint8_t> pixels(kWidth);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 3);
    }

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, 1, 1, 8, 1);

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
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(PixarLog, ReadFaultFailsEncodedStrip)
{
    constexpr uint32_t kWidth = 32;
    std::vector<uint8_t> pixels(kWidth);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 5);
    }

    MemoryTiff mem;
    writeGrey8(mem, pixels, kWidth, 1);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failReadsAfter(0);
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    mem.resetFaults();
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(PixarLog, UnsupportedDepthOrFormatRejectedAtSetup)
{
    /* The encoder accepts only the depth/format combinations it can
     * guess a data format for: 8/16-bit unsigned, 32-bit IEEE float
     * (and the 11/12-bit special cases).  Everything else fails at
     * encoder setup with a diagnostic naming the bit depth. */
    struct Case
    {
        const char *name;
        uint16_t bps;
        uint16_t sampleFormat; /* 0: leave unset */
    };
    const std::vector<Case> cases = {
        {"10-bit", 10, 0},
        {"16-bit signed", 16, SAMPLEFORMAT_INT},
        {"32-bit unsigned", 32, SAMPLEFORMAT_UINT},
    };

    for (const Case &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *w = mem.open("w", capture.options());
        ASSERT_NE(w, nullptr);
        setFields(w, 8, 1, 1, c.bps, 1);
        if (c.sampleFormat != 0)
        {
            ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLEFORMAT, c.sampleFormat), 1);
        }
        std::vector<uint8_t> buffer(8 * 4, 0);
        EXPECT_EQ(
            TIFFWriteEncodedStrip(w, 0, buffer.data(),
                                  static_cast<tmsize_t>(8 * ((c.bps + 7) / 8))),
            static_cast<tmsize_t>(-1));
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "PixarLogSetupEncode",
                           {"can't handle", "bit linear encodings"}));
        TIFFClose(w);
    }
}

/* ===================================================================== */
/* ported from test/test_pixarlog_write.c                                */
/* ===================================================================== */

namespace
{

constexpr uint32_t kPlwLength = 20;

std::vector<uint8_t> plwMakeBuffer(tmsize_t size)
{
    std::vector<uint8_t> buf((size_t)size);
    for (tmsize_t i = 0; i < size; i++)
    {
        buf[(size_t)i] = (uint8_t)(i * 7);
    }
    return buf;
}

/* tilewidth == 0: stripped image, with RowsPerStrip set unless it is 0. */
TIFF *plwCreate(MemoryTiff &mem, TIFFOpenOptions *opts, uint32_t width,
                uint16_t spp, uint16_t photometric, uint32_t tilewidth,
                uint32_t rowsperstrip)
{
    TIFF *tif = mem.open("w", opts);
    if (tif == nullptr)
    {
        return nullptr;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kPlwLength) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG) ||
        !TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BIT) ||
        (photometric == PHOTOMETRIC_YCBCR &&
         !TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2)) ||
        (tilewidth != 0 && (!TIFFSetField(tif, TIFFTAG_TILEWIDTH, tilewidth) ||
                            !TIFFSetField(tif, TIFFTAG_TILELENGTH, 16))) ||
        (tilewidth == 0 && rowsperstrip != 0 &&
         !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsperstrip)))
    {
        TIFFClose(tif);
        return nullptr;
    }
    return tif;
}

/* Bytes in strip or tile i: the last strip may hold fewer rows. */
tmsize_t plwStrileSize(TIFF *tif, uint32_t i)
{
    if (TIFFIsTiled(tif))
    {
        return TIFFTileSize(tif);
    }
    uint32_t rowsperstrip = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);
    if (rowsperstrip > kPlwLength)
    {
        rowsperstrip = kPlwLength;
    }
    uint32_t rows = kPlwLength - i * rowsperstrip;
    if (rows > rowsperstrip)
    {
        rows = rowsperstrip;
    }
    return TIFFVStripSize(tif, rows);
}

/* Write every strip or tile with the same content, then read the file
 * back and compare. */
void plwTestWrite(uint32_t width, uint16_t spp, uint32_t tilewidth,
                  uint32_t rowsperstrip)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TIFF *tif = plwCreate(mem, cap.options(), width, spp,
                          spp == 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK,
                          tilewidth, rowsperstrip);
    ASSERT_NE(tif, nullptr);
    const tmsize_t size = plwStrileSize(tif, 0);
    const uint32_t count =
        TIFFIsTiled(tif) ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
    std::vector<uint8_t> buf = plwMakeBuffer(size);
    for (uint32_t i = 0; i < count; i++)
    {
        const tmsize_t cc = plwStrileSize(tif, i);
        const tmsize_t written =
            TIFFIsTiled(tif) ? TIFFWriteEncodedTile(tif, i, buf.data(), cc)
                             : TIFFWriteEncodedStrip(tif, i, buf.data(), cc);
        ASSERT_EQ(written, cc)
            << "width=" << width << " spp=" << spp << " tilewidth=" << tilewidth
            << " rowsperstrip=" << rowsperstrip << ": writing strip/tile " << i
            << " failed";
    }
    TIFFClose(tif);

    tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> readbuf((size_t)size);
    for (uint32_t i = 0; i < count; i++)
    {
        const tmsize_t cc = plwStrileSize(tif, i);
        const tmsize_t got =
            TIFFIsTiled(tif) ? TIFFReadEncodedTile(tif, i, readbuf.data(), cc)
                             : TIFFReadEncodedStrip(tif, i, readbuf.data(), cc);
        ASSERT_EQ(got, cc);
        ASSERT_EQ(memcmp(readbuf.data(), buf.data(), (size_t)cc), 0)
            << "width=" << width << " spp=" << spp << " tilewidth=" << tilewidth
            << " rowsperstrip=" << rowsperstrip << ": strip/tile " << i
            << " does not round trip";
    }
    TIFFClose(tif);
}

/* Writing data that is not a whole number of rows must fail.
 * partialRow < 0 means more rows than RowsPerStrip. */
void plwTestRejected(const char *what, uint32_t width, uint16_t photometric,
                     uint32_t tilewidth, int partialRow)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TIFF *tif = plwCreate(mem, cap.options(), width, 3, photometric, tilewidth,
                          kPlwLength);
    ASSERT_NE(tif, nullptr) << what;
    tmsize_t cc;
    if (partialRow < 0)
    {
        cc = TIFFScanlineSize(tif) * (kPlwLength + 1);
    }
    else if (partialRow)
    {
        const tmsize_t rowsize =
            tilewidth != 0 ? TIFFTileRowSize(tif) : TIFFScanlineSize(tif);
        cc = rowsize + rowsize / 2;
    }
    else
    {
        cc = TIFFStripSize(tif);
    }
    std::vector<uint8_t> buf = plwMakeBuffer(cc);
    const tmsize_t written =
        tilewidth != 0 ? TIFFWriteEncodedTile(tif, 0, buf.data(), cc)
                       : TIFFWriteEncodedStrip(tif, 0, buf.data(), cc);
    TIFFClose(tif);
    EXPECT_EQ(written, -1) << what << ": write was not rejected";
}

} // namespace

TEST_F(PixarLog, StripAndTileLayoutsRoundTrip)
{
    ASSERT_NO_FATAL_FAILURE(plwTestWrite(40, 1, 0, 8));
    ASSERT_NO_FATAL_FAILURE(plwTestWrite(40, 3, 0, 8));
    /* RowsPerStrip not set. */
    ASSERT_NO_FATAL_FAILURE(plwTestWrite(40, 3, 0, 0));
    ASSERT_NO_FATAL_FAILURE(plwTestWrite(32, 3, 32, 0));
    /* Tiles narrower than the image. */
    ASSERT_NO_FATAL_FAILURE(plwTestWrite(40, 3, 16, 0));
}

TEST_F(PixarLog, NonWholeRowWritesAreRejected)
{
    /* Instead of reading past the end of the caller's buffer. */
    ASSERT_NO_FATAL_FAILURE(
        plwTestRejected("partial row in strip", 40, PHOTOMETRIC_RGB, 0, 1));
    ASSERT_NO_FATAL_FAILURE(
        plwTestRejected("partial row in tile", 40, PHOTOMETRIC_RGB, 16, 1));
    ASSERT_NO_FATAL_FAILURE(
        plwTestRejected("too many rows in strip", 40, PHOTOMETRIC_RGB, 0, -1));
    /* 32x10 YCbCr 2x2 blocks of 6 bytes: 1920 bytes, not a multiple of
     * the 63 * 3 = 189 samples of a PixarLog row. */
    ASSERT_NO_FATAL_FAILURE(
        plwTestRejected("YCbCr subsampled strip", 63, PHOTOMETRIC_YCBCR, 0, 0));
}

/* ===================================================================== */
/* ported from test/test_pixarlog_stale_tags.c                           */
/*                                                                       */
/* PixarLogClose() rewrites BitsPerSample to 8 just before the directory */
/* is written.  ColorMap and TransferFunction have 1<<BitsPerSample      */
/* entries per plane for the BitsPerSample in effect when they were set: */
/* increasing it (1 or 4 to 8) causes an OOB read in the directory       */
/* writer (bugzilla 2604), and decreasing it (16 to 8, for               */
/* PIXARLOGDATAFMT_16BIT) writes a tag sized for 16 bits next to         */
/* BitsPerSample=8.  The fix invalidates the tags before the directory   */
/* is written.  The directory writer writes as many entries as were      */
/* stored, so the written IFD itself is checked as well as reading the   */
/* file back.                                                            */
/* ===================================================================== */

namespace
{

/* Whether the first IFD of the little-endian classic file has an entry
 * for `tag`, parsed from the raw bytes because libtiff does not report
 * every entry of the file through its API. */
::testing::AssertionResult plsIfdHasTag(const std::vector<uint8_t> &data,
                                        uint16_t tag)
{
    auto get16 = [&](size_t off)
    { return (uint32_t)data[off] | ((uint32_t)data[off + 1] << 8); };
    auto get32 = [&](size_t off)
    { return get16(off) | (get16(off + 2) << 16); };
    if (data.size() < 8 || data[0] != 'I' || data[1] != 'I' || data[2] != 42 ||
        data[3] != 0)
    {
        return ::testing::AssertionFailure() << "not a classic LE file";
    }
    const uint32_t off = get32(4);
    if (off + 2 > data.size())
    {
        return ::testing::AssertionFailure() << "IFD offset out of range";
    }
    const uint32_t n = get16(off);
    for (uint32_t i = 0; i < n; i++)
    {
        const size_t entry = off + 2 + (size_t)i * 12;
        if (entry + 12 > data.size())
        {
            return ::testing::AssertionFailure() << "truncated IFD";
        }
        if (get16(entry) == tag)
        {
            return ::testing::AssertionSuccess();
        }
    }
    return ::testing::AssertionFailure() << "tag " << tag << " not present";
}

/* A table set for a BitsPerSample lower than the 8 the codec forces
 * must be dropped before the directory is written. */
void plsCheckLowBps(bool useColormap, uint16_t bps)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TIFF *tif = mem.open("wl", cap.options());
        ASSERT_NE(tif, nullptr);
        const uint32_t w = 64, h = 4;
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, w);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, h);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG);
        TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BIT);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                     useColormap ? PHOTOMETRIC_PALETTE
                                 : PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, h);

        const uint32_t n = 1u << bps;
        std::vector<uint16_t> table(n);
        for (uint32_t i = 0; i < n; i++)
        {
            table[i] = (uint16_t)(i * 65535u / (n > 1 ? n - 1 : 1));
        }
        if (useColormap)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COLORMAP, table.data(),
                                   table.data(), table.data()),
                      1);
        }
        else
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table.data()),
                      1);
        }

        /* PIXARLOGDATAFMT_8BIT input is one byte per sample, independent
         * of the low BitsPerSample tag, which TIFFStripSize() would
         * use. */
        const tmsize_t sz = (tmsize_t)w * h;
        std::vector<unsigned char> buf((size_t)sz, 0);
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(), sz), sz)
            << "bps " << bps;
        ASSERT_EQ(TIFFWriteDirectory(tif), 1) << "bps " << bps;
        TIFFClose(tif);
    }

    const uint32_t tag =
        useColormap ? TIFFTAG_COLORMAP : TIFFTAG_TRANSFERFUNCTION;
    EXPECT_FALSE(plsIfdHasTag(mem.data(), (uint16_t)tag))
        << "bps " << bps << ": table written although BPS changed to 8";

    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    uint16_t outBps = 0;
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &outBps);
    uint16_t *r, *g, *b;
    const int hasTable =
        useColormap ? TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b)
                    : TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
    TIFFClose(tif);
    EXPECT_EQ(outBps, 8) << "bps " << bps;
    EXPECT_EQ(hasTable, 0)
        << "bps " << bps
        << ": table should have been dropped (BPS changed to 8)";
}

/* A table set for the PIXARLOGDATAFMT_16BIT BitsPerSample of 16 must be
 * dropped when the codec forces 8; one set for PIXARLOGDATAFMT_8BIT
 * keeps BitsPerSample at 8 and must survive.  Reading the file back
 * must not produce any warning. */
void plsCheckTable(int datafmt, bool useColormap, bool expectTable,
                   const char *name)
{
    const uint32_t entries = datafmt == PIXARLOGDATAFMT_16BIT ? 65536U : 256U;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TIFF *tif = mem.open("wl", cap.options());
        ASSERT_NE(tif, nullptr) << name;
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, datafmt), 1)
            << name;

        std::vector<uint16_t> table(entries);
        for (uint32_t i = 0; i < entries; i++)
        {
            table[i] = (uint16_t)(entries == 256U ? i * 257U : i);
        }
        if (useColormap)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COLORMAP, table.data(),
                                   table.data(), table.data()),
                      1)
                << name << ": cannot set ColorMap";
        }
        else
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table.data()),
                      1)
                << name << ": cannot set TransferFunction";
        }

        const tmsize_t sz = TIFFScanlineSize(tif);
        ASSERT_GT(sz, 0) << name;
        std::vector<unsigned char> buf((size_t)sz, 0);
        for (uint32_t y = 0; y < 2; y++)
        {
            ASSERT_EQ(TIFFWriteEncodedStrip(tif, y, buf.data(), sz), sz)
                << name << ": cannot write strip " << y;
        }
        TIFFClose(tif);
    }

    const uint32_t tag =
        useColormap ? TIFFTAG_COLORMAP : TIFFTAG_TRANSFERFUNCTION;
    EXPECT_EQ((bool)plsIfdHasTag(mem.data(), (uint16_t)tag), expectTable)
        << name << ": table " << (expectTable ? "missing from" : "present in")
        << " the written "
        << "IFD";

    ErrorCapture readCap;
    TIFF *tif = mem.open("r", readCap.options());
    ASSERT_NE(tif, nullptr) << name;
    uint16_t bps = 0;
    uint16_t *r, *g, *b;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    const int hasTable =
        useColormap ? TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b)
                    : TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
    TIFFClose(tif);
    EXPECT_EQ(bps, 8) << name;
    EXPECT_TRUE(readCap.warnings().empty())
        << name << ": " << readCap.warnings().size()
        << " warning(s) reading the directory back; a wrong-sized table "
           "was written";
    EXPECT_EQ(hasTable != 0, expectTable)
        << name
        << (expectTable
                ? ": table should have survived (no BitsPerSample change)"
                : ": table should have been dropped");
}

} // namespace

TEST_F(PixarLog, LowBpsTablesAreDroppedWhenCloseForcesEightBit)
{
    ASSERT_NO_FATAL_FAILURE(plsCheckLowBps(false, 1)) << "tf-bps1";
    ASSERT_NO_FATAL_FAILURE(plsCheckLowBps(false, 4)) << "tf-bps4";
    ASSERT_NO_FATAL_FAILURE(plsCheckLowBps(true, 1)) << "cmap-bps1";
    ASSERT_NO_FATAL_FAILURE(plsCheckLowBps(true, 4)) << "cmap-bps4";
}

TEST_F(PixarLog, SixteenBitTablesAreDroppedAndEightBitTablesSurvive)
{
    ASSERT_NO_FATAL_FAILURE(
        plsCheckTable(PIXARLOGDATAFMT_16BIT, true, false, "cmap-16bit"));
    ASSERT_NO_FATAL_FAILURE(
        plsCheckTable(PIXARLOGDATAFMT_16BIT, false, false, "xfer-16bit"));
    ASSERT_NO_FATAL_FAILURE(
        plsCheckTable(PIXARLOGDATAFMT_8BIT, true, true, "cmap-8bit"));
    ASSERT_NO_FATAL_FAILURE(
        plsCheckTable(PIXARLOGDATAFMT_8BIT, false, true, "xfer-8bit"));
}
