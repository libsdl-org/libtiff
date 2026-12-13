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
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_image_compare.h"
#include "tiff_test_support.h"
#include "tiffio.h"
#include <memory>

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
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * length);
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
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * length * 3);
    for (uint32_t y = 0; y < length; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            uint8_t *px = &pixels[(static_cast<size_t>(y) * width + x) * 3];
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
        std::vector<uint8_t> row(&pixels[static_cast<size_t>(y) * width],
                                 &pixels[static_cast<size_t>(y) * width] +
                                     width);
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
    std::vector<uint8_t> out(static_cast<size_t>(width) * length);
    for (uint32_t y = 0; y < length; y++)
    {
        EXPECT_EQ(
            TIFFReadScanline(tif, &out[static_cast<size_t>(y) * width], y, 0),
            1)
            << y;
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
 * RowsPerStrip is `rowsPerStrip`, or the image length if that is zero;
 * with `writeRowsPerStrip` false the entry is left out.
 */
void buildJpegFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint16_t samplesPerPixel,
                   uint16_t photometric, uint32_t byteCount,
                   const std::vector<uint8_t> *jpegTables = nullptr,
                   const std::vector<uint16_t> &ycbcrSubsampling = {},
                   uint16_t bitsPerSample = 8, uint32_t rowsPerStrip = 0,
                   bool writeRowsPerStrip = true)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        samplesPerPixel == 3
            ? raw.entryShort(TIFFTAG_BITSPERSAMPLE,
                             {bitsPerSample, bitsPerSample, bitsPerSample})
            : raw.entryShort(TIFFTAG_BITSPERSAMPLE, {bitsPerSample}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_JPEG}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {photometric}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {samplesPerPixel}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {byteCount}),
    };
    if (writeRowsPerStrip)
    {
        entries.push_back(raw.entryLong(
            TIFFTAG_ROWSPERSTRIP, {rowsPerStrip != 0 ? rowsPerStrip : length}));
    }
    if (jpegTables != nullptr)
    {
        entries.push_back(RawTiff::entryRaw(TIFFTAG_JPEGTABLES,
                                            7 /* UNDEFINED */,
                                            jpegTables->size(), *jpegTables));
    }
    if (!ycbcrSubsampling.empty())
    {
        entries.push_back(
            raw.entryShort(TIFFTAG_YCBCRSUBSAMPLING,
                           {ycbcrSubsampling.at(0), ycbcrSubsampling.at(1)}));
    }
    raw.addIfd(std::move(entries));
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
            std::vector<uint8_t> row(&pixels[static_cast<size_t>(y) * 16],
                                     &pixels[static_cast<size_t>(y) * 16] + 16);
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
    std::vector<uint8_t> pixels(static_cast<size_t>(kDim) * kDim);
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
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(
            TIFFReadScanline(tif, &out[static_cast<size_t>(y) * kWidth], y, 0),
            1)
            << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    EXPECT_LE(maxAbsDiff(out, pixels), kGreyTolerance);
}

namespace
{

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

} // namespace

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
        std::vector<uint8_t> row(&pixels[static_cast<size_t>(y) * kDim * 3],
                                 &pixels[static_cast<size_t>(y) * kDim * 3] +
                                     static_cast<size_t>(kDim) * 3);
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
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim * 3);
    for (uint32_t y = 0; y < kDim; y++)
    {
        ASSERT_EQ(
            TIFFReadScanline(r, &out[static_cast<size_t>(y) * kDim * 3], y, 0),
            1)
            << y;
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
    std::vector<uint32_t> raster(static_cast<size_t>(kWidth) * kLength);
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
            const uint8_t *in =
                &pixels[(static_cast<size_t>(y) * kWidth + x) * 3];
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

/*
 * ITU L*a*b* (PHOTOMETRIC_ITULAB) with chroma subsampling, issue #39.
 *
 * RFC 2301 (TIFF-FX) allows the a* and b* components of a JPEG-compressed
 * ITULAB image to be subsampled relative to L*, signalled by the
 * YCbCrSubSampling tag (renamed ChromaSubSampling there; its default is
 * 2,2).  libjpeg up-samples on decode, so the application always reads
 * and writes full-resolution, pixel-interleaved L*a*b* samples.
 */
namespace
{

/* The luminance (first component) sampling factors recorded in the SOF0
 * marker of a JPEG stream, as 0xHV; zero if there is no such marker. */
uint8_t sofLumaSampling(const std::vector<uint8_t> &jpeg)
{
    for (size_t i = 0; i + 11 < jpeg.size(); i++)
    {
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xc0)
        {
            /* FF C0, length(2), precision, height(2), width(2),
             * component count, then id and HV for component 1 */
            return jpeg[i + 11];
        }
    }
    return 0;
}

/* Write an 8-bit, three-sample ITULAB JPEG file in one contiguous strip,
 * setting YCbCrSubSampling only when `h` is non-zero.  JPEGTables are
 * disabled so that the strip is a self-contained JPEG stream. */
void writeItulab(MemoryTiff &mem, uint32_t width, uint32_t length,
                 const std::vector<uint8_t> &lab, uint16_t h = 0,
                 uint16_t v = 0)
{
    TIFF *tif = mem.open("wl");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_ITULAB), 1);
    if (h != 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, h, v), 1);
    }
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLESMODE, 0), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, length), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, const_cast<uint8_t *>(lab.data()),
                                    static_cast<tmsize_t>(lab.size())),
              static_cast<tmsize_t>(lab.size()));
    TIFFClose(tif);
}

/* Read a three-sample image back through the scanline interface,
 * expecting full-resolution scanlines and no diagnostics. */
std::vector<uint8_t> readInterleavedScanlines(MemoryTiff &mem, uint32_t width,
                                              uint32_t length)
{
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    EXPECT_EQ(TIFFScanlineSize(tif), static_cast<tmsize_t>(width * 3));
    EXPECT_EQ(TIFFStripSize(tif), static_cast<tmsize_t>(width * length * 3));
    std::vector<uint8_t> out(static_cast<size_t>(width) * length * 3);
    for (uint32_t y = 0; y < length; y++)
    {
        EXPECT_EQ(TIFFReadScanline(
                      tif, &out[static_cast<size_t>(y) * width * 3], y, 0),
                  1)
            << y;
    }
    for (const auto &e : capture.errors())
    {
        ADD_FAILURE() << "unexpected error: " << e;
    }
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
    return out;
}

} // namespace

TEST_F(Jpeg, ItulabSubsampledRoundTrip)
{
    /* An explicit YCbCrSubSampling of 2,2 produces a 2x2-subsampled JPEG
     * stream, which reads back up-sampled at full resolution. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> lab = rgbRamp(kWidth, kLength);
    MemoryTiff mem;
    writeItulab(mem, kWidth, kLength, lab, 2, 2);

    EXPECT_EQ(sofLumaSampling(rawStrip0(mem)), 0x22);
    const std::vector<uint8_t> out =
        readInterleavedScanlines(mem, kWidth, kLength);
    EXPECT_LE(maxAbsDiff(out, lab), kSubsampledTolerance);
}

TEST_F(Jpeg, ItulabSubsampledMaxRatioMatchesYcbcr)
{
    /* Subsampled ITULAB compresses like subsampled YCbCr, so the
     * anti-decompression-bomb heuristic allows the same ratio. */
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_ITULAB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 512u);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 256u);
    /* Subsampling that TIFF-FX does not allow must not return 0, which
     * would switch the decompression-bomb heuristic off. */
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 1, 2), 1);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 256u);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 4, 4), 1);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 256u);
    TIFFClose(tif);
}

TEST_F(Jpeg, ItulabUnsetSubsamplingWritesUnsubsampledStream)
{
    /* Without an explicit YCbCrSubSampling the writer keeps its former
     * behaviour and does not subsample, and such files (including those
     * written by earlier libtiff releases) still read back even though
     * the tag's default is 2,2. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> lab = rgbRamp(kWidth, kLength);
    MemoryTiff mem;
    writeItulab(mem, kWidth, kLength, lab);

    EXPECT_EQ(sofLumaSampling(rawStrip0(mem)), 0x11);
    const std::vector<uint8_t> out =
        readInterleavedScanlines(mem, kWidth, kLength);
    EXPECT_LE(maxAbsDiff(out, lab), kRgbTolerance);
}

TEST_F(Jpeg, ItulabSubsampledStreamDecodesWithTag)
{
    /* The layout of the TIFF-FX conformance image c03x_02x.tif from
     * issue #39: YCbCrSubSampling 2,2 and a 2x2-subsampled stream. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> lab = rgbRamp(kWidth, kLength);
    MemoryTiff src;
    writeItulab(src, kWidth, kLength, lab, 2, 2);
    const std::vector<uint8_t> strip = rawStrip0(src);
    ASSERT_EQ(sofLumaSampling(strip), 0x22);

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, kLength, 3, PHOTOMETRIC_ITULAB,
                  static_cast<uint32_t>(strip.size()), nullptr, {2, 2});
    const std::vector<uint8_t> out =
        readInterleavedScanlines(mem, kWidth, kLength);
    EXPECT_LE(maxAbsDiff(out, lab), kSubsampledTolerance);
}

TEST_F(Jpeg, ItulabSubsampledStreamDecodesWithDefaultTag)
{
    /* TIFF-FX makes 2,2 the default, so a 2x2-subsampled stream without
     * the tag is valid. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> lab = rgbRamp(kWidth, kLength);
    MemoryTiff src;
    writeItulab(src, kWidth, kLength, lab, 2, 2);
    const std::vector<uint8_t> strip = rawStrip0(src);

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, kLength, 3, PHOTOMETRIC_ITULAB,
                  static_cast<uint32_t>(strip.size()));
    const std::vector<uint8_t> out =
        readInterleavedScanlines(mem, kWidth, kLength);
    EXPECT_LE(maxAbsDiff(out, lab), kSubsampledTolerance);
}

TEST_F(Jpeg, ItulabSubsampledStreamDecodesWithMismatchedTag)
{
    /* The JPEG stream, not the tag, decides how libjpeg up-samples, and
     * the decoded layout is the same either way, so a tag that disagrees
     * with the stream is not an error. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    const std::vector<uint8_t> lab = rgbRamp(kWidth, kLength);
    MemoryTiff src;
    writeItulab(src, kWidth, kLength, lab, 2, 2);
    const std::vector<uint8_t> strip = rawStrip0(src);

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, kLength, 3, PHOTOMETRIC_ITULAB,
                  static_cast<uint32_t>(strip.size()), nullptr, {1, 1});
    const std::vector<uint8_t> out =
        readInterleavedScanlines(mem, kWidth, kLength);
    EXPECT_LE(maxAbsDiff(out, lab), kSubsampledTolerance);
}

TEST_F(Jpeg, ItulabSubsampledChromaIsStillRejected)
{
    /* Only L* may carry sampling factors above 1: a stream whose a*
     * component is subsampled relative to nothing is malformed. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 16;
    MemoryTiff src;
    writeItulab(src, kWidth, kLength, rgbRamp(kWidth, kLength), 2, 2);
    std::vector<uint8_t> strip = rawStrip0(src);
    /* Swap the HV bytes of components 1 and 2 in the SOF0 marker. */
    bool patched = false;
    for (size_t i = 0; i + 14 < strip.size(); i++)
    {
        if (strip[i] == 0xff && strip[i + 1] == 0xc0)
        {
            std::swap(strip[i + 11], strip[i + 14]);
            patched = true;
            break;
        }
    }
    ASSERT_TRUE(patched);

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, kLength, 3, PHOTOMETRIC_ITULAB,
                  static_cast<uint32_t>(strip.size()));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> row(static_cast<size_t>(TIFFScanlineSize(tif)));
    EXPECT_EQ(TIFFReadScanline(tif, row.data(), 0, 0), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "JPEGPreDecode",
                       {"Improper JPEG sampling factors"}));
    TIFFClose(tif);
}

TEST_F(Jpeg, ItulabSeparatePlanesAreNotSubsampled)
{
    /* TIFF-FX does not define subsampled ITULAB planes, and libtiff's
     * strip sizes for separate planes take no account of it, so each
     * plane is written at full resolution whatever the tag says. */
    constexpr uint32_t kDim = 16;
    std::vector<uint8_t> plane(static_cast<size_t>(kDim) * kDim);
    for (uint32_t i = 0; i < kDim * kDim; i++)
    {
        plane[i] = static_cast<uint8_t>(i);
    }
    MemoryTiff mem;
    {
        TIFF *tif = mem.open("w");
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kDim), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kDim), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_ITULAB),
                  1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLESMODE, 0), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kDim), 1);
        for (uint32_t s = 0; s < 3; s++)
        {
            ASSERT_EQ(
                TIFFWriteEncodedStrip(tif, s, plane.data(),
                                      static_cast<tmsize_t>(plane.size())),
                static_cast<tmsize_t>(plane.size()))
                << s;
        }
        TIFFClose(tif);
    }
    EXPECT_EQ(sofLumaSampling(rawStrip0(mem)), 0x11);

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    for (uint32_t s = 0; s < 3; s++)
    {
        std::vector<uint8_t> out(plane.size());
        EXPECT_EQ(TIFFReadEncodedStrip(tif, s, out.data(),
                                       static_cast<tmsize_t>(out.size())),
                  static_cast<tmsize_t>(out.size()))
            << s;
        EXPECT_LE(maxAbsDiff(out, plane), kGreyTolerance) << s;
    }
    EXPECT_TRUE(capture.errors().empty());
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
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim, 0xCC);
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
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Bogus JPEGTables field"));
    TIFFClose(tif);
}

TEST_F(Jpeg, JpegTablesCopyFailureLeavesNoTable)
{
    /* #971: TIFFSetField(JPEGTABLES) whose copy cannot be allocated
     * fails and leaves the field absent, rather than reporting a NULL
     * table with a nonzero length. */
    std::vector<uint8_t> tables(8192, 0);
    MemoryTiff mem;
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 4096);
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLES,
                           static_cast<uint32_t>(tables.size()), tables.data()),
              0);
    EXPECT_TRUE(capture.errorsContain("Cannot set JPEGTables"));
    uint32_t count = 0;
    void *ptr = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &ptr), 0);
    TIFFClose(tif);
}

TEST_F(Jpeg, JpegTablesNullSourceLeavesNoTable)
{
    /* A NULL table pointer with a nonzero count is rejected and removes
     * any previously set table. */
    const std::vector<uint8_t> tables(64, 0);
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLES,
                           static_cast<uint32_t>(tables.size()), tables.data()),
              1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLES, static_cast<uint32_t>(64),
                           static_cast<void *>(nullptr)),
              0);
    EXPECT_TRUE(capture.errorsContain("Cannot set JPEGTables"));
    uint32_t count = 0;
    void *ptr = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &ptr), 0);
    TIFFClose(tif);
}

TEST_F(Jpeg, JpegTablesReadCopyFailureLeavesNoTable)
{
    /* #971: under a cumulative memory limit, the directory reader's copy
     * of JPEGTables can fit while the codec's second copy does not.  The
     * codec must then report no table, never a NULL table with a nonzero
     * length (which libjpeg would read from address 0).  The limit at
     * which this happens depends on the allocation pattern, so scan a
     * range of limits and require that the failing case was reached. */
    constexpr uint32_t kDim = 16;
    MemoryTiff mem;
    writeGreyJpeg(mem, "wl", kDim, kDim, kDim, greyRamp(kDim, kDim));

    bool sawCopyFailure = false;
    bool sawTables = false;
    for (tmsize_t limit = 256; limit < 1024 * 1024 && !sawTables; limit += 16)
    {
        ErrorCapture capture;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), limit);
        TIFF *tif = mem.open("r", capture.options());
        if (tif == nullptr)
        {
            continue;
        }
        uint32_t count = 0;
        void *ptr = nullptr;
        if (TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &ptr))
        {
            EXPECT_NE(ptr, nullptr) << "limit " << limit;
            EXPECT_GT(count, 0u) << "limit " << limit;
            sawTables = ptr != nullptr;
        }
        else if (capture.errorsContain("Cannot set JPEGTables"))
        {
            sawCopyFailure = true;
            /* The strip has no tables of its own; decoding must fail
             * cleanly. */
            std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim, 0xCC);
            EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                           static_cast<tmsize_t>(out.size())),
                      static_cast<tmsize_t>(-1))
                << "limit " << limit;
        }
        TIFFClose(tif);
        if (::testing::Test::HasFailure())
        {
            break;
        }
    }
    EXPECT_TRUE(sawCopyFailure);
    EXPECT_TRUE(sawTables);
}

TEST_F(Jpeg, LastStripAsTallAsRowsPerStripIsTolerated)
{
    /* Some writers leave the last strip's JPEG stream at the full
     * RowsPerStrip height instead of cutting it to the image length.  The
     * decoder warns and decodes the rows the image needs. */
    constexpr uint32_t kWidth = 16;
    const std::vector<uint8_t> pixels = greyRamp(kWidth, 32);
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kWidth, 32, 32, pixels, -1,
                  0 /* standalone stream */);
    const std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, 24, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 8, 32);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * 24, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_FALSE(capture.warnings().empty());
    EXPECT_TRUE(isDiag(capture.warnings()[0], "JPEGPreDecode",
                       {"JPEG strip size exceeds expected dimensions"}));
    EXPECT_LE(maxAbsDiff(out, std::vector<uint8_t>(pixels.begin(),
                                                   pixels.begin() + 16 * 24)),
              8);
    TIFFClose(tif);
}

TEST_F(Jpeg, LastStripTallerThanRowsPerStripIsRejected)
{
    /* Regression test for #967: the tolerance above also accepted a last
     * strip whose JPEG stream was taller than RowsPerStrip, by any amount,
     * and libjpeg then sized its buffers from the stream's height (a 20-row
     * image declaring 39953 rows used gigabytes).  A stream taller than
     * RowsPerStrip is now refused like any other oversized strip. */
    constexpr uint32_t kWidth = 16;
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kWidth, 32, 32, greyRamp(kWidth, 32), -1,
                  0 /* standalone stream */);
    const std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, 16, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * 16, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain(
        "JPEG strip/tile size exceeds expected dimensions"));
    TIFFClose(tif);
}

/*
 * The bound above must not be RowsPerStrip itself when RowsPerStrip is its
 * default of 2**32-1 (one strip for the whole image), whether the entry is
 * absent or stores that value: a 16-row image could then carry a stream of
 * any height.  The image length bounds such a strip instead.
 */
static void expectTallerStreamRejected(bool writeRowsPerStrip,
                                       uint32_t rowsPerStrip)
{
    constexpr uint32_t kWidth = 16;
    MemoryTiff source;
    writeGreyJpeg(source, "wl", kWidth, 32, 32, greyRamp(kWidth, 32), -1,
                  0 /* standalone stream */);
    const std::vector<uint8_t> strip = rawStrip0(source);
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildJpegFile(mem, strip, kWidth, 16, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 8,
                  rowsPerStrip, writeRowsPerStrip);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint32_t rps = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rps), 1);
    EXPECT_EQ(rps, UINT32_MAX);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * 16, 0xCC);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain(
        "JPEG strip/tile size exceeds expected dimensions"));
    TIFFClose(tif);
}

TEST_F(Jpeg, TallerStreamWithoutRowsPerStripIsRejected)
{
    expectTallerStreamRejected(false, 0);
}

TEST_F(Jpeg, TallerStreamWithWholeImageRowsPerStripIsRejected)
{
    expectTallerStreamRejected(true, UINT32_MAX);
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
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim * 3, 0xCC);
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
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim, 0xCC);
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

namespace
{

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

} // namespace

/* ===================================================================== */
/* Ported plain-C JPEG-family programs (gtest consolidation batch 5).    */
/* ===================================================================== */

namespace
{

/* ported from test/raw_decode.c
 *
 * JPEGRawDecode() through TIFFReadEncodedTile() on tile 9 of
 * images/quad-tile.jpg.tiff: raw (still subsampled), with the library's
 * JPEGCOLORMODE_RGB conversion, and through TIFFReadRGBATile().  JPEG
 * decoding is inherently inexact, so the RGB checks use ranges; the raw
 * clusters are exact.  (The program's jpeglib.h include only fetched
 * JPEG_LIB_VERSION for a comment and is not needed.) */

::testing::AssertionResult clusterIs(int cluster, const unsigned char *buffer,
                                     const unsigned char *expected)
{
    const unsigned char *target = buffer + static_cast<ptrdiff_t>(cluster) * 6;
    if (memcmp(target, expected, 6) == 0)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "cluster " << cluster << ": expected " << (int)expected[0] << " "
           << (int)expected[1] << " " << (int)expected[2] << " "
           << (int)expected[3] << " " << (int)expected[4] << " "
           << (int)expected[5] << ", got " << (int)target[0] << " "
           << (int)target[1] << " " << (int)target[2] << " " << (int)target[3]
           << " " << (int)target[4] << " " << (int)target[5];
}

::testing::AssertionResult rgbPixelInRange(int pixel, int minRed, int maxRed,
                                           int minGreen, int maxGreen,
                                           int minBlue, int maxBlue,
                                           const unsigned char *buffer)
{
    const unsigned char *rgb = buffer + 3 * static_cast<ptrdiff_t>(pixel);
    if (rgb[0] >= minRed && rgb[0] <= maxRed && rgb[1] >= minGreen &&
        rgb[1] <= maxGreen && rgb[2] >= minBlue && rgb[2] <= maxBlue)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "pixel " << pixel << ": got R=" << (int)rgb[0] << " (expected "
           << minRed << ".." << maxRed << "), G=" << (int)rgb[1]
           << " (expected " << minGreen << ".." << maxGreen
           << "), B=" << (int)rgb[2] << " (expected " << minBlue << ".."
           << maxBlue << ")";
}

::testing::AssertionResult rgbaPixelInRange(int pixel, int minRed, int maxRed,
                                            int minGreen, int maxGreen,
                                            int minBlue, int maxBlue,
                                            const uint32_t *buffer)
{
    /* RGBA rasters are upside down: adjust to normal ordering. */
    const int adjusted = pixel % 128 + (127 - pixel / 128) * 128;
    const uint32_t rgba = buffer[adjusted];
    if (TIFFGetR(rgba) >= (uint32_t)minRed &&
        TIFFGetR(rgba) <= (uint32_t)maxRed &&
        TIFFGetG(rgba) >= (uint32_t)minGreen &&
        TIFFGetG(rgba) <= (uint32_t)maxGreen &&
        TIFFGetB(rgba) >= (uint32_t)minBlue &&
        TIFFGetB(rgba) <= (uint32_t)maxBlue && TIFFGetA(rgba) == 255)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "pixel " << pixel << ": got R=" << TIFFGetR(rgba) << " (expected "
           << minRed << ".." << maxRed << "), G=" << TIFFGetG(rgba)
           << " (expected " << minGreen << ".." << maxGreen
           << "), B=" << TIFFGetB(rgba) << " (expected " << minBlue << ".."
           << maxBlue << "), A=" << TIFFGetA(rgba) << " (expected 255)";
}

TiffPtr openQuadTileJpeg(ErrorCapture &cap)
{
    return adopt(TIFFOpenExt(tifftest::imagePath("quad-tile.jpg.tiff").c_str(),
                             "r", cap.options()));
}

} // namespace

TEST_F(Jpeg, RawDecodeQuadTileClusters)
{
    static unsigned char cluster0[] = {0, 0, 2, 0, 138, 139};
    static unsigned char cluster64[] = {0, 0, 9, 6, 134, 119};
    static unsigned char cluster128[] = {44, 40, 63, 59, 230, 95};
    ErrorCapture cap;
    TiffPtr tif = openQuadTileJpeg(cap);
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    uint16_t h = 0;
    uint16_t v = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_YCBCRSUBSAMPLING, &h, &v), 1);
    ASSERT_EQ(h, 2);
    ASSERT_EQ(v, 2);

    /* The size of a YCbCr-encoded (still subsampled) tile. */
    const tmsize_t sz = TIFFTileSize(t);
    ASSERT_EQ(sz, 24576);
    std::vector<unsigned char> buffer((size_t)sz);
    ASSERT_EQ(TIFFReadEncodedTile(t, 9, buffer.data(), sz), sz);
    EXPECT_TRUE(clusterIs(0, buffer.data(), cluster0));
    EXPECT_TRUE(clusterIs(64, buffer.data(), cluster64));
    EXPECT_TRUE(clusterIs(128, buffer.data(), cluster128));
}

TEST_F(Jpeg, RawDecodeQuadTileRgbConversion)
{
    ErrorCapture cap;
    TiffPtr tif = openQuadTileJpeg(cap);
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    /* The library's built-in conversion to RGB. */
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    const tmsize_t sz = TIFFTileSize(t);
    ASSERT_EQ(sz, 128 * 128 * 3);
    std::vector<unsigned char> buffer((size_t)sz);
    ASSERT_EQ(TIFFReadEncodedTile(t, 9, buffer.data(), sz), sz);
    EXPECT_TRUE(rgbPixelInRange(0, 15, 18, 0, 0, 18, 41, buffer.data()));
    EXPECT_TRUE(rgbPixelInRange(64, 0, 0, 0, 0, 0, 2, buffer.data()));
    EXPECT_TRUE(rgbPixelInRange(512, 5, 6, 34, 36, 182, 196, buffer.data()));
}

TEST_F(Jpeg, RawDecodeQuadTileRgbaInterface)
{
    ErrorCapture cap;
    TiffPtr tif = openQuadTileJpeg(cap);
    ASSERT_NE(tif, nullptr);

    std::vector<uint32_t> raster(128 * 128);
    ASSERT_EQ(TIFFReadRGBATile(tif.get(), 1 * 128, 2 * 128, raster.data()), 1);
    /* TIFFReadRGBATile() uses JPEGCOLORMODE_RGB, so this matches the RGB
     * results. */
    EXPECT_TRUE(rgbaPixelInRange(0, 15, 18, 0, 0, 18, 41, raster.data()));
    EXPECT_TRUE(rgbaPixelInRange(64, 0, 0, 0, 0, 0, 2, raster.data()));
    EXPECT_TRUE(rgbaPixelInRange(512, 5, 6, 34, 36, 182, 196, raster.data()));
}

/* ported from test/test_jpeg12.c
 *
 * 12-bit YCbCr JPEG: a strip whose height is not a multiple of the MCU
 * height is padded with initialized data, and raw (downsampled) reads
 * keep all 12 bits of each sample.  12-bit support is build-time only,
 * so the cases are gated on TIFFTEST_HAVE_JPEG12. */

#ifdef TIFFTEST_HAVE_JPEG12

namespace
{

constexpr uint32_t kJ12Width = 16;
/* Mid-scale: encodes as a DC coefficient of 0, so it reads back exactly,
 * and mid-grey YCbCr converts to R = G = B = kJ12Value. */
constexpr unsigned kJ12Value = 0x800U;

/* Store/fetch a 12-bit sample in a packed 12-bit buffer. */
void putSample12(unsigned char *buf, tmsize_t i, unsigned value)
{
    unsigned char *p = buf + (i / 2) * 3;
    if (i % 2 == 0)
    {
        p[0] = (unsigned char)(value >> 4);
        p[1] = (unsigned char)((p[1] & 0x0f) | ((value & 0x0f) << 4));
    }
    else
    {
        p[1] = (unsigned char)((p[1] & 0xf0) | (value >> 8));
        p[2] = (unsigned char)(value & 0xff);
    }
}

unsigned getSample12(const unsigned char *buf, tmsize_t i)
{
    const unsigned char *p = buf + (i / 2) * 3;
    if (i % 2 == 0)
    {
        return ((unsigned)p[0] << 4) | (p[1] >> 4);
    }
    return ((unsigned)(p[1] & 0x0f) << 8) | p[2];
}

/* Write a kJ12Width x length 12-bit YCbCr 4:2:0 JPEG image; the last
 * strip is filled with kJ12Value, earlier strips with varying values. */
void writeJpeg12File(MemoryTiff &mem, ErrorCapture &cap, uint32_t length,
                     uint32_t rowsperstrip)
{
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kJ12Width), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 12), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, rowsperstrip), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);

    std::vector<unsigned char> buf((size_t)TIFFStripSize(t), 0);
    const uint32_t nstrips = (length + rowsperstrip - 1) / rowsperstrip;
    for (uint32_t strip = 0; strip < nstrips; strip++)
    {
        uint32_t rows = length - strip * rowsperstrip;
        if (rows > rowsperstrip)
        {
            rows = rowsperstrip;
        }
        const tmsize_t size = TIFFVStripSize(t, rows);
        for (tmsize_t i = 0; i < size * 2 / 3; i++)
        {
            if (strip + 1 < nstrips)
            {
                putSample12(buf.data(), i, (unsigned)((i * 2654435761U) >> 20));
            }
            else
            {
                putSample12(buf.data(), i, kJ12Value);
            }
        }
        ASSERT_EQ(TIFFWriteEncodedStrip(t, strip, buf.data(), size), size)
            << "strip " << strip;
    }
}

/* Every sample of the given strip of `rows` rows must be kJ12Value. */
void checkJpeg12Strip(TIFF *tif, uint32_t strip, uint32_t rows)
{
    const tmsize_t size = TIFFVStripSize(tif, rows);
    std::vector<unsigned char> buf((size_t)size);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, strip, buf.data(), size), size);
    for (tmsize_t i = 0; i < size * 2 / 3; i++)
    {
        ASSERT_EQ(getSample12(buf.data(), i), kJ12Value)
            << "sample " << i << " of strip " << strip;
    }
}

} // namespace

TEST_F(Jpeg, Jpeg12McuPaddingReadsBackUnchanged)
{
    /* The second strip has 4 rows, less than one 16-row MCU; its partial
     * MCU row must read back unchanged as RGB. */
    constexpr uint32_t kRowsPerStrip = 16;
    constexpr uint32_t kLength = kRowsPerStrip + 4;
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeJpeg12File(mem, cap, kLength, kRowsPerStrip));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
              1);
    ASSERT_NO_FATAL_FAILURE(
        checkJpeg12Strip(tif.get(), 1, kLength - kRowsPerStrip));
}

TEST_F(Jpeg, Jpeg12RawReadKeepsAllBits)
{
    /* Raw (downsampled) data keeps all 12 bits of each sample. */
    constexpr uint32_t kLength = 16;
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeJpeg12File(mem, cap, kLength, kLength));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(checkJpeg12Strip(tif.get(), 0, kLength));
}

TEST_F(Jpeg, Jpeg12LineBufferAllocationFailureFailsRead)
{
    /* #982: 12-bit decoding reads each row into a temporary buffer of
     * 2 * width * samples bytes.  If that allocation fails, the read must
     * fail and clear the caller's buffer, rather than report the strip as
     * decoded and leave the buffer unwritten. */
    constexpr uint32_t kWidth = 4100; /* line buffer: 8200 bytes */
    constexpr uint32_t kLength = 2;
    MemoryTiff mem;
    tmsize_t stripSize = 0;
    {
        ErrorCapture cap;
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kLength), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 12), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kLength), 1);
        stripSize = TIFFStripSize(t);
        ASSERT_EQ(stripSize, static_cast<tmsize_t>(kWidth * kLength * 3 / 2));
        std::vector<unsigned char> buf(static_cast<size_t>(stripSize), 0);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, buf.data(), stripSize),
                  stripSize);
    }

    ErrorCapture cap;
    TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 8000);
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<unsigned char> buf(static_cast<size_t>(stripSize), 0xAB);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf.data(), stripSize),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(cap.errorsContain("Cannot allocate 12-bit line buffer"));
    EXPECT_EQ(std::count(buf.begin(), buf.end(), 0), stripSize);
}

#else /* !TIFFTEST_HAVE_JPEG12 */

TEST_F(Jpeg, Jpeg12McuPaddingReadsBackUnchanged)
{
    GTEST_SKIP() << "12-bit JPEG not built";
}

TEST_F(Jpeg, Jpeg12LineBufferAllocationFailureFailsRead)
{
    GTEST_SKIP() << "12-bit JPEG not built";
}

TEST_F(Jpeg, Jpeg12RawReadKeepsAllBits)
{
    GTEST_SKIP() << "12-bit JPEG not built";
}

#endif /* TIFFTEST_HAVE_JPEG12 */

/*
 * 16-bit lossless JPEG (ITU-T T.81 process 14, SOF3), as used by DNG
 * (#635).  libjpeg-turbo 3.0 and later provide it through the jpeg16_*
 * functions; without them, 16-bit JPEG is rejected.  Unlike the lossy
 * cases above, decoded samples must match exactly.
 */

#ifdef TIFFTEST_HAVE_JPEG16

namespace
{

/* Geometry of a 16-bit test image.  tileWidth == 0 selects strips. */
struct Layout16
{
    uint32_t width;
    uint32_t length;
    uint16_t samples;
    uint16_t photometric;
    uint16_t planar;
    uint32_t rowsPerStrip;
    uint32_t tileWidth;
    uint32_t tileLength;
};

/* Deterministic samples covering the whole 16-bit range, with adjacent
 * differences of every magnitude, so that every difference category of
 * the lossless coder is used.  Defined outside the image as well, for
 * the padding of edge tiles. */
uint16_t sample16(uint32_t x, uint32_t y, uint32_t s)
{
    if ((x + 2 * y + s) % 7 == 0)
    {
        return 0xFFFF;
    }
    if ((x + y + s) % 11 == 0)
    {
        return 0;
    }
    uint32_t h = (x * 73856093U) ^ (y * 19349663U) ^ ((s + 1) * 83492791U);
    h ^= h >> 13;
    h *= 0x5bd1e995U;
    h ^= h >> 15;
    /* Mix noisy and smooth regions */
    return (x / 8 + y / 8) % 2 == 0 ? static_cast<uint16_t>(h)
                                    : static_cast<uint16_t>(x * 997 + y * 61);
}

void setFields16(TIFF *tif, const Layout16 &l)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, l.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, l.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, l.samples), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, l.photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, l.planar), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    if (l.tileWidth != 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, l.tileWidth), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, l.tileLength), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, l.rowsPerStrip), 1);
    }
}

/* The samples of strile `index` as TIFFReadEncodedStrip/Tile returns
 * them: whole tiles, and a last strip cut to the image length. */
std::vector<uint16_t> strile16(const Layout16 &l, uint32_t index)
{
    const bool tiled = l.tileWidth != 0;
    const uint32_t blockWidth = tiled ? l.tileWidth : l.width;
    const uint32_t blockLength = tiled ? l.tileLength : l.rowsPerStrip;
    const uint32_t across = tiled ? (l.width + blockWidth - 1) / blockWidth : 1;
    const uint32_t down = (l.length + blockLength - 1) / blockLength;
    const uint32_t perPlane = across * down;
    const uint32_t plane =
        l.planar == PLANARCONFIG_SEPARATE ? index / perPlane : 0;
    const uint32_t block = index % perPlane;
    const uint32_t x0 = (block % across) * blockWidth;
    const uint32_t y0 = (block / across) * blockLength;
    const uint32_t rows =
        tiled ? blockLength : std::min(blockLength, l.length - y0);
    const uint32_t channels = l.planar == PLANARCONFIG_CONTIG ? l.samples : 1;
    std::vector<uint16_t> out;
    for (uint32_t y = 0; y < rows; y++)
    {
        for (uint32_t x = 0; x < blockWidth; x++)
        {
            for (uint32_t c = 0; c < channels; c++)
            {
                out.push_back(sample16(x0 + x, y0 + y, plane + c));
            }
        }
    }
    return out;
}

uint32_t strileCount16(TIFF *tif)
{
    return TIFFIsTiled(tif) ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
}

/* Write every strile of `l` with TIFFWriteEncodedStrip/Tile, each from a
 * buffer starting `offset` bytes into its storage, and check that the
 * caller's samples are left unchanged. */
void writeJpeg16(MemoryTiff &mem, const char *mode, const Layout16 &l,
                 size_t offset = 0)
{
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open(mode, capture.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
    const uint32_t count = strileCount16(tif.get());
    for (uint32_t i = 0; i < count; i++)
    {
        const std::vector<uint16_t> samples = strile16(l, i);
        const size_t bytes = samples.size() * sizeof(uint16_t);
        std::vector<uint8_t> storage(bytes + offset);
        std::memcpy(storage.data() + offset, samples.data(), bytes);
        const tmsize_t size = static_cast<tmsize_t>(bytes);
        const tmsize_t written =
            TIFFIsTiled(tif.get())
                ? TIFFWriteEncodedTile(tif.get(), i, storage.data() + offset,
                                       size)
                : TIFFWriteEncodedStrip(tif.get(), i, storage.data() + offset,
                                        size);
        ASSERT_EQ(written, size) << "strile " << i;
        EXPECT_EQ(std::memcmp(storage.data() + offset, samples.data(), bytes),
                  0)
            << "strile " << i << " input modified";
    }
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/* Read every strile back, into a buffer starting `offset` bytes into its
 * storage, and compare the samples exactly. */
void checkJpeg16(MemoryTiff &mem, const Layout16 &l, size_t offset = 0)
{
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t count = strileCount16(tif.get());
    for (uint32_t i = 0; i < count; i++)
    {
        const std::vector<uint16_t> expected = strile16(l, i);
        const size_t bytes = expected.size() * sizeof(uint16_t);
        std::vector<uint8_t> storage(bytes + offset, 0xA5);
        const tmsize_t size = static_cast<tmsize_t>(bytes);
        const tmsize_t read =
            TIFFIsTiled(tif.get())
                ? TIFFReadEncodedTile(tif.get(), i, storage.data() + offset,
                                      size)
                : TIFFReadEncodedStrip(tif.get(), i, storage.data() + offset,
                                       size);
        ASSERT_EQ(read, size) << "strile " << i;
        std::vector<uint16_t> actual(expected.size());
        std::memcpy(actual.data(), storage.data() + offset, bytes);
        ASSERT_EQ(actual, expected) << "strile " << i;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/* 8x4 greyscale lossless JPEG streams written by libjpeg-turbo 3.2's
 * cjpeg -lossless 1, with 14 and 12 bits of data precision. */
constexpr uint8_t kLossless14[] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01,
    0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xff, 0xc3, 0x00, 0x0b,
    0x0e, 0x00, 0x04, 0x00, 0x08, 0x01, 0x01, 0x11, 0x00, 0xff, 0xc4, 0x00,
    0x17, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0b, 0x0c, 0x0a, 0x0e, 0xff, 0xda,
    0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0xe7, 0xff, 0x00, 0xf7,
    0xd1, 0xbe, 0x8d, 0xf4, 0x6f, 0xa3, 0x7d, 0x1b, 0xe8, 0xdf, 0x45, 0x77,
    0x2b, 0xda, 0xbd, 0xab, 0xda, 0xbd, 0xab, 0xda, 0xbd, 0xab, 0xdb, 0x5d,
    0xcb, 0xf9, 0x3f, 0x93, 0xf9, 0x3f, 0x93, 0xf9, 0x70, 0xfe, 0x2f, 0xe5,
    0x5d, 0xcd, 0x3e, 0xf4, 0xfb, 0xf1, 0x3e, 0xd4, 0xfb, 0xd3, 0xef, 0x4f,
    0xbd, 0x3e, 0xff, 0x00, 0xff, 0xd9};
constexpr uint16_t kLossless14Samples[] = {
    0,    1000, 2000,  3000,  4000,  5000, 6000, 7000,  3001,  4518,  6035,
    7552, 9069, 10586, 12103, 13620, 6002, 8036, 10070, 12104, 14138, 16172,
    1822, 3856, 9003,  11554, 14105, 272,  2823, 5374,  7925,  10476};
constexpr uint8_t kLossless12[] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01,
    0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xff, 0xc3, 0x00, 0x0b,
    0x0c, 0x00, 0x04, 0x00, 0x08, 0x01, 0x01, 0x11, 0x00, 0xff, 0xc4, 0x00,
    0x16, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0b, 0x0c, 0x0a, 0xff, 0xda, 0x00,
    0x08, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x9f, 0xff, 0x00, 0x7d, 0x1b,
    0xe8, 0xdf, 0x46, 0xfa, 0x23, 0xe7, 0xdf, 0x46, 0xfa, 0x2b, 0xb9, 0x97,
    0xb1, 0x7b, 0x57, 0xb6, 0x5e, 0xc5, 0xed, 0x5e, 0xd9, 0x7b, 0x0e, 0xe1,
    0xfc, 0xa7, 0xf1, 0x7f, 0x29, 0xfc, 0x5f, 0xca, 0x7f, 0x17, 0xf2, 0x3b,
    0x8a, 0x7d, 0xc7, 0xd8, 0x7d, 0xa9, 0xf7, 0x1f, 0x6a, 0x7d, 0xc7, 0xdb,
    0xff, 0xd9};

/* A test vector as a vector. */
template <typename T, size_t N> std::vector<T> vec(const T (&array)[N])
{
    return std::vector<T>(array, array + N);
}

/* Whether a JPEG stream contains the marker FF `code`. */
bool hasMarker(const std::vector<uint8_t> &jpeg, uint8_t code)
{
    for (size_t i = 0; i + 1 < jpeg.size(); i++)
    {
        if (jpeg[i] == 0xff && jpeg[i + 1] == code)
        {
            return true;
        }
    }
    return false;
}

/* What a JPEG stream's header markers say, up to the first SOS. */
struct JpegHeader16
{
    bool jfif = false;                  /* APP0 */
    bool adobe = false;                 /* APP14 */
    std::vector<uint8_t> componentIds;  /* SOF */
    std::vector<uint8_t> huffmanTables; /* DHT class and id bytes */
    std::vector<uint8_t> scanDcTables;  /* SOS DC table selectors */
};

JpegHeader16 parseJpegHeader16(const std::vector<uint8_t> &jpeg)
{
    JpegHeader16 h;
    size_t i = 2; /* after SOI */
    while (i + 4 <= jpeg.size() && jpeg[i] == 0xff)
    {
        const uint8_t marker = jpeg[i + 1];
        const size_t length = (static_cast<size_t>(jpeg[i + 2]) << 8) |
                              static_cast<size_t>(jpeg[i + 3]);
        const size_t body = i + 4;
        if (length < 2 || i + 2 + length > jpeg.size())
        {
            break;
        }
        if (marker == 0xe0)
        {
            h.jfif = true;
        }
        else if (marker == 0xee)
        {
            h.adobe = true;
        }
        else if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
                 marker != 0xc8 && marker != 0xcc && length >= 8)
        {
            const size_t count = jpeg[body + 5];
            for (size_t c = 0; c < count && body + 6 + 3 * c < jpeg.size(); c++)
            {
                h.componentIds.push_back(jpeg[body + 6 + 3 * c]);
            }
        }
        else if (marker == 0xc4)
        {
            /* One or more tables: class/id, 16 counts, then the values */
            size_t t = body;
            while (t + 17 <= i + 2 + length)
            {
                h.huffmanTables.push_back(jpeg[t]);
                size_t values = 0;
                for (size_t k = 1; k <= 16; k++)
                {
                    values += jpeg[t + k];
                }
                t += 17 + values;
            }
        }
        else if (marker == 0xda)
        {
            const size_t count = jpeg[body];
            for (size_t c = 0; c < count && body + 2 + 2 * c < jpeg.size(); c++)
            {
                h.scanDcTables.push_back(
                    static_cast<uint8_t>(jpeg[body + 2 + 2 * c] >> 4));
            }
            break;
        }
        i += 2 + length;
    }
    return h;
}

/* The raw (compressed) bytes of strip `strip`. */
std::vector<uint8_t> rawStrip16(MemoryTiff &mem, uint32_t strip)
{
    TiffPtr tif = adopt(mem.open("r"));
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    const tmsize_t rawSize = TIFFRawStripSize(tif.get(), strip);
    EXPECT_GT(rawSize, 0);
    if (rawSize <= 0)
    {
        return {};
    }
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    EXPECT_EQ(TIFFReadRawStrip(tif.get(), strip, raw.data(), rawSize), rawSize);
    return raw;
}

/* Write one strile of `l` (which must have a single strile). */
void writeOneStrip16(TIFF *tif, const Layout16 &l)
{
    std::vector<uint16_t> samples = strile16(l, 0);
    const tmsize_t size = static_cast<tmsize_t>(samples.size()) *
                          static_cast<tmsize_t>(sizeof(uint16_t));
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, samples.data(), size), size);
}

} // namespace

TEST_F(Jpeg, Jpeg16GreyStripsRoundTripExactly)
{
    /* 5-row strips: a lossless MCU is one sample, so RowsPerStrip need
     * not be a multiple of 8 as it must be for lossy JPEG. */
    const Layout16 l = {37, 21, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
                        5,  0,  0};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
}

TEST_F(Jpeg, Jpeg16RgbTilesRoundTripExactly)
{
    /* Edge tiles are partly outside the image. */
    const Layout16 l = {40, 35, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
                        0,  16, 16};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
}

TEST_F(Jpeg, Jpeg16SeparatePlanesRoundTripExactly)
{
    const Layout16 l = {24, 20, 3, PHOTOMETRIC_RGB, PLANARCONFIG_SEPARATE,
                        8,  0,  0};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
}

TEST_F(Jpeg, Jpeg16UnsubsampledYcbcrRoundTripsExactly)
{
    /* YCbCr without subsampling is coded as stored, with no conversion */
    const Layout16 l = {16, 16, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_CONTIG,
                        16, 0,  0};
    MemoryTiff mem;
    {
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
        ASSERT_NO_FATAL_FAILURE(writeOneStrip16(tif.get(), l));
        EXPECT_TRUE(capture.errors().empty());
    }
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
}

TEST_F(Jpeg, Jpeg16SeparateYcbcrRoundTripsExactly)
{
    /* Each plane is a separate one-component stream.  The lossy codec
     * codes the chroma planes with the second Huffman table, which
     * libjpeg-turbo does not select in a lossless SOS marker (see
     * libjpeg-turbo #952): every plane must use table 0. */
    const Layout16 l = {21, 10, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_SEPARATE,
                        10, 0,  0};
    MemoryTiff mem;
    {
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
        for (uint32_t i = 0; i < 3; i++)
        {
            std::vector<uint16_t> samples = strile16(l, i);
            const tmsize_t size = static_cast<tmsize_t>(samples.size()) *
                                  static_cast<tmsize_t>(sizeof(uint16_t));
            ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), i, samples.data(), size),
                      size)
                << "plane " << i;
        }
        EXPECT_TRUE(capture.errors().empty());
    }
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
    for (uint32_t i = 0; i < 3; i++)
    {
        const JpegHeader16 h = parseJpegHeader16(rawStrip16(mem, i));
        EXPECT_EQ(h.huffmanTables, std::vector<uint8_t>{0x00}) << "plane " << i;
        EXPECT_EQ(h.scanDcTables, std::vector<uint8_t>{0}) << "plane " << i;
    }
}

TEST_F(Jpeg, Jpeg16ColourSpaceMarkers)
{
    /* In lossless mode libjpeg-turbo writes the marker of the JPEG colour
     * space: an Adobe marker and 'R', 'G', 'B' component ids for RGB, so
     * that other decoders recognise it.  YCbCr and greyscale are coded
     * with no colour space (to avoid libjpeg-turbo #952), so with neither
     * a JFIF nor an Adobe marker. */
    {
        const Layout16 l = {8, 4, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
                            4, 0, 0};
        MemoryTiff mem;
        ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
        const JpegHeader16 h = parseJpegHeader16(rawStrip16(mem, 0));
        EXPECT_TRUE(h.adobe);
        EXPECT_FALSE(h.jfif);
        EXPECT_EQ(h.componentIds, (std::vector<uint8_t>{'R', 'G', 'B'}));
        EXPECT_EQ(h.huffmanTables, std::vector<uint8_t>{0x00});
    }
    {
        const Layout16 l = {8, 4, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_CONTIG,
                            4, 0, 0};
        MemoryTiff mem;
        {
            ErrorCapture capture;
            TiffPtr tif = adopt(mem.open("w", capture.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
            ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 1, 1),
                      1);
            ASSERT_NO_FATAL_FAILURE(writeOneStrip16(tif.get(), l));
            EXPECT_TRUE(capture.errors().empty());
        }
        const JpegHeader16 h = parseJpegHeader16(rawStrip16(mem, 0));
        EXPECT_FALSE(h.adobe);
        EXPECT_FALSE(h.jfif);
        EXPECT_EQ(h.huffmanTables, std::vector<uint8_t>{0x00});
        EXPECT_EQ(h.scanDcTables, (std::vector<uint8_t>{0, 0, 0}));
    }
    {
        const Layout16 l = {
            8, 4, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG, 4, 0, 0};
        MemoryTiff mem;
        ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
        const JpegHeader16 h = parseJpegHeader16(rawStrip16(mem, 0));
        EXPECT_FALSE(h.adobe);
        EXPECT_FALSE(h.jfif);
    }
}

TEST_F(Jpeg, Jpeg16BigEndianFileRoundTripsExactly)
{
    /* Samples go to libjpeg in native byte order whatever the file's byte
     * order, and the caller's buffer is not byte-swapped. */
    const Layout16 l = {19, 12, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
                        4,  0,  0};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "wb", l));
    ASSERT_EQ(mem.data().at(0), 'M');
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l));
}

TEST_F(Jpeg, Jpeg16MisalignedBuffersRoundTripExactly)
{
    /* Caller buffers need not be aligned for 16-bit samples */
    const Layout16 l = {13, 9, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
                        9,  0, 0};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l, 1));
    ASSERT_NO_FATAL_FAILURE(checkJpeg16(mem, l, 1));
}

TEST_F(Jpeg, Jpeg16ScanlineRoundTripExactly)
{
    constexpr uint32_t kWidth = 11;
    constexpr uint32_t kLength = 7;
    MemoryTiff mem;
    {
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        const Layout16 l = {
            kWidth, kLength, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
            3,      0,       0};
        ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
        for (uint32_t y = 0; y < kLength; y++)
        {
            std::vector<uint16_t> row(kWidth);
            for (uint32_t x = 0; x < kWidth; x++)
            {
                row[x] = sample16(x, y, 0);
            }
            ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), y, 0), 1) << y;
        }
        EXPECT_TRUE(capture.errors().empty());
    }
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint16_t> row(kWidth);
        ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), y, 0), 1) << y;
        for (uint32_t x = 0; x < kWidth; x++)
        {
            ASSERT_EQ(row[x], sample16(x, y, 0)) << x << "," << y;
        }
    }
    EXPECT_TRUE(capture.errors().empty());
}

TEST_F(Jpeg, Jpeg16StripsAreLosslessWithoutJpegTables)
{
    /* Each strip is a complete lossless (SOF3) stream with its own Huffman
     * tables and no quantisation tables, so no JPEGTables are written. */
    const Layout16 l = {16, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
                        8,  0, 0};
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJpeg16(mem, "w", l));
    {
        TiffPtr tif = adopt(mem.open("r"));
        ASSERT_NE(tif, nullptr);
        uint32_t count = 0;
        void *tables = nullptr;
        EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_JPEGTABLES, &count, &tables),
                  0);
    }
    const std::vector<uint8_t> raw = rawStrip0(mem);
    ASSERT_GE(raw.size(), 2u);
    EXPECT_EQ(raw[0], 0xff);
    EXPECT_EQ(raw[1], 0xd8);
    EXPECT_TRUE(hasMarker(raw, 0xc3)) << "no SOF3";
    EXPECT_TRUE(hasMarker(raw, 0xc4)) << "no DHT";
    EXPECT_FALSE(hasMarker(raw, 0xdb)) << "unexpected DQT";
    EXPECT_FALSE(hasMarker(raw, 0xe0)) << "unexpected JFIF APP0";
}

TEST_F(Jpeg, Jpeg16FourteenBitStream)
{
    /* DNG writers may code fewer significant bits than BitsPerSample.
     * libjpeg-turbo 3.1 decodes 13- to 15-bit data with the 16-bit
     * interface; 3.0 rejects it when reading the JPEG header. */
    const std::vector<uint8_t> strip = vec(kLossless14);
    MemoryTiff mem;
    buildJpegFile(mem, strip, 8, 4, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 16);
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    const std::vector<uint16_t> expected = vec(kLossless14Samples);
    std::vector<uint16_t> out(expected.size());
    const tmsize_t size = static_cast<tmsize_t>(out.size()) *
                          static_cast<tmsize_t>(sizeof(uint16_t));
#ifdef TIFFTEST_HAVE_JPEG16_ANY_PRECISION
    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), size), size);
    EXPECT_EQ(out, expected);
    EXPECT_TRUE(capture.errors().empty());
#else
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), size),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("precision"));
#endif
}

TEST_F(Jpeg, Jpeg16TwelveBitStreamIsRejected)
{
    /* 9- to 12-bit data would need the 12-bit interface */
    const std::vector<uint8_t> strip = vec(kLossless12);
    MemoryTiff mem;
    buildJpegFile(mem, strip, 8, 4, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 16);
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint16_t> out(32, 0xA5A5);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), 64),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Improper JPEG data precision"));
}

TEST_F(Jpeg, Jpeg16LossyStreamIsRejected)
{
    /* An 8-bit baseline stream in a 16-bit image */
    constexpr uint32_t kDim = 16;
    MemoryTiff lossy;
    writeGreyJpeg(lossy, "w", kDim, kDim, kDim, greyRamp(kDim, kDim), -1, 0);
    const std::vector<uint8_t> strip = rawStrip0(lossy);
    MemoryTiff mem;
    buildJpegFile(mem, strip, kDim, kDim, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 16);
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint16_t> out(static_cast<size_t>(kDim) * kDim);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(),
                                   static_cast<tmsize_t>(out.size()) * 2),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Improper JPEG data precision"));
}

TEST_F(Jpeg, Jpeg16ColourConversionIsRejected)
{
    /* Lossless JPEG has no colour conversion: RGB data cannot be written
     * as YCbCr, nor YCbCr data read as RGB. */
    const Layout16 l = {16, 8, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_CONTIG,
                        8,  0, 0};
    {
        MemoryTiff mem;
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
            1);
        std::vector<uint16_t> samples = strile16(l, 0);
        const tmsize_t size = static_cast<tmsize_t>(samples.size()) *
                              static_cast<tmsize_t>(sizeof(uint16_t));
        EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, samples.data(), size),
                  static_cast<tmsize_t>(-1));
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "JPEGPreEncode",
                           {"conversion", "16-bit"}));
    }
    MemoryTiff mem;
    {
        TiffPtr tif = adopt(mem.open("w"));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 1, 1), 1);
        ASSERT_NO_FATAL_FAILURE(writeOneStrip16(tif.get(), l));
    }
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
              1);
    const tmsize_t size = TIFFStripSize(tif.get());
    ASSERT_GT(size, 0);
    std::vector<uint8_t> out(static_cast<size_t>(size));
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), size),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "JPEGPreDecode", {"conversion", "16-bit"}));
}

TEST_F(Jpeg, Jpeg16SubsampledYcbcrIsRejected)
{
    const Layout16 l = {16, 16, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_CONTIG,
                        16, 0,  0};
    MemoryTiff mem;
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("w", capture.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    const tmsize_t size = TIFFStripSize(tif.get());
    ASSERT_GT(size, 0);
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf.data(), size),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "JPEGPreEncode", {"Subsampled", "16-bit"}));
}

TEST_F(Jpeg, Jpeg16And8BitDirectoriesShareOneHandle)
{
    /* Moving between directories selects the matching sample precision */
    constexpr uint32_t kDim = 16;
    const Layout16 l = {
        kDim, kDim, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG, kDim, 0, 0};
    std::vector<uint8_t> grey = greyRamp(kDim, kDim);
    MemoryTiff mem;
    {
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        for (int dir = 0; dir < 3; dir++)
        {
            if (dir == 1)
            {
                ASSERT_NO_FATAL_FAILURE(
                    setGreyFields(tif.get(), kDim, kDim, kDim));
                ASSERT_EQ(
                    TIFFWriteEncodedStrip(tif.get(), 0, grey.data(),
                                          static_cast<tmsize_t>(grey.size())),
                    static_cast<tmsize_t>(grey.size()));
            }
            else
            {
                ASSERT_NO_FATAL_FAILURE(setFields16(tif.get(), l));
                ASSERT_NO_FATAL_FAILURE(writeOneStrip16(tif.get(), l));
            }
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        }
        EXPECT_TRUE(capture.errors().empty());
    }
    const std::vector<uint8_t> expectedGrey = greyRamp(kDim, kDim);
    const std::vector<uint16_t> expected16 = strile16(l, 0);
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (tdir_t dir : {0, 1, 2, 1, 0})
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), dir), 1);
        if (dir == 1)
        {
            std::vector<uint8_t> out(expectedGrey.size());
            ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(),
                                           static_cast<tmsize_t>(out.size())),
                      static_cast<tmsize_t>(out.size()));
            EXPECT_LE(maxAbsDiff(out, expectedGrey), kGreyTolerance) << dir;
        }
        else
        {
            std::vector<uint16_t> out(expected16.size());
            const tmsize_t size = static_cast<tmsize_t>(out.size()) *
                                  static_cast<tmsize_t>(sizeof(uint16_t));
            ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), size),
                      size);
            EXPECT_EQ(out, expected16) << dir;
        }
    }
    EXPECT_TRUE(capture.errors().empty());
}

#else /* !TIFFTEST_HAVE_JPEG16 */

TEST_F(Jpeg, SixteenBitSamplesAreRejected)
{
    /* Without libjpeg-turbo 3.0, the codec supports the JPEG library's
     * sample width (8, and 12 in dual-mode builds), never 16. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, 16, 16, 16);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16), 1);
    std::vector<uint16_t> pixels(16 * 16, 0x1234);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size()) * 2),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "JPEGSetupEncode",
               {"BitsPerSample 16", "not allowed", "libjpeg-turbo 3.0"}));
    TIFFClose(tif);
}

TEST_F(Jpeg, SixteenBitStreamsAreNotDecoded)
{
    /* Diagnosed by libtiff before libjpeg parses the stream, which a
     * libjpeg without lossless support would reject as an unsupported
     * process */
    const std::vector<uint8_t> strip = {0xff, 0xd8, 0xff, 0xd9};
    MemoryTiff mem;
    buildJpegFile(mem, strip, 8, 4, 1, PHOTOMETRIC_MINISBLACK,
                  static_cast<uint32_t>(strip.size()), nullptr, {}, 16);
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint16_t> out(32);
    EXPECT_EQ(TIFFReadEncodedStrip(tif.get(), 0, out.data(), 64),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "JPEGPreDecode",
                       {"16-bit JPEG is not supported", "libjpeg-turbo 3.0"}));
}

#endif /* TIFFTEST_HAVE_JPEG16 */

/*
 * FillOrder=2 (LSB2MSB) JPEG data.
 *
 * RFC 2301 (TIFF-FX) allows FillOrder 1 or 2 for JPEG data and requires
 * readers to accept both bit orders; the TIFF-FX conformance image
 * m11x_02x.tif stores its JPEG layers bit-reversed.  libtiff itself (and
 * tiffcp -f lsb2msb) writes FillOrder=2 with JPEG data in normal order,
 * so the bit order has to be taken from the data: a JPEG stream starts
 * with SOI (FF D8), which reads FF 1B when bit-reversed.
 */
namespace
{

/* Bit-reverse, in the memory image of the file, the strile data of
 * directory `dir` and, if `tables` is true, its JPEGTables value. */
void reverseJpegData(MemoryTiff &mem, tdir_t dir, bool tables)
{
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    std::vector<uint8_t> jpegTables;
    {
        TIFF *tif = mem.open("r");
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetDirectory(tif, dir), 1);
        for (uint32_t s = 0; s < TIFFNumberOfStrips(tif); s++)
        {
            ranges.emplace_back(TIFFGetStrileOffset(tif, s),
                                TIFFGetStrileByteCount(tif, s));
        }
        uint32_t count = 0;
        void *data = nullptr;
        if (tables && TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &data))
        {
            const uint8_t *p = static_cast<const uint8_t *>(data);
            jpegTables.assign(p, p + count);
        }
        TIFFClose(tif);
    }
    std::vector<uint8_t> &bytes = mem.data();
    if (tables)
    {
        ASSERT_GT(jpegTables.size(), 2u);
        auto it = std::search(bytes.begin(), bytes.end(), jpegTables.begin(),
                              jpegTables.end());
        ASSERT_NE(it, bytes.end());
        TIFFReverseBits(&*it, static_cast<tmsize_t>(jpegTables.size()));
    }
    for (const auto &r : ranges)
    {
        ASSERT_LE(r.first + r.second, bytes.size());
        ASSERT_EQ(bytes[r.first], 0xff);
        ASSERT_EQ(bytes[r.first + 1], 0xd8);
        TIFFReverseBits(&bytes[r.first], static_cast<tmsize_t>(r.second));
    }
}

/* Decode every strip of directory `dir` with TIFFReadEncodedStrip,
 * expecting no diagnostics. */
std::vector<uint8_t> decodeStrips(MemoryTiff &mem, const char *mode,
                                  tdir_t dir = 0, bool rgb = false)
{
    ErrorCapture capture;
    TIFF *tif = mem.open(mode, capture.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    EXPECT_EQ(TIFFSetDirectory(tif, dir), 1);
    if (rgb)
    {
        EXPECT_EQ(TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
                  1);
    }
    const tmsize_t stripSize = TIFFStripSize(tif);
    std::vector<uint8_t> out;
    std::vector<uint8_t> buf(static_cast<size_t>(stripSize));
    for (uint32_t s = 0; s < TIFFNumberOfStrips(tif); s++)
    {
        const tmsize_t n = TIFFReadEncodedStrip(tif, s, buf.data(), stripSize);
        EXPECT_GT(n, 0) << "strip " << s;
        if (n <= 0)
        {
            break;
        }
        out.insert(out.end(), buf.begin(), buf.begin() + n);
    }
    for (const auto &e : capture.errors())
    {
        ADD_FAILURE() << "unexpected error: " << e;
    }
    for (const auto &w : capture.warnings())
    {
        ADD_FAILURE() << "unexpected warning: " << w;
    }
    TIFFClose(tif);
    return out;
}

/* Write a two-strip greyscale JPEG file tagged FillOrder=2. */
void writeLsbGreyJpeg(MemoryTiff &mem, int tablesMode)
{
    constexpr uint32_t kDim = 32;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setGreyFields(tif, kDim, kDim, 16);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_FILLORDER, FILLORDER_LSB2MSB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLESMODE, tablesMode), 1);
    for (uint32_t y = 0; y < kDim; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(tif,
                                    const_cast<uint8_t *>(
                                        &pixels[static_cast<size_t>(y) * kDim]),
                                    y, 0),
                  1)
            << y;
    }
    TIFFClose(tif);
}

} // namespace

TEST_F(Jpeg, FillOrderLsbIsNotAppliedWhenWriting)
{
    /* The JPEG encoder never bit-reverses its output, so FillOrder=2
     * files written by libtiff hold JPEG data in normal order, and they
     * keep reading back. */
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeLsbGreyJpeg(mem, 0));
    const std::vector<uint8_t> raw = rawStrip0(mem);
    ASSERT_GE(raw.size(), 2u);
    EXPECT_EQ(raw[0], 0xff);
    EXPECT_EQ(raw[1], 0xd8);
    EXPECT_LE(maxAbsDiff(decodeStrips(mem, "r"), greyRamp(32, 32)),
              kGreyTolerance);
}

namespace
{

class JpegFillOrder : public Jpeg,
                      public ::testing::WithParamInterface<const char *>
{
};

} // namespace

TEST_P(JpegFillOrder, BitReversedStripsAndTablesDecode)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeLsbGreyJpeg(mem, JPEGTABLESMODE_QUANT | JPEGTABLESMODE_HUFF));
    const std::vector<uint8_t> expected = decodeStrips(mem, GetParam());
    ASSERT_FALSE(expected.empty());
    ASSERT_NO_FATAL_FAILURE(reverseJpegData(mem, 0, true));
    EXPECT_EQ(decodeStrips(mem, GetParam()), expected);
}

TEST_P(JpegFillOrder, BitReversedStripsWithoutTablesDecode)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeLsbGreyJpeg(mem, 0));
    const std::vector<uint8_t> expected = decodeStrips(mem, GetParam());
    ASSERT_FALSE(expected.empty());
    ASSERT_NO_FATAL_FAILURE(reverseJpegData(mem, 0, false));
    EXPECT_EQ(decodeStrips(mem, GetParam()), expected);
}

/* "r" reads strips through the memory mapping, "rm" with reads. */
INSTANTIATE_TEST_SUITE_P(MappedAndUnmapped, JpegFillOrder,
                         ::testing::Values("r", "rm"));

TEST_F(Jpeg, FillOrderLsbBitOrderIsDecidedPerDirectory)
{
    /* Directory 0 is bit-reversed and directory 1 is not; both are
     * tagged FillOrder=2. */
    constexpr uint32_t kDim = 16;
    const std::vector<uint8_t> pixels = greyRamp(kDim, kDim);
    MemoryTiff mem;
    {
        TIFF *tif = mem.open("w");
        ASSERT_NE(tif, nullptr);
        for (int dir = 0; dir < 2; dir++)
        {
            setGreyFields(tif, kDim, kDim, kDim);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_FILLORDER, FILLORDER_LSB2MSB),
                      1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGTABLESMODE, 0), 1);
            ASSERT_EQ(TIFFWriteEncodedStrip(
                          tif, 0, const_cast<uint8_t *>(pixels.data()),
                          static_cast<tmsize_t>(pixels.size())),
                      static_cast<tmsize_t>(pixels.size()));
            ASSERT_EQ(TIFFWriteDirectory(tif), 1);
        }
        TIFFClose(tif);
    }
    const std::vector<uint8_t> expected = decodeStrips(mem, "r", 0);
    ASSERT_FALSE(expected.empty());
    ASSERT_EQ(decodeStrips(mem, "r", 1), expected);
    ASSERT_NO_FATAL_FAILURE(reverseJpegData(mem, 0, false));

    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> buf(expected.size());
    const tmsize_t size = static_cast<tmsize_t>(buf.size());
    for (const tdir_t dir : {0, 1, 0})
    {
        ASSERT_EQ(TIFFSetDirectory(tif, dir), 1);
        std::fill(buf.begin(), buf.end(), 0);
        EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, buf.data(), size), size)
            << "directory " << dir;
        EXPECT_EQ(buf, expected) << "directory " << dir;
    }
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Jpeg, FillOrderLsbBitReversedSubsampledYcbcrDecodes)
{
    /* Without a YCbCrSubsampling tag, the subsampling probe reads the
     * first strip itself and must see the marker segments in normal bit
     * order too, or it warns that the data is corrupt. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 32;
    const std::vector<uint8_t> rgb = rgbRamp(kWidth, kLength);
    MemoryTiff mem;
    {
        TIFF *tif = mem.open("w");
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 16), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_FILLORDER, FILLORDER_LSB2MSB), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
                  1);
        for (uint32_t y = 0; y < kLength; y++)
        {
            ASSERT_EQ(TIFFWriteScanline(
                          tif,
                          const_cast<uint8_t *>(
                              &rgb[static_cast<size_t>(y) * kWidth * 3]),
                          y, 0),
                      1)
                << y;
        }
        TIFFClose(tif);
    }
    {
        TIFF *tif = mem.open("r+");
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFUnsetField(tif, TIFFTAG_YCBCRSUBSAMPLING), 1);
        ASSERT_EQ(TIFFRewriteDirectory(tif), 1);
        TIFFClose(tif);
    }
    const std::vector<uint8_t> expected = decodeStrips(mem, "r", 0, true);
    ASSERT_FALSE(expected.empty());
    ASSERT_NO_FATAL_FAILURE(reverseJpegData(mem, 0, true));
    EXPECT_EQ(decodeStrips(mem, "r", 0, true), expected);
}

#ifdef TIFFTEST_HAVE_JPEG12
TEST_F(Jpeg, FillOrderLsbBitReversed12BitDecodes)
{
    /* Twelve-bit directories switch to the 12-bit codec after the first
     * strip has been read; every strip must still be bit-reversed. */
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeJpeg12File(mem, cap, 32, 16));
    {
        TIFF *tif = mem.open("r+");
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_FILLORDER, FILLORDER_LSB2MSB), 1);
        ASSERT_EQ(TIFFRewriteDirectory(tif), 1);
        TIFFClose(tif);
    }
    const std::vector<uint8_t> expected = decodeStrips(mem, "r");
    ASSERT_FALSE(expected.empty());
    ASSERT_NO_FATAL_FAILURE(reverseJpegData(mem, 0, true));
    EXPECT_EQ(decodeStrips(mem, "r"), expected);
}
#endif /* TIFFTEST_HAVE_JPEG12 */

/* ported from test/test_jpeg_upsampled_dir_switch.c
 *
 * Selecting JPEGCOLORMODE_RGB on a YCbCr JPEG directory must not change
 * the strip size computed for another YCbCr directory of the file. */
TEST_F(Jpeg, UpsampledModeDoesNotLeakAcrossDirectories)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    constexpr int kW = 16;
    constexpr int kH = 16;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        for (const uint16_t compression :
             {(uint16_t)COMPRESSION_LZW, (uint16_t)COMPRESSION_JPEG})
        {
            /* 2x2 subsampled YCbCr: 4 Y + Cb + Cr per 2x2 block. */
            unsigned char buf[(kW / 2) * (kH / 2) * 6];
            memset(buf, 0x80, sizeof(buf));
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kH), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR),
                      1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kH), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, compression), 1);
            if (compression == COMPRESSION_JPEG)
            {
                unsigned char rgb[kW * 3];
                ASSERT_EQ(
                    TIFFSetField(t, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
                    1);
                memset(rgb, 0x80, sizeof(rgb));
                for (int row = 0; row < kH; row++)
                {
                    ASSERT_EQ(TIFFWriteScanline(t, rgb, (uint32_t)row, 0), 1);
                }
            }
            else
            {
                ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, buf, sizeof(buf)),
                          (tmsize_t)sizeof(buf));
            }
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    const tmsize_t sizeBefore = TIFFStripSize(t);
    ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB), 1);
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    EXPECT_EQ(TIFFStripSize(t), sizeBefore)
        << "TIFFStripSize() of directory 0 changed after visiting "
           "directory 1";
}

/* ported from test/test_jpeg_separate_short_scanline.c
 *
 * TIFFReadScanline() must fill the whole scanline when it reports
 * success.  The test image is a 10x10 YCbCr JPEG-in-TIFF with 2x2
 * subsampling and separate planes: the chroma planes are stored
 * downsampled (5 samples per row) while TIFFScanlineSize() is 10 bytes,
 * and the decoder used to return success leaving half the scanline
 * uninitialized.  Checked value-based with two pre-fill patterns. */

namespace
{

/* 10x10, YCbCr, 2x2 subsampling, 3 samples/pixel, planar separate. */
const unsigned char kJpegPlanarImage[] = {
    0x49, 0x49, 0x2a, 0x00, 0x8a, 0x00, 0x00, 0x00, 0xff, 0xd8, 0xff, 0xc0,
    0x00, 0x0b, 0x08, 0x00, 0x0a, 0x00, 0x0a, 0x01, 0x00, 0x11, 0x00, 0xff,
    0xda, 0x00, 0x08, 0x01, 0x00, 0x00, 0x00, 0x3f, 0x00, 0xf2, 0x7f, 0xec,
    0x69, 0x24, 0xdf, 0xbc, 0xbb, 0x6f, 0x6d, 0xef, 0x93, 0x9d, 0xcd, 0xcf,
    0x27, 0xd4, 0xf2, 0x7f, 0x33, 0x4f, 0xfe, 0xc1, 0xff, 0x00, 0x62, 0xbb,
    0x04, 0x55, 0xfe, 0xe8, 0xfc, 0xaa, 0x6d, 0xab, 0xfd, 0xd1, 0xf9, 0x57,
    0xff, 0xd9, 0xff, 0xd8, 0xff, 0xc0, 0x00, 0x0b, 0x08, 0x00, 0x05, 0x00,
    0x05, 0x01, 0x01, 0x11, 0x01, 0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x11,
    0x00, 0x3f, 0x00, 0xc5, 0x61, 0x20, 0x7f, 0xff, 0xd9, 0xff, 0xd8, 0xff,
    0xc0, 0x00, 0x0b, 0x08, 0x00, 0x05, 0x00, 0x05, 0x01, 0x02, 0x11, 0x01,
    0xff, 0xda, 0x00, 0x08, 0x01, 0x02, 0x11, 0x00, 0x3f, 0x00, 0xfd, 0x2d,
    0x61, 0x20, 0x7f, 0xff, 0xd9, 0x00, 0x0e, 0x00, 0x00, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x38, 0x01, 0x00, 0x00, 0x03, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x06, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x11, 0x01, 0x04, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x44, 0x01, 0x00, 0x00, 0x12, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x16, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x17, 0x01, 0x03, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x3e, 0x01, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x5b, 0x01, 0x07, 0x00,
    0x3e, 0x02, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x12, 0x02, 0x03, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x14, 0x02, 0x05, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x50, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x08, 0x00, 0x08, 0x00, 0x42, 0x00, 0x1f, 0x00, 0x20, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x4a, 0x00, 0x00, 0x00, 0x69, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0xff, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0xff, 0xd8, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06,
    0x05, 0x08, 0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0a, 0x0c, 0x14, 0x0d,
    0x0c, 0x0b, 0x0b, 0x0c, 0x19, 0x12, 0x13, 0x0f, 0x14, 0x1d, 0x1a, 0x1f,
    0x1e, 0x1d, 0x1a, 0x1c, 0x1c, 0x20, 0x24, 0x2e, 0x27, 0x20, 0x22, 0x2c,
    0x23, 0x1c, 0x1c, 0x28, 0x37, 0x29, 0x2c, 0x30, 0x31, 0x34, 0x34, 0x34,
    0x1f, 0x27, 0x39, 0x3d, 0x38, 0x32, 0x3c, 0x2e, 0x33, 0x34, 0x32, 0xff,
    0xdb, 0x00, 0x43, 0x01, 0x09, 0x09, 0x09, 0x0c, 0x0b, 0x0c, 0x18, 0x0d,
    0x0d, 0x18, 0x32, 0x21, 0x1c, 0x21, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0xff, 0xc4, 0x00, 0x1f,
    0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
    0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02,
    0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00,
    0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31,
    0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91,
    0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33,
    0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43,
    0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57,
    0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73,
    0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2,
    0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00, 0x1f,
    0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
    0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x11, 0x00, 0x02,
    0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01,
    0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06,
    0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14,
    0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62,
    0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19,
    0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56,
    0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a,
    0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85,
    0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2,
    0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
    0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2,
    0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xd9,
};

} // namespace

TEST_F(Jpeg, SeparateShortScanlinesAreFullyWritten)
{
    MemoryTiff mem1;
    MemoryTiff mem2;
    mem1.data().assign(kJpegPlanarImage,
                       kJpegPlanarImage + sizeof(kJpegPlanarImage));
    mem2.data() = mem1.data();
    ErrorCapture cap;

    uint16_t compression = 0;
    uint16_t pc = 0;
    uint16_t spp = 1;
    tmsize_t sl;
    {
        TiffPtr tif = adopt(mem1.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COMPRESSION, &compression),
                  1);
        ASSERT_EQ(compression, COMPRESSION_JPEG);
        TIFFGetFieldDefaulted(tif.get(), TIFFTAG_PLANARCONFIG, &pc);
        TIFFGetFieldDefaulted(tif.get(), TIFFTAG_SAMPLESPERPIXEL, &spp);
        sl = TIFFScanlineSize(tif.get());
    }
    ASSERT_EQ(pc, PLANARCONFIG_SEPARATE);
    ASSERT_GE(spp, 2);
    ASSERT_GT(sl, 0);

    std::vector<unsigned char> buf1((size_t)sl);
    std::vector<unsigned char> buf2((size_t)sl);
    TiffPtr t1 = adopt(mem1.open("r", cap.options()));
    TiffPtr t2 = adopt(mem2.open("r", cap.options()));
    ASSERT_NE(t1, nullptr);
    ASSERT_NE(t2, nullptr);
    for (uint16_t plane = 1; plane < spp; plane++)
    {
        /* The chroma components of this 10x10 image are stored at half
         * height (2x2 subsampling), so only rows 0..4 exist; reading past
         * them makes libjpeg take its error exit, which is not what this
         * test is about. */
        for (uint32_t row = 0; row < 5; row++)
        {
            memset(buf1.data(), 0xAA, (size_t)sl);
            memset(buf2.data(), 0x55, (size_t)sl);
            ASSERT_GE(TIFFReadScanline(t1.get(), buf1.data(), row, plane), 0)
                << "plane " << plane << " row " << row;
            ASSERT_GE(TIFFReadScanline(t2.get(), buf2.data(), row, plane), 0)
                << "plane " << plane << " row " << row;
            for (tmsize_t i = 0; i < sl; i++)
            {
                ASSERT_FALSE(buf1[(size_t)i] == 0xAA && buf2[(size_t)i] == 0x55)
                    << "plane " << plane << " row " << row << " byte " << i
                    << " was not written although the decode reported "
                       "success";
            }
        }
    }
}

namespace
{

/* The same defect through TIFFReadEncodedStrip(): with 4x1 subsampling
 * the chroma rows are a quarter of TIFFScanlineSize(), so whole-strip
 * reads used to return success with three quarters of every chroma row
 * unwritten.  The file is produced by libtiff's own encoder. */
void checkSeparateShortStrip(uint16_t bps)
{
    constexpr uint32_t kW = 64;
    constexpr uint32_t kH = 8;
    MemoryTiff mem;
    ErrorCapture cap;
    tmsize_t ss;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, kH);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, bps);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
        TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
        TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, 4, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kH);
        ss = TIFFStripSize(t);
        ASSERT_GT(ss, 0);
        std::vector<unsigned char> wbuf((size_t)ss, 0x40);
        for (uint32_t strip = 0; strip < 3; strip++)
        {
            if (TIFFWriteEncodedStrip(t, strip, wbuf.data(), ss) < 0)
            {
                /* The pinned escape of the original: a 12-bit write
                 * failure is not an error of this test's subject. */
                if (bps == 12)
                {
                    GTEST_SKIP()
                        << "12-bit separate-plane JPEG write unsupported";
                }
                FAIL() << "cannot write strip " << strip;
            }
        }
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<unsigned char> buf1((size_t)ss);
    std::vector<unsigned char> buf2((size_t)ss);
    for (uint32_t strip = 1; strip < 3; strip++)
    {
        memset(buf1.data(), 0xAA, (size_t)ss);
        memset(buf2.data(), 0x55, (size_t)ss);
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), strip, buf1.data(), ss), ss);
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), strip, buf2.data(), ss), ss);
        for (tmsize_t i = 0; i < ss; i++)
        {
            ASSERT_FALSE(buf1[(size_t)i] == 0xAA && buf2[(size_t)i] == 0x55)
                << bps << "-bit strip " << strip << " byte " << i
                << " was not written although the decode reported success";
        }
    }
}

} // namespace

TEST_F(Jpeg, SeparateShortStripsAreFullyWritten8Bit)
{
    checkSeparateShortStrip(8);
}

TEST_F(Jpeg, SeparateShortStripsAreFullyWritten12Bit)
{
    checkSeparateShortStrip(12);
}

/* ported from test/test_ojpeg_short_scanlines.c
 *
 * OJPEG cases live in the JPEG suite (planning ruling): a whole suite for
 * one decode-only program is not worth the registration surface.  A 64x32
 * tiled OJPEG image with 32x32 tiles whose JPEG frame only has the lines
 * of the first tile: reading the second tile used to report success
 * without writing the buffer and must fail.  The padded-tile cases cover
 * the opposite: frames ending at ImageLength whose padding rows must be
 * written as zeros, not rejected. */

namespace
{

const unsigned char kOjpegShortFrame[] = {
    0x49, 0x49, 0x2a, 0x00, 0xfa, 0x01, 0x00, 0x00, 0xff, 0xd8, 0xff, 0xe0,
    0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x02, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x02, 0x01, 0x01, 0x01, 0x02, 0x02, 0x02, 0x02, 0x02,
    0x04, 0x03, 0x02, 0x02, 0x02, 0x02, 0x05, 0x04, 0x04, 0x03, 0x04, 0x06,
    0x05, 0x06, 0x06, 0x06, 0x05, 0x06, 0x06, 0x06, 0x07, 0x09, 0x08, 0x06,
    0x07, 0x09, 0x07, 0x06, 0x06, 0x08, 0x0b, 0x08, 0x09, 0x0a, 0x0a, 0x0a,
    0x0a, 0x0a, 0x06, 0x08, 0x0b, 0x0c, 0x0b, 0x0a, 0x0c, 0x09, 0x0a, 0x0a,
    0x0a, 0xff, 0xc0, 0x00, 0x0b, 0x08, 0x00, 0x20, 0x00, 0x20, 0x01, 0x01,
    0x11, 0x00, 0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff,
    0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03,
    0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00,
    0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1,
    0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
    0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35,
    0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65,
    0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
    0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94,
    0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
    0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
    0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6,
    0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa, 0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00,
    0xfc, 0x6f, 0xf0, 0x47, 0xc2, 0x4f, 0xb9, 0xfe, 0x8b, 0xfa, 0x57, 0xb0,
    0x78, 0x23, 0xe1, 0x27, 0xdc, 0xff, 0x00, 0x45, 0xfd, 0x2b, 0xd8, 0x3c,
    0x11, 0xf0, 0x93, 0xee, 0x7f, 0xa2, 0xfe, 0x95, 0xec, 0x1e, 0x08, 0xf8,
    0x49, 0xf7, 0x3f, 0xd1, 0x7f, 0x4a, 0xf9, 0xff, 0x00, 0xc1, 0x1f, 0x09,
    0x3e, 0xe7, 0xfa, 0x2f, 0xe9, 0x5e, 0xc1, 0xe0, 0x8f, 0x84, 0x9f, 0x73,
    0xfd, 0x17, 0xf4, 0xaf, 0x60, 0xf0, 0x47, 0xc2, 0x4f, 0xb9, 0xfe, 0x8b,
    0xfa, 0x57, 0xb0, 0x78, 0x23, 0xe1, 0x27, 0xdc, 0xff, 0x00, 0x45, 0xfd,
    0x2b, 0xe7, 0xff, 0x00, 0x04, 0x7c, 0x24, 0xfb, 0x9f, 0xe8, 0xbf, 0xa5,
    0x7b, 0x07, 0x82, 0x3e, 0x12, 0x7d, 0xcf, 0xf4, 0x5f, 0xd2, 0xbd, 0x83,
    0xc1, 0x1f, 0x09, 0x3e, 0xe7, 0xfa, 0x2f, 0xe9, 0x5e, 0xc1, 0xe0, 0x8f,
    0x84, 0x9f, 0x73, 0xfd, 0x17, 0xf4, 0xaf, 0x9f, 0xfc, 0x11, 0xf0, 0x93,
    0xee, 0x7f, 0xa2, 0xfe, 0x95, 0xec, 0x1e, 0x08, 0xf8, 0x49, 0xf7, 0x3f,
    0xd1, 0x7f, 0x4a, 0xf6, 0x0f, 0x04, 0x7c, 0x24, 0xfb, 0x9f, 0xe8, 0xbf,
    0xa5, 0x7b, 0x07, 0x82, 0x3e, 0x12, 0x7d, 0xcf, 0xf4, 0x5f, 0xd2, 0xbf,
    0xff, 0xd9, 0x0c, 0x00, 0x00, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x40, 0x00, 0x00, 0x00, 0x01, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x06, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x15, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x42, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x43, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x44, 0x01, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x90, 0x02, 0x00, 0x00, 0x45, 0x01, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x98, 0x02, 0x00, 0x00, 0x00, 0x02, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0xf2, 0x01, 0x00, 0x00, 0xf2, 0x01, 0x00, 0x00,
};

const unsigned char kOjpegPaddedGray[] = {
    0x49, 0x49, 0x2a, 0x00, 0x3c, 0x02, 0x00, 0x00, 0xff, 0xd8, 0xff, 0xdb,
    0x00, 0x43, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0xff, 0xc0, 0x00, 0x0b, 0x08,
    0x00, 0x28, 0x00, 0x20, 0x01, 0x01, 0x11, 0x00, 0xff, 0xc4, 0x00, 0x1f,
    0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
    0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02,
    0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00,
    0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31,
    0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91,
    0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33,
    0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43,
    0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57,
    0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73,
    0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2,
    0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xdd, 0x00, 0x04,
    0x00, 0x10, 0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00,
    0xfe, 0x29, 0xff, 0x00, 0xe1, 0x49, 0x7f, 0xd3, 0xa7, 0xfe, 0x39, 0xff,
    0x00, 0xd6, 0xa3, 0xfe, 0x14, 0x97, 0xfd, 0x3a, 0x7f, 0xe3, 0x9f, 0xfd,
    0x6a, 0x3f, 0xe1, 0x49, 0x7f, 0xd3, 0xa7, 0xfe, 0x39, 0xff, 0x00, 0xd6,
    0xa3, 0xfe, 0x14, 0x97, 0xfd, 0x3a, 0x7f, 0xe3, 0x9f, 0xfd, 0x6a, 0xfd,
    0x80, 0xff, 0x00, 0x85, 0x25, 0xff, 0x00, 0x4e, 0x9f, 0xf8, 0xe7, 0xff,
    0x00, 0x5a, 0x8f, 0xf8, 0x52, 0x5f, 0xf4, 0xe9, 0xff, 0x00, 0x8e, 0x7f,
    0xf5, 0xa8, 0xff, 0x00, 0x85, 0x25, 0xff, 0x00, 0x4e, 0x9f, 0xf8, 0xe7,
    0xff, 0x00, 0x5a, 0x8f, 0xf8, 0x52, 0x5f, 0xf4, 0xe9, 0xff, 0x00, 0x8e,
    0x7f, 0xf5, 0xab, 0xf6, 0x03, 0xfe, 0x14, 0x97, 0xfd, 0x3a, 0x7f, 0xe3,
    0x9f, 0xfd, 0x6a, 0x3f, 0xe1, 0x49, 0x7f, 0xd3, 0xa7, 0xfe, 0x39, 0xff,
    0x00, 0xd6, 0xa3, 0xfe, 0x14, 0x97, 0xfd, 0x3a, 0x7f, 0xe3, 0x9f, 0xfd,
    0x6a, 0x3f, 0xe1, 0x49, 0x7f, 0xd3, 0xa7, 0xfe, 0x39, 0xff, 0x00, 0xd6,
    0xaf, 0xd8, 0x0f, 0xf8, 0x52, 0x5f, 0xf4, 0xe9, 0xff, 0x00, 0x8e, 0x7f,
    0xf5, 0xa8, 0xff, 0x00, 0x85, 0x25, 0xff, 0x00, 0x4e, 0x9f, 0xf8, 0xe7,
    0xff, 0x00, 0x5a, 0x8f, 0xf8, 0x52, 0x5f, 0xf4, 0xe9, 0xff, 0x00, 0x8e,
    0x7f, 0xf5, 0xa8, 0xff, 0x00, 0x85, 0x25, 0xff, 0x00, 0x4e, 0x9f, 0xf8,
    0xe7, 0xff, 0x00, 0x5a, 0xbf, 0xff, 0xd0, 0xfe, 0xaa, 0x3f, 0xe1, 0x49,
    0x7f, 0xd3, 0xa7, 0xfe, 0x39, 0xff, 0x00, 0xd6, 0xa3, 0xfe, 0x14, 0x97,
    0xfd, 0x3a, 0x7f, 0xe3, 0x9f, 0xfd, 0x6a, 0x3f, 0xe1, 0x49, 0x7f, 0xd3,
    0xa7, 0xfe, 0x39, 0xff, 0x00, 0xd6, 0xa3, 0xfe, 0x14, 0x97, 0xfd, 0x3a,
    0x7f, 0xe3, 0x9f, 0xfd, 0x6a, 0xff, 0xd9, 0x00, 0x0b, 0x00, 0x00, 0x01,
    0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x01, 0x01,
    0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x02, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x03, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x06, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x15, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1c, 0x01,
    0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x42, 0x01,
    0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x43, 0x01,
    0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x44, 0x01,
    0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 0xc6, 0x02, 0x00, 0x00, 0x45, 0x01,
    0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 0xce, 0x02, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x0b, 0x02, 0x00, 0x00, 0x01, 0x02,
    0x00, 0x00, 0x2e, 0x00, 0x00, 0x00,
};

const unsigned char kOjpegPaddedYcbcr[] = {
    0x49, 0x49, 0x2a, 0x00, 0x32, 0x03, 0x00, 0x00, 0xff, 0xd8, 0xff, 0xdb,
    0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03,
    0x03, 0x04, 0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05,
    0x0a, 0x07, 0x07, 0x06, 0x08, 0x0c, 0x0a, 0x0c, 0x0c, 0x0b, 0x0a, 0x0b,
    0x0b, 0x0d, 0x0e, 0x12, 0x10, 0x0d, 0x0e, 0x11, 0x0e, 0x0b, 0x0b, 0x10,
    0x16, 0x10, 0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0c, 0x0f, 0x17, 0x18,
    0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xff, 0xdb, 0x00, 0x43, 0x01,
    0x03, 0x04, 0x04, 0x05, 0x04, 0x05, 0x09, 0x05, 0x05, 0x09, 0x14, 0x0d,
    0x0b, 0x0d, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
    0x14, 0x14, 0x14, 0x14, 0xff, 0xc0, 0x00, 0x11, 0x08, 0x00, 0x30, 0x00,
    0x20, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xff,
    0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5,
    0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04,
    0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05,
    0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
    0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1,
    0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19,
    0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38,
    0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54,
    0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84,
    0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
    0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa,
    0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4,
    0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7,
    0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff,
    0xc4, 0x00, 0x1f, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5,
    0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04,
    0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05,
    0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32,
    0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52,
    0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1,
    0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53,
    0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67,
    0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82,
    0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95,
    0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8,
    0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2,
    0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5,
    0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8,
    0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff,
    0xdd, 0x00, 0x04, 0x00, 0x04, 0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00,
    0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0xfc, 0xcf, 0xb6, 0xd1, 0x3a,
    0x7c, 0xb5, 0xab, 0x6d, 0xa2, 0x74, 0xf9, 0x6b, 0xab, 0xb6, 0xd1, 0x3a,
    0x7c, 0xb5, 0xab, 0x6d, 0xa2, 0x74, 0xf9, 0x6b, 0xed, 0x7f, 0xaf, 0xeb,
    0xfa, 0xd4, 0xfb, 0x5f, 0xeb, 0xfa, 0xfe, 0xb4, 0x39, 0x5b, 0x6d, 0x13,
    0xa7, 0xcb, 0x5a, 0xb6, 0xda, 0x27, 0x4f, 0x96, 0xba, 0xbb, 0x6d, 0x13,
    0xa7, 0xcb, 0x5a, 0xb6, 0xda, 0x27, 0x4f, 0x96, 0x8f, 0xeb, 0xfa, 0xfd,
    0x5f, 0xc9, 0x0f, 0xfa, 0xfe, 0xbf, 0xad, 0x42, 0xdb, 0x44, 0xe9, 0xf2,
    0xd6, 0xad, 0xb6, 0x89, 0xd3, 0xe5, 0xae, 0xae, 0xdb, 0x44, 0xe9, 0xf2,
    0xd6, 0xad, 0xb6, 0x89, 0xd3, 0xe5, 0xa3, 0xfa, 0xfe, 0xbf, 0x57, 0xf2,
    0x42, 0xfe, 0xbf, 0xaf, 0xd1, 0xfc, 0x99, 0xca, 0xdb, 0x68, 0x9d, 0x3e,
    0x5a, 0xd5, 0xb6, 0xd1, 0x3a, 0x7c, 0xb5, 0xd5, 0xdb, 0x68, 0x9d, 0x3e,
    0x5a, 0xd5, 0xb6, 0xd1, 0x3a, 0x7c, 0xb4, 0xff, 0x00, 0xaf, 0xeb, 0xfa,
    0xd0, 0x3f, 0xaf, 0xeb, 0xfa, 0xd0, 0xff, 0xd0, 0xe3, 0xed, 0xb4, 0x4e,
    0x9f, 0x2d, 0x6a, 0xdb, 0x68, 0x9d, 0x3e, 0x5a, 0x28, 0xaf, 0xb5, 0x5f,
    0xe5, 0xf8, 0xff, 0x00, 0x97, 0x43, 0xed, 0x5f, 0xf9, 0xfe, 0x1f, 0xe7,
    0xd4, 0xd6, 0xb6, 0xd1, 0x3a, 0x7c, 0xb5, 0xab, 0x6d, 0xa2, 0x74, 0xf9,
    0x68, 0xa2, 0x97, 0x4b, 0xfa, 0xfe, 0x63, 0xb6, 0xb6, 0xf4, 0xfc, 0x8f,
    0xff, 0xd9, 0x0c, 0x00, 0x00, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x01, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x30, 0x00, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00,
    0xc8, 0x03, 0x00, 0x00, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x06, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x15, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x1c, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x42, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x43, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x44, 0x01, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
    0xce, 0x03, 0x00, 0x00, 0x45, 0x01, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
    0xd6, 0x03, 0x00, 0x00, 0x12, 0x02, 0x03, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x08, 0x00,
    0x08, 0x00, 0x08, 0x00, 0x00, 0x00, 0xfc, 0x02, 0x00, 0x00, 0xf2, 0x02,
    0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
};

/* Read the second tile of a padded 32x32-tiled image: the read succeeds,
 * the image rows are written and the padding rows are zero. */
void checkOjpegPaddedTile(const unsigned char *image, size_t imagesize)
{
    MemoryTiff mem;
    mem.data().assign(image, image + imagesize);
    mem.enableMap(true);
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    uint32_t imagewidth = 0;
    uint32_t imagelength = 0;
    uint32_t tilewidth = 0;
    uint32_t tilelength = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &imagewidth), 1);
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &imagelength), 1);
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_TILEWIDTH, &tilewidth), 1);
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_TILELENGTH, &tilelength), 1);
    ASSERT_NE(tilewidth, 0u);
    ASSERT_NE(tilelength, 0u);
    const tmsize_t tilesize = TIFFTileSize(t);
    const tmsize_t rowsize = TIFFTileRowSize(t);
    ASSERT_GT(tilesize, 0);
    /* A plain test rather than ASSERT_GT() so that static analysers see
     * the guard on the divisor below. */
    if (rowsize <= 0)
    {
        FAIL() << "TIFFTileRowSize() returned " << rowsize;
    }
    ASSERT_EQ(tilesize % rowsize, 0);

    uint32_t tilesAcross = (imagewidth + tilewidth - 1) / tilewidth;
    if (tilesAcross == 0)
    {
        tilesAcross = 1;
    }
    const uint32_t tileRow = 1 / tilesAcross;
    const uint32_t rowStart = tileRow * tilelength;
    const uint32_t rows = (uint32_t)(tilesize / rowsize);
    uint32_t valid = rowStart < imagelength ? imagelength - rowStart : 0;
    if (valid > rows)
    {
        valid = rows;
    }

    std::vector<unsigned char> buf((size_t)tilesize, 0xA5);
    ASSERT_EQ(TIFFReadEncodedTile(t, 1, buf.data(), tilesize), tilesize);
    bool written = false;
    for (tmsize_t i = 0; i < (tmsize_t)valid * rowsize; i++)
    {
        written |= buf[(size_t)i] != 0xA5;
    }
    if (valid > 0)
    {
        EXPECT_TRUE(written) << "image rows were not written";
    }
    for (tmsize_t i = (tmsize_t)valid * rowsize; i < tilesize; i++)
    {
        ASSERT_EQ(buf[(size_t)i], 0) << "padding byte " << i;
    }
}

} // namespace

TEST(OJpegShortScanlines, ShortFrameSecondTileFails)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    MemoryTiff mem;
    mem.data().assign(kOjpegShortFrame,
                      kOjpegShortFrame + sizeof(kOjpegShortFrame));
    mem.enableMap(true);
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    unsigned char tile[32 * 32];
    ASSERT_EQ(TIFFReadEncodedTile(tif.get(), 0, tile, sizeof(tile)),
              (tmsize_t)sizeof(tile));
    EXPECT_EQ(TIFFReadEncodedTile(tif.get(), 1, tile, sizeof(tile)), -1)
        << "reading the tile past the short frame did not fail";
}

TEST(OJpegShortScanlines, PaddedGrayTileWritesPaddingAsZero)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    ASSERT_NO_FATAL_FAILURE(
        checkOjpegPaddedTile(kOjpegPaddedGray, sizeof(kOjpegPaddedGray)));
}

TEST(OJpegShortScanlines, PaddedYcbcrTileWritesPaddingAsZero)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    ASSERT_NO_FATAL_FAILURE(
        checkOjpegPaddedTile(kOjpegPaddedYcbcr, sizeof(kOjpegPaddedYcbcr)));
}
