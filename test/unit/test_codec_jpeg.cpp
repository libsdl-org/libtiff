/*
 * Black-box tests of the JPEG codec (tif_jpeg.c, new-style
 * COMPRESSION_JPEG per TIFF Technical Note #2) through the public API.
 * Old-style JPEG (COMPRESSION_OJPEG) is out of scope.
 *
 * JPEG is lossy and the compressed bytes depend on the JPEG library
 * underneath (IJG libjpeg, libjpeg-turbo, mozjpeg, 8- or 12-bit), so
 * unlike the other codec suites these tests never pin encoded bytes,
 * exact compressed sizes, or the wording of diagnostics the JPEG
 * library itself produces (reported under the "JPEGLib" module).  They
 * pin what libtiff owns: pseudo-tag handling, size reporting, which
 * operations succeed or fail, and libtiff's own diagnostics.  Decoded
 * pixels are compared against the input on smooth images with
 * deliberately generous tolerances, so that a different JPEG
 * implementation still passes.
 *
 * Decoder robustness is tested with hand-assembled files (RawTiff)
 * whose JPEG streams disagree with the TIFF directory.
 */

#include <algorithm>
#include <cstdint>
#include <cstdlib>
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

/* Maximum per-sample error accepted for a greyscale round trip of a
 * smooth ramp at default quality.  Observed error is 1-2 grey levels
 * with libjpeg-turbo; the margin absorbs other DCT implementations. */
constexpr int kGreyTolerance = 6;

/* Maximum per-sample error for an RGB round trip through libtiff's
 * RGB<->YCbCr conversion (no subsampling).  Colour conversion rounding
 * adds to the DCT error. */
constexpr int kRgbTolerance = 12;

/* Maximum per-sample error for a 2x2 chroma-subsampled round trip of
 * an image whose chroma varies slowly. */
constexpr int kSubsampledTolerance = 16;

// Every test skips when the codec is not compiled in.
class Jpeg : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
        {
            GTEST_SKIP() << "JPEG codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit greyscale JPEG image.
void setGreyFields(TIFF *tif, uint32_t width, uint32_t length,
                   uint32_t rowsPerStrip)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

// A smooth greyscale ramp which compresses gently.
std::vector<uint8_t> greyRamp(uint32_t width, uint32_t length)
{
    std::vector<uint8_t> pixels(width * length);
    for (uint32_t y = 0; y < length; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            pixels[y * width + x] = static_cast<uint8_t>(x * 4 + y * 2);
        }
    }
    return pixels;
}

// A smooth RGB gradient: slow luminance and chroma variation.
std::vector<uint8_t> rgbRamp(uint32_t width, uint32_t length)
{
    std::vector<uint8_t> pixels(width * length * 3);
    for (uint32_t y = 0; y < length; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            uint8_t *px = &pixels[(y * width + x) * 3];
            px[0] = static_cast<uint8_t>(40 + x * 3);
            px[1] = static_cast<uint8_t>(60 + y * 3);
            px[2] = 110;
        }
    }
    return pixels;
}

int maxAbsDiff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    EXPECT_EQ(a.size(), b.size());
    int worst = 0;
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; i++)
    {
        const int d = std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
        if (d > worst)
        {
            worst = d;
        }
    }
    return worst;
}

// Write `pixels` as a greyscale JPEG file via the scanline interface.
void writeGreyJpeg(MemoryTiff &mem, const char *mode, uint32_t width,
                   uint32_t length, uint32_t rowsPerStrip,
                   const std::vector<uint8_t> &pixels, int quality = -1,
                   int tablesMode = -1)
{
    TIFF *tif = mem.open(mode);
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, width, length, rowsPerStrip);
    if (quality >= 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGQUALITY, quality), 1);
    }
    if (tablesMode >= 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLESMODE, tablesMode), 1);
    }
    for (uint32_t y = 0; y < length; y++)
    {
        std::vector<uint8_t> row(&pixels[y * width],
                                 &pixels[y * width] + width);
        ASSERT_EQ(TIFFWriteScanline(tif, row.data(), y, 0), 1) << y;
    }
    TIFFClose(tif);
}

// Read a greyscale file back through the scanline interface, expecting
// no diagnostics.
std::vector<uint8_t> readGreyScanlines(MemoryTiff &mem, uint32_t width,
                                       uint32_t length)
{
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    std::vector<uint8_t> out(width * length);
    for (uint32_t y = 0; y < length; y++)
    {
        EXPECT_EQ(TIFFReadScanline(tif, &out[y * width], y, 0), 1) << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    return out;
}

// The raw (compressed) bytes of strip 0.
std::vector<uint8_t> rawStrip0(MemoryTiff &mem)
{
    TIFF *tif = mem.open("r");
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    const tmsize_t rawSize = TIFFRawStripSize(tif, 0);
    EXPECT_GT(rawSize, 0);
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    EXPECT_EQ(TIFFReadRawStrip(tif, 0, raw.data(), rawSize), rawSize);
    TIFFClose(tif);
    return raw;
}

/*
 * Build a one-IFD single-strip JPEG file around a hand-assembled strip.
 * `byteCount` may disagree with strip.size() deliberately, and
 * `jpegTables`, when non-null, is written as a JPEGTables entry.
 */
void buildJpegFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint16_t samplesPerPixel,
                   uint16_t photometric, uint32_t byteCount,
                   const std::vector<uint8_t> *jpegTables = nullptr)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        samplesPerPixel == 3 ? raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8})
                             : raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_JPEG}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {photometric}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {samplesPerPixel}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {length}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {byteCount}),
    };
    if (jpegTables != nullptr)
    {
        entries.push_back(RawTiff::entryRaw(TIFFTAG_JPEGTABLES,
                                            7 /* UNDEFINED */,
                                            jpegTables->size(), *jpegTables));
    }
    raw.addIfd(entries);
    mem.data() = raw.bytes();
}

} // namespace

TEST_F(Jpeg, CodecIsRegisteredWithPinnedMaxRatio)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_JPEG);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "JPEG");

    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);
    /* The anti-decompression-bomb heuristic for 8-bit JPEG. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 256u);
    TIFFClose(tif);
}

TEST_F(Jpeg, PseudoTagDefaultsArePinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);

    int value = -1;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_JPEGQUALITY, &value), 1);
    EXPECT_EQ(value, 75); /* the IJG default */
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_JPEGCOLORMODE, &value), 1);
    EXPECT_EQ(value, JPEGCOLORMODE_RAW);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLESMODE, &value), 1);
    EXPECT_EQ(value, JPEGTABLESMODE_QUANT | JPEGTABLESMODE_HUFF);

    /* JPEGTables is not reported before anything has been encoded. */
    uint32_t count = 0;
    void *tables = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &tables), 0);
    TIFFClose(tif);
}

TEST_F(Jpeg, QualityIsNotRangeChecked)
{
    /* Surprise: TIFFSetField accepts any quality value; libtiff performs
     * no validation and hands the value to the JPEG library at encode
     * time, which clamps it to its own range.  Out-of-range values are
     * stored and returned verbatim, and encoding still succeeds. */
    const std::vector<uint8_t> pixels = greyRamp(16, 16);
    for (int quality : {150, 0, -3})
    {
        SCOPED_TRACE(quality);
        MemoryTiff mem;
        TIFF *tif = mem.open("w");
        ASSERT_NE(tif, nullptr);
        setGreyFields(tif, 16, 16, 16);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGQUALITY, quality), 1);
        int stored = -999;
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_JPEGQUALITY, &stored), 1);
        EXPECT_EQ(stored, quality);
        for (uint32_t y = 0; y < 16; y++)
        {
            std::vector<uint8_t> row(&pixels[y * 16], &pixels[y * 16] + 16);
            ASSERT_EQ(TIFFWriteScanline(tif, row.data(), y, 0), 1) << y;
        }
        TIFFClose(tif);
    }
}

TEST_F(Jpeg, QualityAffectsCompressedSize)
{
    /* No exact sizes (they belong to the JPEG library); only that a
     * higher quality produces a larger strip on textured data. */
    constexpr uint32_t kDim = 32;
    std::vector<uint8_t> pixels(kDim * kDim);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>((i * 19 + (i / kDim) * 31) % 251);
    }

    MemoryTiff low;
    writeGreyJpeg(low, "wl", kDim, kDim, kDim, pixels, 10);
    MemoryTiff high;
    writeGreyJpeg(high, "wl", kDim, kDim, kDim, pixels, 90);

    const std::vector<uint8_t> lowRaw = rawStrip0(low);
    const std::vector<uint8_t> highRaw = rawStrip0(high);
    ASSERT_FALSE(lowRaw.empty());
    ASSERT_FALSE(highRaw.empty());
    EXPECT_GT(highRaw.size(), lowRaw.size());
}

TEST_F(Jpeg, GreySingleStripRoundTripWithinTolerance)
{
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kDim, kDim, kDim, pixels);

    /* Read through the encoded-strip interface. */
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    const tmsize_t stripSize = TIFFStripSize(tif);
    ASSERT_EQ(stripSize, static_cast<tmsize_t>(kDim * kDim));
    std::vector<uint8_t> out(static_cast<size_t>(stripSize));
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(), stripSize), stripSize);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);

    /* And through the scanline interface. */
    const std::vector<uint8_t> rows = readGreyScanlines(mem, kDim, kDim);
    EXPECT_LE(maxAbsDiff(rows, pixels), kGreyTolerance);
}

TEST_F(Jpeg, GreyMultiStripRoundTripWithinTolerance)
{
    /* RowsPerStrip must be a multiple of 8 (the JPEG MCU height) for a
     * multi-strip greyscale image; 24 rows in strips of 8 gives 3. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 24;
    constexpr uint32_t kRowsPerStrip = 8;
    const std::vector<uint8_t> pixels = greyRamp(kWidth, kLength);
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kWidth, kLength, kRowsPerStrip, pixels);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(tif), 3u);
    std::vector<uint8_t> out(kWidth * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFReadScanline(tif, &out[y * kWidth], y, 0), 1) << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}

struct Format
{
    const char *name;
    const char *mode;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class JpegFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
        {
            GTEST_SKIP() << "JPEG codec not configured";
        }
    }
};

INSTANTIATE_TEST_SUITE_P(Formats, JpegFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(JpegFormat, GreyRoundTrip)
{
    /* JPEG data is byte-oriented, so the container's byte order and
     * BigTIFF layout must not affect an 8-bit round trip. */
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setGreyFields(w, kDim, kDim, kDim);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}

TEST_F(Jpeg, RgbRoundTripThroughYcbcrConversion)
{
    /* With PHOTOMETRIC_YCBCR and JPEGCOLORMODE_RGB the application
     * supplies and receives RGB while libtiff and the JPEG library
     * convert; the file itself advertises YCbCr.  Subsampling 1x1
     * keeps the comparison to colour-conversion and DCT error. */
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = rgbRamp(kDim, kDim);

    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, kDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, kDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_ROWSPERSTRIP, kDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    for (uint32_t y = 0; y < kDim; y++)
    {
        std::vector<uint8_t> row(&pixels[y * kDim * 3],
                                 &pixels[y * kDim * 3] + kDim * 3);
        ASSERT_EQ(TIFFWriteScanline(w, row.data(), y, 0), 1) << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    /* The file advertises YCbCr whatever the writer's colour mode. */
    uint16_t photometric = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_PHOTOMETRIC, &photometric), 1);
    EXPECT_EQ(photometric, PHOTOMETRIC_YCBCR);
    /* The reader asks for RGB and never sees YCbCr samples. */
    ASSERT_EQ(TIFFSetField(r, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    ASSERT_EQ(TIFFScanlineSize(r), static_cast<tmsize_t>(kDim * 3));
    std::vector<uint8_t> out(kDim * kDim * 3);
    for (uint32_t y = 0; y < kDim; y++)
    {
        ASSERT_EQ(TIFFReadScanline(r, &out[y * kDim * 3], y, 0), 1) << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
    EXPECT_LE(maxAbsDiff(out, pixels), kRgbTolerance);
}

TEST_F(Jpeg, SubsampledSizeReportingIsPinned)
{
    /* What the size queries report for 2x2-subsampled YCbCr, in both
     * colour modes.  In raw mode a 2x2 sampling block of 16x16 pixels
     * holds 4 Y + Cb + Cr = 6 samples: a 16-pixel row averages
     * 8 blocks * 6 bytes / 2 rows = 24 bytes.  With JPEGCOLORMODE_RGB
     * the handle reports up-sampled (full RGB) sizes instead. */
    constexpr uint32_t kDim = 16;
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kDim), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kDim), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kDim), 1);

    EXPECT_EQ(TIFFScanlineSize(tif), static_cast<tmsize_t>(24));
    /* 48 bytes per two-row sampling row */
    EXPECT_EQ(TIFFVStripSize(tif, kDim), static_cast<tmsize_t>(384));
    EXPECT_EQ(TIFFStripSize(tif), static_cast<tmsize_t>(384));

    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    EXPECT_EQ(TIFFScanlineSize(tif), static_cast<tmsize_t>(kDim * 3));
    EXPECT_EQ(TIFFVStripSize(tif, kDim),
              static_cast<tmsize_t>(kDim * kDim * 3));
    EXPECT_EQ(TIFFStripSize(tif), static_cast<tmsize_t>(kDim * kDim * 3));
    TIFFClose(tif);
}

namespace
{

// Write a 2x2-subsampled YCbCr JPEG file from RGB input data.
void writeSubsampledRgb(MemoryTiff &mem, uint32_t width, uint32_t length,
                        const std::vector<uint8_t> &rgb)
{
    TIFF *tif = mem.open("wl");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, const_cast<uint8_t *>(rgb.data()),
                                    static_cast<tmsize_t>(rgb.size())),
              static_cast<tmsize_t>(rgb.size()));
    TIFFClose(tif);
}

} // namespace

TEST_F(Jpeg, SubsampledRoundTripThroughRGBAImage)
{
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> pixels = rgbRamp(kWidth, kLength);
    MemoryTiff mem;
    writeSubsampledRgb(mem, kWidth, kLength, pixels);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t h = 0, v = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &h, &v), 1);
    EXPECT_EQ(h, 2);
    EXPECT_EQ(v, 2);

    /* TIFFReadRGBAImage enables the RGB colour mode itself; the raster
     * is bottom-up. */
    std::vector<uint32_t> raster(kWidth * kLength);
    ASSERT_EQ(TIFFReadRGBAImage(tif, kWidth, kLength, raster.data(), 1), 1);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);

    int worst = 0;
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            const uint32_t px = raster[(kLength - 1 - y) * kWidth + x];
            const uint8_t *in = &pixels[(y * kWidth + x) * 3];
            const int dr = std::abs(static_cast<int>(TIFFGetR(px)) - in[0]);
            const int dg = std::abs(static_cast<int>(TIFFGetG(px)) - in[1]);
            const int db = std::abs(static_cast<int>(TIFFGetB(px)) - in[2]);
            worst = std::max({worst, dr, dg, db});
            EXPECT_EQ(TIFFGetA(px), 255u);
        }
    }
    EXPECT_LE(worst, kSubsampledTolerance);
}

TEST_F(Jpeg, ScanlineAccessToSubsampledDataIsRejected)
{
    /* In the default raw colour mode, downsampled YCbCr data has no
     * scanline representation, and TIFFReadScanline fails with
     * libtiff's own diagnostic. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    MemoryTiff mem;
    writeSubsampledRgb(mem, kWidth, kLength, rgbRamp(kWidth, kLength));

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> row(static_cast<size_t>(TIFFScanlineSize(tif)));
    EXPECT_EQ(TIFFReadScanline(tif, row.data(), 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFReadScanline",
                       {"downsampled JPEG", "JPEGCOLORMODE_RGB"}));
    TIFFClose(tif);
}

TEST_F(Jpeg, JpegTablesFieldIsWrittenByDefault)
{
    /* The default JPEGTABLESMODE writes the quantisation and Huffman
     * tables once, into a JPEGTables directory entry holding an
     * abbreviated JPEG datastream (SOI ... EOI). */
    constexpr uint32_t kDim = 16;
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kDim, kDim, kDim, greyRamp(kDim, kDim));

    TIFF *tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    uint32_t count = 0;
    void *tables = nullptr;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &tables), 1);
    ASSERT_NE(tables, nullptr);
    ASSERT_GT(count, 4u);
    const uint8_t *bytes = static_cast<const uint8_t *>(tables);
    EXPECT_EQ(bytes[0], 0xFF); /* SOI */
    EXPECT_EQ(bytes[1], 0xD8);
    EXPECT_EQ(bytes[count - 2], 0xFF); /* EOI */
    EXPECT_EQ(bytes[count - 1], 0xD9);
    TIFFClose(tif);
}

TEST_F(Jpeg, TablesModeZeroOmitsTablesAndStillDecodes)
{
    /* With JPEGTABLESMODE 0 every strip carries its own tables: no
     * JPEGTables entry is written and decoding still works. */
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kDim, kDim, kDim, pixels, -1, 0);

    TIFF *tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    uint32_t count = 0;
    void *tables = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &tables), 0);
    TIFFClose(tif);

    const std::vector<uint8_t> out = readGreyScanlines(mem, kDim, kDim);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}

TEST_F(Jpeg, SixteenBitSamplesAreRejected)
{
    /* The codec supports the JPEG library's sample width (8, and 12 in
     * dual-mode builds), never 16. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16), 1);
    std::vector<uint16_t> pixels(16 * 16, 0x1234);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size() * 2)),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "JPEGSetupEncode",
                       {"BitsPerSample 16", "not allowed"}));
    TIFFClose(tif);
}

TEST_F(Jpeg, RowsPerStripMustBeAMultipleOfTheMcuHeight)
{
    /* For a multi-strip greyscale image RowsPerStrip must be a multiple
     * of the 8-line MCU. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 6); /* 6 is not a multiple of 8 */
    std::vector<uint8_t> row(16, 0x40);
    EXPECT_EQ(TIFFWriteScanline(tif, row.data(), 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "JPEGSetupEncode",
                       {"RowsPerStrip", "multiple of 8"}));
    TIFFClose(tif);
}

TEST_F(Jpeg, GarbageStripFailsCleanly)
{
    /* A strip which is not a JPEG stream at all: the read fails with an
     * error.  The message text comes from the JPEG library (reported
     * under the "JPEGLib" module), so only its presence is asserted. */
    MemoryTiff mem;
    const std::vector<uint8_t> garbage(64, 0xAB);
    buildJpegFile(mem, garbage, 16, 16, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(garbage.size()));

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(16 * 16, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Jpeg, TruncatedStripReadContract)
{
    /* JPEG libraries differ on truncated streams: libtiff feeds a fake
     * EOI marker to the decoder, which typically decodes what it can
     * and warns ("Premature end of JPEG file" with libjpeg-turbo), but
     * may also error out.  Only the structural contract is asserted:
     * the read either succeeds with a diagnostic or fails with -1, and
     * never crashes or reads out of bounds. */
    constexpr uint32_t kDim = 16;
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kDim, kDim, kDim, greyRamp(kDim, kDim), -1,
                  0 /* standalone stream */);
    std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_GT(strip.size(), 8u);
    strip.resize(strip.size() / 2);

    MemoryTiff mem;
    buildJpegFile(mem, strip, kDim, kDim, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(kDim * kDim, 0xCC);
    const tmsize_t ret = TIFFReadEncodedStrip(
        tif, 0, out.data(), static_cast<tmsize_t>(out.size()));
    EXPECT_TRUE(ret == static_cast<tmsize_t>(out.size()) || ret == -1)
        << "unexpected return " << ret;
    EXPECT_FALSE(capture.errors().empty() && capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(Jpeg, ZeroByteCountStripFails)
{
    /* Surprise: a zero StripByteCounts entry is not caught by libtiff's
     * own "Invalid strip byte count" check in TIFFFillStrip, because
     * JPEG strips are read through the chunked-read path; the empty
     * buffer reaches the JPEG library, whose parse error is reported
     * instead.  The read still fails cleanly with -1. */
    MemoryTiff mem;
    const std::vector<uint8_t> strip(16, 0x00);
    buildJpegFile(mem, strip, 16, 16, 1, PHOTOMETRIC_MINISBLACK,
                  0 /* byte count */);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(16 * 16, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Jpeg, BogusJpegTablesFieldIsRejected)
{
    /* A JPEGTables entry which is not an abbreviated JPEG datastream:
     * decoding fails, ending with libtiff's own diagnostic (the JPEG
     * library reports the underlying parse failure first). */
    constexpr uint32_t kDim = 16;
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kDim, kDim, kDim, greyRamp(kDim, kDim), -1,
                  0 /* strip needs no tables */);
    const std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_FALSE(strip.empty());

    const std::vector<uint8_t> bogusTables = {1, 2,  3,  4,  5,  6,  7,  8,
                                              9, 10, 11, 12, 13, 14, 15, 16};
    MemoryTiff mem;
    buildJpegFile(mem, strip, kDim, kDim, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), &bogusTables);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(kDim * kDim, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Bogus JPEGTables field"));
    TIFFClose(tif);
}

TEST_F(Jpeg, ComponentCountMismatchIsRejected)
{
    /* A greyscale (one-component) JPEG stream inside a directory which
     * claims three RGB samples per pixel: the decoder notices the
     * mismatch and refuses rather than under-filling the buffer. */
    constexpr uint32_t kDim = 16;
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kDim, kDim, kDim, greyRamp(kDim, kDim), -1,
                  0 /* standalone stream */);
    const std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildJpegFile(mem, strip, kDim, kDim, 3, PHOTOMETRIC_RGB,
                  static_cast<uint32_t>(strip.size()));

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(kDim * kDim * 3, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Improper JPEG component count"));
    TIFFClose(tif);
}

TEST_F(Jpeg, WriteFaultFailsEncodedStrip)
{
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, kDim, kDim, kDim);

    mem.failWritesAfter(0);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0,
                                    const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    /* Clearing the fault, the same handle can encode the strip. */
    mem.resetFaults();
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0,
                                    const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(tif);

    const std::vector<uint8_t> out = readGreyScanlines(mem, kDim, kDim);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}

TEST_F(Jpeg, ReadFaultFailsEncodedStrip)
{
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kDim, kDim, kDim, pixels);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    mem.failReadsAfter(0);
    std::vector<uint8_t> out(kDim * kDim, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_FALSE(capture.errors().empty());

    /* After clearing the fault, the same handle reads the strip. */
    mem.resetFaults();
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    TIFFClose(tif);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}
