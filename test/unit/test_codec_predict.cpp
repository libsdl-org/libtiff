/*
 * Black-box tests of the predictor stage (tif_predict.c) through the
 * public API.
 *
 * The predictor is not a codec of its own: it is a filter layered over
 * the codecs that call TIFFPredictorInit() (LZW, Deflate, ZSTD, ...).
 * These tests use COMPRESSION_LZW as the carrier codec throughout and
 * characterise the current behaviour of PREDICTOR_NONE,
 * PREDICTOR_HORIZONTAL and PREDICTOR_FLOATINGPOINT before any internal
 * refactoring: the tag plumbing, the per-row differencing and
 * accumulation at each bit depth, the stride (samples-per-pixel)
 * handling, the byte-swap interaction, and the validity rules enforced
 * by PredictorSetup().
 *
 * The exact pre-compression byte streams the predictors produce are
 * pinned with a raw-strip transplant: a strip written with one PREDICTOR
 * value is copied byte for byte (TIFFReadRawStrip) into a hand-assembled
 * file (RawTiff) whose IFD declares a different PREDICTOR value.  LZW
 * itself is predictor-agnostic, so decoding the transplanted strip with
 * PREDICTOR 1 exposes the literal differenced bytes the writer put on
 * disk, and re-tagging an undifferenced strip as PREDICTOR 2 exposes the
 * accumulation step in isolation.  Those bytes are visible to every
 * reader of the files libtiff writes, so unintended changes to the
 * differencing should fail a test even when the data still round-trips.
 */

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

// Every test skips when the carrier codec is not compiled in.
class Predictor : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
        {
            GTEST_SKIP() << "LZW codec not configured";
        }
    }
};

/*
 * Set the fields of a width x length LZW image.  A predictor of 0 leaves
 * TIFFTAG_PREDICTOR unset; a sampleFormat of 0 leaves TIFFTAG_SAMPLEFORMAT
 * unset.  The compression is set before the predictor: the Predictor tag
 * only exists on a handle once a predictor-aware codec is installed.
 */
void setLzwFields(TIFF *tif, uint32_t width, uint32_t length,
                  uint16_t bitsPerSample, uint16_t samplesPerPixel,
                  uint16_t predictor, uint32_t rowsPerStrip,
                  uint16_t sampleFormat = 0)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           samplesPerPixel == 3 ? PHOTOMETRIC_RGB
                                                : PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
    if (predictor != 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PREDICTOR, predictor), 1);
    }
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
    if (sampleFormat != 0)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, sampleFormat), 1);
    }
}

// Read back the compressed bytes of strip 0 for transplanting.
std::vector<uint8_t> readRawStrip0(MemoryTiff &mem)
{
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

/*
 * Build a one-IFD single-strip LZW greyscale file around a transplanted
 * raw strip, declaring the given PREDICTOR value.
 */
void buildLzwFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                  uint32_t width, uint32_t length, uint16_t bitsPerSample,
                  uint16_t predictor)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {bitsPerSample}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_LZW}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {length}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
        raw.entryShort(TIFFTAG_PREDICTOR, {predictor}),
    });
    mem.data() = raw.bytes();
}

// A syntactically valid LZW strip (one 8-bit pixel) for IFDs whose
// predictor configuration must be rejected before any byte is decoded.
std::vector<uint8_t> minimalLzwStrip()
{
    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    EXPECT_NE(w, nullptr);
    if (w == nullptr)
    {
        return {};
    }
    setLzwFields(w, 1, 1, 8, 1, PREDICTOR_NONE, 1);
    uint8_t pixel = 0x55;
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, &pixel, 1), 1);
    TIFFClose(w);
    return readRawStrip0(mem);
}

/*
 * Round-trip integer samples through LZW + PREDICTOR_HORIZONTAL.  The
 * pseudo-random values rise and fall so the differences wrap in both
 * directions at every width.
 */
template <typename Sample>
void horizontalRoundTrip(const char *mode, uint16_t samplesPerPixel)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 3;
    std::vector<Sample> pixels(kWidth * kLength * samplesPerPixel);
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    for (Sample &pixel : pixels)
    {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        pixel = static_cast<Sample>(seed >> 16);
    }
    const tmsize_t byteCount =
        static_cast<tmsize_t>(pixels.size() * sizeof(Sample));

    MemoryTiff mem;
    TIFF *w = mem.open(mode);
    ASSERT_NE(w, nullptr);
    setLzwFields(w, kWidth, kLength, sizeof(Sample) * 8, samplesPerPixel,
                 PREDICTOR_HORIZONTAL, kLength);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), byteCount), byteCount);
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint16_t predictor = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_PREDICTOR, &predictor), 1);
    EXPECT_EQ(predictor, PREDICTOR_HORIZONTAL);
    std::vector<Sample> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), byteCount), byteCount);
    EXPECT_EQ(
        std::memcmp(out.data(), pixels.data(), static_cast<size_t>(byteCount)),
        0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

// Round-trip IEEE floating point samples through LZW + PREDICTOR 3.
template <typename Sample>
void floatingPointRoundTrip(const char *mode, MemoryTiff &mem)
{
    constexpr uint32_t kWidth = 6;
    constexpr uint32_t kLength = 2;
    std::vector<Sample> pixels(kWidth * kLength);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] =
            static_cast<Sample>((i % 2 ? -1.0 : 1.0) *
                                (static_cast<double>(i) * 0.3125 + 1.0 / 3.0));
    }
    const tmsize_t byteCount =
        static_cast<tmsize_t>(pixels.size() * sizeof(Sample));

    TIFF *w = mem.open(mode);
    ASSERT_NE(w, nullptr);
    setLzwFields(w, kWidth, kLength, sizeof(Sample) * 8, 1,
                 PREDICTOR_FLOATINGPOINT, kLength, SAMPLEFORMAT_IEEEFP);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(), byteCount), byteCount);
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint16_t predictor = 0;
    ASSERT_EQ(TIFFGetField(r, TIFFTAG_PREDICTOR, &predictor), 1);
    EXPECT_EQ(predictor, PREDICTOR_FLOATINGPOINT);
    std::vector<Sample> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), byteCount), byteCount);
    EXPECT_EQ(
        std::memcmp(out.data(), pixels.data(), static_cast<size_t>(byteCount)),
        0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

} // namespace

TEST_F(Predictor, DefaultPredictorIsNone)
{
    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setLzwFields(w, 4, 1, 8, 1, 0 /* leave unset */, 1);

    uint16_t predictor = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(w, TIFFTAG_PREDICTOR, &predictor), 1);
    EXPECT_EQ(predictor, PREDICTOR_NONE);

    /* The plain (non-defaulted) get fails while the tag is unset:
     * TIFFVGetField checks the directory's field-set bit before the
     * codec's tag hook, which would have answered 1, is consulted. */
    predictor = 0;
    EXPECT_EQ(TIFFGetField(w, TIFFTAG_PREDICTOR, &predictor), 0);
    EXPECT_EQ(predictor, 0);
    TIFFClose(w);
}

TEST_F(Predictor, PredictorTagRoundTripsThroughFile)
{
    /* Horizontal on an 8-bit file. */
    {
        MemoryTiff mem;
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setLzwFields(w, 4, 1, 8, 1, PREDICTOR_HORIZONTAL, 1);
        uint8_t pixels[4] = {1, 2, 3, 4};
        ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels, 4), 4);
        TIFFClose(w);

        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        uint16_t predictor = 0;
        ASSERT_EQ(TIFFGetField(r, TIFFTAG_PREDICTOR, &predictor), 1);
        EXPECT_EQ(predictor, PREDICTOR_HORIZONTAL);
        TIFFClose(r);
    }

    /* Floating point on a 32-bit IEEEFP file. */
    {
        MemoryTiff mem;
        TIFF *w = mem.open("wl");
        ASSERT_NE(w, nullptr);
        setLzwFields(w, 2, 1, 32, 1, PREDICTOR_FLOATINGPOINT, 1,
                     SAMPLEFORMAT_IEEEFP);
        float pixels[2] = {1.0f, 2.0f};
        ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels, 8), 8);
        TIFFClose(w);

        TIFF *r = mem.open("r");
        ASSERT_NE(r, nullptr);
        uint16_t predictor = 0;
        ASSERT_EQ(TIFFGetField(r, TIFFTAG_PREDICTOR, &predictor), 1);
        EXPECT_EQ(predictor, PREDICTOR_FLOATINGPOINT);
        TIFFClose(r);
    }
}

TEST_F(Predictor, HorizontalRoundTrips)
{
    /* Every bit depth PredictorSetup accepts for horizontal
     * differencing, plus the stride > 1 (contiguous RGB) case. */
    {
        SCOPED_TRACE("8-bit spp 1");
        horizontalRoundTrip<uint8_t>("wl", 1);
    }
    {
        SCOPED_TRACE("8-bit spp 3");
        horizontalRoundTrip<uint8_t>("wl", 3);
    }
    {
        SCOPED_TRACE("16-bit spp 1");
        horizontalRoundTrip<uint16_t>("wl", 1);
    }
    {
        SCOPED_TRACE("16-bit spp 3");
        horizontalRoundTrip<uint16_t>("wl", 3);
    }
    {
        SCOPED_TRACE("32-bit spp 1");
        horizontalRoundTrip<uint32_t>("wl", 1);
    }
    {
        SCOPED_TRACE("64-bit spp 1");
        horizontalRoundTrip<uint64_t>("wl", 1);
    }
}

TEST_F(Predictor, Horizontal16BitBigEndianRoundTrip)
{
    /* On an opposite-order file the differencing and the byte swap
     * interact: swabHorDiff16 differences in native order and then
     * swaps, swabHorAcc16 swaps before accumulating.  The round trip
     * must still be exact. */
    horizontalRoundTrip<uint16_t>("wb", 1);
}

TEST_F(Predictor, FloatingPoint32RoundTrip)
{
    MemoryTiff mem;
    floatingPointRoundTrip<float>("wl", mem);
}

TEST_F(Predictor, FloatingPoint64RoundTrip)
{
    /* PredictorSetup accepts 64-bit samples for the floating point
     * predictor (the source carries a "Should 64 be allowed?" comment),
     * so double data is characterised as round-tripping. */
    MemoryTiff mem;
    floatingPointRoundTrip<double>("wl", mem);
}

TEST_F(Predictor, FloatingPoint32BigEndianRoundTrip)
{
    /* The floating point predictor stores byte planes in a fixed
     * (big-endian) order, so unlike the horizontal predictor its
     * pre-compression byte stream does not depend on the file byte
     * order: a big-endian file carries the identical compressed strip. */
    MemoryTiff little;
    floatingPointRoundTrip<float>("wl", little);
    MemoryTiff big;
    floatingPointRoundTrip<float>("wb", big);
    EXPECT_EQ(readRawStrip0(little), readRawStrip0(big));
}

TEST_F(Predictor, HorizontalDeltasAreStoredOnDisk)
{
    /* Write {10, 13, 10, 2} with PREDICTOR 2, then transplant the raw
     * strip into a PREDICTOR 1 file: decoding performs only the LZW
     * step, exposing the literal differenced bytes.  horDiff8 stores
     * value - previous modulo 256 with the first sample verbatim, so
     * the bytes on disk are {10, 3, 253, 248}. */
    MemoryTiff src;
    TIFF *w = src.open("wl");
    ASSERT_NE(w, nullptr);
    setLzwFields(w, 4, 1, 8, 1, PREDICTOR_HORIZONTAL, 1);
    uint8_t pixels[4] = {10, 13, 10, 2};
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels, 4), 4);
    TIFFClose(w);
    const std::vector<uint8_t> strip = readRawStrip0(src);
    ASSERT_FALSE(strip.empty());

    MemoryTiff dst;
    buildLzwFile(dst, strip, 4, 1, 8, PREDICTOR_NONE);
    ErrorCapture capture;
    TIFF *r = dst.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out[4] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out, 4), 4);
    EXPECT_EQ(out[0], 10);  /* first sample, verbatim */
    EXPECT_EQ(out[1], 3);   /* 13 - 10 */
    EXPECT_EQ(out[2], 253); /* (10 - 13) mod 256 */
    EXPECT_EQ(out[3], 248); /* (2 - 10) mod 256 */
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Predictor, HorizontalAccumulationIsAppliedOnRead)
{
    /* The inverse transplant: write the delta bytes {10, 3, 253, 248}
     * undifferenced (PREDICTOR 1), re-tag the raw strip as PREDICTOR 2,
     * and decode.  horAcc8 accumulates modulo 256, reconstructing
     * {10, 13, 10, 2}. */
    MemoryTiff src;
    TIFF *w = src.open("wl");
    ASSERT_NE(w, nullptr);
    setLzwFields(w, 4, 1, 8, 1, PREDICTOR_NONE, 1);
    uint8_t deltas[4] = {10, 3, 253, 248};
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, deltas, 4), 4);
    TIFFClose(w);
    const std::vector<uint8_t> strip = readRawStrip0(src);
    ASSERT_FALSE(strip.empty());

    MemoryTiff dst;
    buildLzwFile(dst, strip, 4, 1, 8, PREDICTOR_HORIZONTAL);
    ErrorCapture capture;
    TIFF *r = dst.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out[4] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out, 4), 4);
    EXPECT_EQ(out[0], 10);
    EXPECT_EQ(out[1], 13); /* 10 + 3 */
    EXPECT_EQ(out[2], 10); /* (13 + 253) mod 256 */
    EXPECT_EQ(out[3], 2);  /* (10 + 248) mod 256 */
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Predictor, FloatingPointOnDiskBytesArePinned)
{
    /* Write {1.0f, 2.0f} with PREDICTOR 3 and transplant the raw strip
     * into an uncompressed-predictor 8-bit file to expose the exact
     * bytes fpDiff put on disk.
     *
     * Derivation: 1.0f = 0x3F800000 and 2.0f = 0x40000000.  fpDiff
     * first splits the row into byte planes, most significant plane
     * first regardless of host or file byte order, giving the stream
     *     3F 40 | 80 00 | 00 00 | 00 00
     * and then differences that stream back to front modulo 256:
     *     3F (40-3F) (80-40) (00-80) (00-00) (00-00) (00-00) (00-00)
     *   = 3F 01 40 80 00 00 00 00. */
    MemoryTiff src;
    TIFF *w = src.open("wl");
    ASSERT_NE(w, nullptr);
    setLzwFields(w, 2, 1, 32, 1, PREDICTOR_FLOATINGPOINT, 1,
                 SAMPLEFORMAT_IEEEFP);
    float pixels[2] = {1.0f, 2.0f};
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels, 8), 8);
    TIFFClose(w);
    const std::vector<uint8_t> strip = readRawStrip0(src);
    ASSERT_FALSE(strip.empty());

    /* Re-read the same bytes as a width-8 8-bit PREDICTOR 1 image so
     * that no post-decode swap or predictor touches them. */
    MemoryTiff dst;
    buildLzwFile(dst, strip, 8, 1, 8, PREDICTOR_NONE);
    ErrorCapture capture;
    TIFF *r = dst.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(8, 0);
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), 8), 8);
    EXPECT_EQ(out, (std::vector<uint8_t>{0x3F, 0x01, 0x40, 0x80, 0x00, 0x00,
                                         0x00, 0x00}));
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Predictor, MultiStripScanlineRoundTrip)
{
    /* Differencing restarts on every row, so rows written and read one
     * at a time across several strips reconstruct exactly. */
    constexpr uint32_t kWidth = 7;
    constexpr uint32_t kLength = 5; /* 3 strips of 2, 2 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 2;

    std::vector<uint8_t> pixels(kWidth * kLength);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            pixels[y * kWidth + x] =
                static_cast<uint8_t>(y * 40 + x * x * 7 + 3);
        }
    }

    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    setLzwFields(w, kWidth, kLength, 8, 1, PREDICTOR_HORIZONTAL, kRowsPerStrip);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(TIFFWriteScanline(w, &pixels[y * kWidth], y, 0), 1) << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(r), 3u);
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint8_t> row(kWidth);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row.data(), &pixels[y * kWidth], kWidth), 0) << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Predictor, TiledHorizontalRoundTrip)
{
    /* The predictor applies per row within tiles too: the row size is
     * the tile row (TIFFTileRowSize), not the image scanline. */
    constexpr uint32_t kWidth = 20; /* two 16x16 tiles, second 4 wide */
    constexpr uint32_t kLength = 12;
    constexpr uint32_t kTileDim = 16;

    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILEWIDTH, kTileDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILELENGTH, kTileDim), 1);

    const tmsize_t tileSize = TIFFTileSize(w);
    ASSERT_EQ(tileSize, static_cast<tmsize_t>(kTileDim * kTileDim));
    std::vector<uint8_t> tile0(static_cast<size_t>(tileSize));
    std::vector<uint8_t> tile1(static_cast<size_t>(tileSize));
    for (size_t i = 0; i < tile0.size(); i++)
    {
        tile0[i] = static_cast<uint8_t>(i * 5 + (i >> 4));
        tile1[i] = static_cast<uint8_t>(0xFF - (i & 0xFF));
    }
    ASSERT_EQ(TIFFWriteTile(w, tile0.data(), 0, 0, 0, 0), tileSize);
    ASSERT_EQ(TIFFWriteTile(w, tile1.data(), kTileDim, 0, 0, 0), tileSize);
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfTiles(r), 2u);
    std::vector<uint8_t> out(static_cast<size_t>(tileSize));
    ASSERT_EQ(TIFFReadTile(r, out.data(), 0, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile0);
    ASSERT_EQ(TIFFReadTile(r, out.data(), kTileDim, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile1);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

namespace
{

/* Set up a 16x16-tiled, 2x2-subsampled YCbCr LZW image of one tile. */
void setYCbCrTileFields(TIFF *tif, uint16_t predictor)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PREDICTOR, predictor), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, 16), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, 16), 1);
}

/* Write `tile` as tile 0 of a new YCbCr file, returning the raw tile. */
std::vector<uint8_t> encodeYCbCrTile(uint16_t predictor,
                                     std::vector<uint8_t> tile)
{
    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    setYCbCrTileFields(w, predictor);
    const tmsize_t size = static_cast<tmsize_t>(tile.size());
    EXPECT_EQ(TIFFWriteEncodedTile(w, 0, tile.data(), size), size);
    TIFFClose(w);

    TIFF *r = mem.open("r");
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return {};
    }
    uint64_t *byteCounts = nullptr;
    EXPECT_EQ(TIFFGetField(r, TIFFTAG_TILEBYTECOUNTS, &byteCounts), 1);
    const tmsize_t rawSize =
        byteCounts != nullptr ? static_cast<tmsize_t>(byteCounts[0]) : 0;
    EXPECT_GT(rawSize, 0);
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    EXPECT_EQ(TIFFReadRawTile(r, 0, raw.data(), rawSize), rawSize);
    TIFFClose(r);
    return raw;
}

/* Store `raw` as tile 0 of a new YCbCr file and decode it. */
std::vector<uint8_t> decodeYCbCrTile(uint16_t predictor,
                                     std::vector<uint8_t> raw,
                                     ErrorCapture &capture)
{
    MemoryTiff mem;
    TIFF *w = mem.open("wl");
    setYCbCrTileFields(w, predictor);
    const tmsize_t rawSize = static_cast<tmsize_t>(raw.size());
    EXPECT_EQ(TIFFWriteRawTile(w, 0, raw.data(), rawSize), rawSize);
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    EXPECT_NE(r, nullptr);
    if (r == nullptr)
    {
        return {};
    }
    std::vector<uint8_t> out(static_cast<size_t>(TIFFTileSize(r)));
    const tmsize_t size = static_cast<tmsize_t>(out.size());
    EXPECT_EQ(TIFFReadEncodedTile(r, 0, out.data(), size), size);
    TIFFClose(r);
    return out;
}

} // namespace

TEST_F(Predictor, SubsampledYCbCrTileDifferencesFullWidthRows)
{
    /* Pins the on-disk layout of PREDICTOR 2 for subsampled YCbCr tiles.
     * A 16x16 tile at 2x2 subsampling holds 8 rows of 8 six-byte blocks,
     * 384 bytes.  TIFFTileRowSize() now reports 384 / 16 = 24 bytes
     * (3a2e9b89f), but the differencing row stays at the historical
     * full interleaved tile width, 16 * 3 = 48 bytes, with a stride of
     * 3 samples: the 384 bytes are differenced as 8 rows of 48, which
     * keeps files written by earlier releases decoding unchanged. */
    constexpr size_t kTileBytes = 384;
    constexpr size_t kRowBytes = 48;
    constexpr size_t kStride = 3;

    std::vector<uint8_t> pixels(kTileBytes);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 7 + (i >> 3));
    }
    std::vector<uint8_t> deltas(pixels);
    for (size_t row = 0; row < kTileBytes; row += kRowBytes)
    {
        for (size_t i = kRowBytes - 1; i >= kStride; i--)
        {
            deltas[row + i] = static_cast<uint8_t>(pixels[row + i] -
                                                   pixels[row + i - kStride]);
        }
    }

    {
        SCOPED_TRACE("encode: PREDICTOR 2 file holds 48-byte-row deltas");
        ErrorCapture capture;
        const std::vector<uint8_t> raw =
            encodeYCbCrTile(PREDICTOR_HORIZONTAL, pixels);
        ASSERT_FALSE(raw.empty());
        EXPECT_EQ(decodeYCbCrTile(PREDICTOR_NONE, raw, capture), deltas);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
    }
    {
        SCOPED_TRACE("decode: 48-byte-row deltas accumulate to the pixels");
        ErrorCapture capture;
        const std::vector<uint8_t> raw =
            encodeYCbCrTile(PREDICTOR_NONE, deltas);
        ASSERT_FALSE(raw.empty());
        EXPECT_EQ(decodeYCbCrTile(PREDICTOR_HORIZONTAL, raw, capture), pixels);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
    }
}

TEST_F(Predictor, HorizontalWith4BitSamplesIsRejected)
{
    /* PredictorSetup only accepts 8, 16, 32 and 64-bit samples for
     * horizontal differencing.  The failure surfaces at coder setup on
     * the first read, not when the directory is read. */
    const std::vector<uint8_t> strip = minimalLzwStrip();
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildLzwFile(mem, strip, 4, 1, 4, PREDICTOR_HORIZONTAL);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out[2] = {0};
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out, 2), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PredictorSetup",
                       {"Horizontal differencing", "not supported", "4-bit"}));
    TIFFClose(r);
}

TEST_F(Predictor, FloatingPointWithUnsignedSamplesIsRejected)
{
    /* With no SampleFormat tag the data is unsigned integer (format 1),
     * and PredictorSetup rejects PREDICTOR 3 on the sample format
     * before it ever looks at the bit depth. */
    const std::vector<uint8_t> strip = minimalLzwStrip();
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildLzwFile(mem, strip, 1, 1, 8, PREDICTOR_FLOATINGPOINT);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out[1] = {0};
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out, 1), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PredictorSetup",
                       {"Floating point", "not supported", "data format"}));
    TIFFClose(r);
}

TEST_F(Predictor, UnknownPredictorValueIsRejected)
{
    /* Decode side: a file declaring PREDICTOR 99 fails at coder setup. */
    const std::vector<uint8_t> strip = minimalLzwStrip();
    ASSERT_FALSE(strip.empty());

    MemoryTiff mem;
    buildLzwFile(mem, strip, 1, 1, 8, 99);
    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    uint8_t out[1] = {0};
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out, 1), -1);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "PredictorSetup",
                       {"value 99 not supported"}));
    TIFFClose(r);

    /* Encode side: PredictorVSetField stores any value without
     * validation, so TIFFSetField(PREDICTOR, 99) succeeds; the error is
     * only raised when the first write reaches PredictorSetup. */
    MemoryTiff wmem;
    ErrorCapture wcapture;
    TIFF *w = wmem.open("wl", wcapture.options());
    ASSERT_NE(w, nullptr);
    setLzwFields(w, 4, 1, 8, 1, 99, 1);
    uint8_t pixels[4] = {1, 2, 3, 4};
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, pixels, 4), -1);
    ASSERT_FALSE(wcapture.errors().empty());
    EXPECT_TRUE(isDiag(wcapture.errors()[0], "PredictorSetup",
                       {"value 99 not supported"}));
    TIFFClose(w);
}

TEST_F(Predictor, PredictorTagIsUnknownWithoutPredictorCodec)
{
    /* The Predictor field is merged into a handle's tag table by the
     * codecs that call TIFFPredictorInit().  With COMPRESSION_NONE the
     * tag does not exist, so setting it fails as an unknown tag (317)
     * rather than being refused by predictor code. */
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGEWIDTH, 4), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);

    EXPECT_EQ(TIFFSetField(w, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 0);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "TIFFSetField", {"Unknown", "317"}));

    /* Reading the tag back fails for the same reason. */
    uint16_t predictor = 0;
    EXPECT_EQ(TIFFGetField(w, TIFFTAG_PREDICTOR, &predictor), 0);
    TIFFClose(w);
}
