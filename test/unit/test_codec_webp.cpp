/*
 * Black-box tests of the WebP codec (tif_webp.c) through the public API.
 *
 * These tests characterise the current behaviour before any internal
 * refactoring.  WebP is the most constrained codec in the library: it
 * accepts only 8-bit unsigned contiguous RGB or RGBA data, and segments
 * no larger than 16383 x 16383, so the rejection diagnostics are a large
 * part of the pinned surface.
 *
 * The encoder output bytes are produced by libwebp, whose exact bitstream
 * varies between versions, so unlike the suites for the codecs libtiff
 * implements itself, no encoded bytes are pinned here.  Lossless mode is
 * asserted to round-trip exactly; lossy mode is checked against an
 * empirical error bound with a generous margin.  Diagnostics are pinned
 * only for messages produced by tif_webp.c and the library core, never
 * for text generated inside libwebp.
 */

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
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
class Webp : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_WEBP))
        {
            GTEST_SKIP() << "WebP codec not configured";
        }
    }
};

// Set the fields of a width x length 8-bit RGB (spp 3) or RGBA (spp 4)
// WebP image.
void setFields(TIFF *tif, uint32_t width, uint32_t length,
               uint32_t rowsPerStrip, uint16_t samplesPerPixel = 3)
{
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_WEBP), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
    if (samplesPerPixel == 4)
    {
        const uint16_t extra[] = {EXTRASAMPLE_UNASSALPHA};
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, extra), 1);
    }
}

// Deterministic pixel data with enough variation that a lossless
// round trip is a meaningful check.
std::vector<uint8_t> patternPixels(uint32_t width, uint32_t length,
                                   uint16_t samplesPerPixel)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * length *
                                samplesPerPixel);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i * 7 + (i >> 3) * 13 + 29);
    }
    return pixels;
}

// Write `pixels` as a single-strip lossless image and return the encoded
// strip bytes, for hand-assembling reader test files around a real blob.
std::vector<uint8_t> encodeLossless(const std::vector<uint8_t> &pixels,
                                    uint32_t width, uint32_t length,
                                    uint16_t samplesPerPixel)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("wl");
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    setFields(tif, width, length, length, samplesPerPixel);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0,
                                    const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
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

// Build a one-IFD single-strip WebP file around a hand-supplied strip.
void buildWebpFile(MemoryTiff &mem, const std::vector<uint8_t> &strip,
                   uint32_t width, uint32_t length, uint16_t samplesPerPixel)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t data = raw.addData(strip.data(), strip.size());
    RawTiff::Entry bitsEntry =
        samplesPerPixel == 4
            ? raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8, 8})
            : raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8});
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {length}),
        std::move(bitsEntry),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_WEBP}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_RGB}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {samplesPerPixel}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {length}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS,
                      {static_cast<uint32_t>(strip.size())}),
    };
    if (samplesPerPixel == 4)
    {
        entries.push_back(
            raw.entryShort(TIFFTAG_EXTRASAMPLES, {EXTRASAMPLE_UNASSALPHA}));
    }
    raw.addIfd(std::move(entries));
    mem.data() = raw.bytes();
}

} // namespace

TEST_F(Webp, CodecIsRegistered)
{
    const TIFFCodec *codec = TIFFFindCODEC(COMPRESSION_WEBP);
    ASSERT_NE(codec, nullptr);
    EXPECT_STREQ(codec->name, "WEBP");
}

TEST_F(Webp, DefaultTagValuesAndMaxRatioArePinned)
{
    MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 8, 8);

    int value = -1;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LEVEL, &value), 1);
    EXPECT_EQ(value, 75); /* default quality */
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LOSSLESS, &value), 1);
    EXPECT_EQ(value, 0); /* lossy by default */
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LOSSLESS_EXACT, &value), 1);
    EXPECT_EQ(value, 1); /* exact mode on (effective only when lossless) */

    /* The anti-decompression-bomb heuristic assumes lossless rates. */
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 78146u);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 4), 1);
    EXPECT_EQ(TIFFGetMaxCompressionRatio(tif), 104194u);
    TIFFClose(tif);
}

TEST_F(Webp, LevelAndLosslessTagBehaviour)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *tif = mem.open("w", capture.options());
    ASSERT_NE(tif, nullptr);
    setFields(tif, 8, 8, 8);

    int value = -1;
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LEVEL, 50), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LEVEL, &value), 1);
    EXPECT_EQ(value, 50);

    /* Enabling and disabling lossless leaves the level alone (#1025);
     * the encoder uses quality 100 while lossless is enabled. */
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LEVEL, &value), 1);
    EXPECT_EQ(value, 50);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LOSSLESS, &value), 1);
    EXPECT_EQ(value, 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 0), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LEVEL, &value), 1);
    EXPECT_EQ(value, 50);

    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS_EXACT, 0), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LOSSLESS_EXACT, &value), 1);
    EXPECT_EQ(value, 0);

    /* An out-of-range level only warns; the set succeeds and the
     * out-of-range value is stored as given. */
    EXPECT_TRUE(capture.warnings().empty());
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LEVEL, 101), 1);
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "TWebPVSetField",
                       {"WEBP_LEVEL should be between 1 and 100"}));
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_WEBP_LEVEL, &value), 1);
    EXPECT_EQ(value, 101);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LEVEL, 0), 1);
    EXPECT_EQ(capture.warnings().size(), 2u);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

TEST_F(Webp, LosslessDoesNotChangeTheLevelUsedForLossyWrites)
{
    /* Regression test for #1025: WEBP_LOSSLESS used to overwrite
     * WEBP_LEVEL with 100, so a lossy write after switching lossless on
     * and off again used quality 100 instead of the level that was set.
     * Lossless writes use quality 100 whatever the order of the tags. */
    constexpr uint32_t kWidth = 32;
    constexpr uint32_t kLength = 32;
    const std::vector<uint8_t> pixels = patternPixels(kWidth, kLength, 3);

    enum class Step
    {
        level10,
        level50,
        lossless,
        lossy,
    };
    auto encode = [&](std::initializer_list<Step> steps)
    {
        MemoryTiff mem;
        TIFF *w = mem.open("w");
        EXPECT_NE(w, nullptr);
        if (w == nullptr)
        {
            return std::vector<uint8_t>();
        }
        setFields(w, kWidth, kLength, kLength);
        for (Step step : steps)
        {
            switch (step)
            {
                case Step::level10:
                    EXPECT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LEVEL, 10), 1);
                    break;
                case Step::level50:
                    EXPECT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LEVEL, 50), 1);
                    break;
                case Step::lossless:
                    EXPECT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
                    break;
                case Step::lossy:
                    EXPECT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 0), 1);
                    break;
            }
        }
        EXPECT_EQ(TIFFWriteEncodedStrip(w, 0,
                                        const_cast<uint8_t *>(pixels.data()),
                                        static_cast<tmsize_t>(pixels.size())),
                  static_cast<tmsize_t>(pixels.size()));
        TIFFClose(w);

        TIFF *r = mem.open("r");
        EXPECT_NE(r, nullptr);
        if (r == nullptr)
        {
            return std::vector<uint8_t>();
        }
        const tmsize_t rawSize = TIFFRawStripSize(r, 0);
        std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
        EXPECT_EQ(TIFFReadRawStrip(r, 0, raw.data(), rawSize), rawSize);
        TIFFClose(r);
        return raw;
    };

    const std::vector<uint8_t> lossy50 = encode({Step::level50});
    const std::vector<uint8_t> lossy75 = encode({});
    ASSERT_FALSE(lossy50.empty());
    ASSERT_NE(lossy50, lossy75); /* the level matters for this image */
    EXPECT_EQ(encode({Step::level50, Step::lossless, Step::lossy}), lossy50);

    const std::vector<uint8_t> lossless = encode({Step::lossless});
    EXPECT_EQ(encode({Step::level10, Step::lossless}), lossless);
    EXPECT_EQ(encode({Step::lossless, Step::level10}), lossless);
}

/*
 * WebP accepts only 8-bit unsigned contiguous RGB or RGBA data; anything
 * else is rejected when encoding is set up, at the first write.
 */
TEST_F(Webp, EncoderRejectsUnsupportedFormats)
{
    struct Rejection
    {
        const char *name;
        uint16_t samplesPerPixel;
        uint16_t bitsPerSample;
        uint16_t planarConfig;
        uint16_t sampleFormat;
        const char *phrase;
    };
    const std::vector<Rejection> cases = {
        {"greyscale", 1, 8, PLANARCONFIG_CONTIG, SAMPLEFORMAT_UINT,
         "doesn't support 1 bands"},
        {"two samples", 2, 8, PLANARCONFIG_CONTIG, SAMPLEFORMAT_UINT,
         "doesn't support 2 bands"},
        {"16-bit RGB", 3, 16, PLANARCONFIG_CONTIG, SAMPLEFORMAT_UINT,
         "requires 8 bit unsigned data"},
        {"signed RGB", 3, 8, PLANARCONFIG_CONTIG, SAMPLEFORMAT_INT,
         "requires 8 bit unsigned data"},
        {"separate planes", 3, 8, PLANARCONFIG_SEPARATE, SAMPLEFORMAT_UINT,
         "stored contiguously"},
    };

    for (const Rejection &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *tif = mem.open("w", capture.options());
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, c.bitsPerSample), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c.samplesPerPixel),
                  1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                               c.samplesPerPixel >= 3 ? PHOTOMETRIC_RGB
                                                      : PHOTOMETRIC_MINISBLACK),
                  1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, c.planarConfig), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, c.sampleFormat), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_WEBP), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1), 1);

        std::vector<uint8_t> pixels(4 * 4 * 2, 0x55);
        EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0, pixels.data(),
                                        static_cast<tmsize_t>(pixels.size())),
                  static_cast<tmsize_t>(-1));
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(
            isDiag(capture.errors()[0], "TWebPSetupEncode", {c.phrase}));
        TIFFClose(tif);
    }
}

TEST_F(Webp, OversizedStripOrTileIsRejectedAtWrite)
{
    /* The WebP format caps each compressed segment at 16383 x 16383.
     * The declaration alone triggers the error, before any data is
     * consumed, so an oversized width and an oversized strip height are
     * both rejected cheaply at the first write. */
    struct Oversized
    {
        const char *name;
        uint32_t width;
        uint32_t length;
        uint32_t rowsPerStrip;
    };
    const std::vector<Oversized> cases = {
        {"width 16384", 16384, 1, 1},
        {"strip height 16384", 8, 16384, 16384},
    };

    for (const Oversized &c : cases)
    {
        SCOPED_TRACE(c.name);
        MemoryTiff mem;
        ErrorCapture capture;
        TIFF *tif = mem.open("w", capture.options());
        ASSERT_NE(tif, nullptr);
        setFields(tif, c.width, c.length, c.rowsPerStrip);

        uint8_t pixel[3] = {1, 2, 3};
        EXPECT_EQ(TIFFWriteEncodedStrip(tif, 0, pixel, 3),
                  static_cast<tmsize_t>(-1));
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "TWebPPreEncode",
                           {"maximum image dimensions", "16383"}));
        TIFFClose(tif);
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

class WebpFormat : public ::testing::TestWithParam<Format>
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_WEBP))
        {
            GTEST_SKIP() << "WebP codec not configured";
        }
    }
};

} // namespace

INSTANTIATE_TEST_SUITE_P(Formats, WebpFormat,
                         ::testing::Values(Format{"ClassicLE", "wl"},
                                           Format{"ClassicBE", "wb"},
                                           Format{"BigTiffLE", "w8l"},
                                           Format{"BigTiffBE", "w8b"}),
                         [](const ::testing::TestParamInfo<Format> &info)
                         { return std::string(info.param.name); });

TEST_P(WebpFormat, LosslessMultiStripRoundTripIsExact)
{
    /* Lossless WebP must reproduce the input exactly, through scanline
     * writes and reads, across a multi-strip layout whose final strip is
     * a partial one, in every container format. */
    constexpr uint32_t kWidth = 21;
    constexpr uint32_t kLength = 9; /* 3 strips of 4, 4 and 1 rows */
    constexpr uint32_t kRowsPerStrip = 4;
    const std::vector<uint8_t> pixels = patternPixels(kWidth, kLength, 3);

    MemoryTiff mem;
    TIFF *w = mem.open(GetParam().mode);
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kRowsPerStrip);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    for (uint32_t y = 0; y < kLength; y++)
    {
        ASSERT_EQ(
            TIFFWriteScanline(w,
                              const_cast<uint8_t *>(
                                  &pixels[static_cast<size_t>(y) * kWidth * 3]),
                              y, 0),
            1)
            << y;
    }
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfStrips(r), 3u);
    for (uint32_t y = 0; y < kLength; y++)
    {
        std::vector<uint8_t> row(static_cast<size_t>(kWidth) * 3);
        ASSERT_EQ(TIFFReadScanline(r, row.data(), y, 0), 1) << y;
        EXPECT_EQ(std::memcmp(row.data(),
                              &pixels[static_cast<size_t>(y) * kWidth * 3],
                              row.size()),
                  0)
            << y;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Webp, LosslessRgbaPreservesAlphaExactly)
{
    /* Lossless RGBA, with the default exact mode, preserves the alpha
     * channel and the RGB values under fully transparent pixels. */
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 8;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength * 4);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            uint8_t *px = &pixels[(static_cast<size_t>(y) * kWidth + x) * 4];
            px[0] = static_cast<uint8_t>(x * 16 + 7);
            px[1] = static_cast<uint8_t>(y * 32 + 3);
            px[2] = static_cast<uint8_t>(x * y);
            /* Alpha sweeps 0..255; column 0 is fully transparent with
             * non-zero RGB underneath. */
            px[3] = static_cast<uint8_t>(x == 0 ? 0 : x * 17);
        }
    }

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength, 4);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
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

TEST_F(Webp, LosslessTiledRoundTripWithPartialEdgeTile)
{
    /* 20x12 image with 16x16 tiles: the right tile is only 4 pixels
     * wide and both are short.  The caller supplies and gets back whole
     * padded tile buffers, which lossless WebP reproduces exactly,
     * padding included. */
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
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_COMPRESSION, COMPRESSION_WEBP), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILEWIDTH, kTileDim), 1);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_TILELENGTH, kTileDim), 1);

    const tmsize_t tileSize = TIFFTileSize(w);
    ASSERT_EQ(tileSize, static_cast<tmsize_t>(kTileDim * kTileDim * 3));
    std::vector<uint8_t> tile0(static_cast<size_t>(tileSize));
    std::vector<uint8_t> tile1(static_cast<size_t>(tileSize));
    for (size_t i = 0; i < tile0.size(); i++)
    {
        tile0[i] = static_cast<uint8_t>(i * 3 + 1);
        tile1[i] = static_cast<uint8_t>(0x80 | (i & 0x7F));
    }
    ASSERT_EQ(TIFFWriteTile(w, tile0.data(), 0, 0, 0, 0), tileSize);
    ASSERT_EQ(TIFFWriteTile(w, tile1.data(), kTileDim, 0, 0, 0), tileSize);
    TIFFClose(w);

    TIFF *r = mem.open("r");
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(TIFFNumberOfTiles(r), 2u);
    std::vector<uint8_t> out(static_cast<size_t>(tileSize));
    ASSERT_EQ(TIFFReadTile(r, out.data(), 0, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile0);
    ASSERT_EQ(TIFFReadTile(r, out.data(), kTileDim, 0, 0, 0), tileSize);
    EXPECT_EQ(out, tile1);
    TIFFClose(r);
}

TEST_F(Webp, LossyRoundTripIsCloseAndLossyAlphaIsExact)
{
    /* Default (lossy, quality 75) compression of a smooth gradient.  The
     * encoded bytes and the exact decoded values depend on the libwebp
     * version, so the check is an empirical error bound: the worst
     * per-sample error observed on this ramp was 16 (libwebp 1.6.0), and
     * the bound leaves a 3x margin for other versions.  Alpha is
     * asserted exact: libwebp's default lossy settings compress the
     * alpha plane losslessly. */
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kLength = 16;
    constexpr int kTolerance = 48;
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kLength * 4);
    for (uint32_t y = 0; y < kLength; y++)
    {
        for (uint32_t x = 0; x < kWidth; x++)
        {
            uint8_t *px = &pixels[(static_cast<size_t>(y) * kWidth + x) * 4];
            px[0] = static_cast<uint8_t>(x * 3);
            px[1] = static_cast<uint8_t>(y * 8 + 32);
            px[2] = static_cast<uint8_t>(128 + x - y);
            px[3] = static_cast<uint8_t>(192 + y * 4);
        }
    }

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength, 4);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, pixels.data(),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    std::vector<uint8_t> out(pixels.size());
    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    int maxColourDiff = 0;
    int maxAlphaDiff = 0;
    for (size_t i = 0; i < pixels.size(); i++)
    {
        const int diff =
            std::abs(static_cast<int>(pixels[i]) - static_cast<int>(out[i]));
        if (i % 4 == 3)
        {
            maxAlphaDiff = std::max(maxAlphaDiff, diff);
        }
        else
        {
            maxColourDiff = std::max(maxColourDiff, diff);
        }
    }
    EXPECT_LE(maxColourDiff, kTolerance);
    EXPECT_GT(maxColourDiff, 0); /* it really is lossy */
    EXPECT_EQ(maxAlphaDiff, 0);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(r);
}

TEST_F(Webp, GarbageStreamFailsAndZeroFills)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    std::vector<uint8_t> garbage(64);
    for (size_t i = 0; i < garbage.size(); i++)
    {
        garbage[i] = static_cast<uint8_t>(0xA5 ^ (i * 31));
    }

    MemoryTiff mem;
    buildWebpFile(mem, garbage, kWidth, kLength, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kWidth) * kLength * 3, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0); /* undecoded output is zeroed, not stale */
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(
        isDiag(capture.errors()[0], "TWebPDecode", {"WebPGetInfo", "failed"}));
    TIFFClose(tif);
}

TEST_F(Webp, ScanlineAfterDecodeErrorReportsPreviousError)
{
    /* After a decode error, later scanlines of the same strip are refused
     * with a "previous error" diagnostic from the WebP decoder, not one
     * that names the Deflate decoder (#1025). */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    std::vector<uint8_t> garbage(64);
    for (size_t i = 0; i < garbage.size(); i++)
    {
        garbage[i] = static_cast<uint8_t>(0xA5 ^ (i * 31));
    }

    MemoryTiff mem;
    buildWebpFile(mem, garbage, kWidth, kLength, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> row(static_cast<size_t>(kWidth) * 3, 0xAA);
    EXPECT_EQ(TIFFReadScanline(tif, row.data(), 0, 0), -1);
    const size_t errorsAfterFirst = capture.errors().size();
    ASSERT_GT(errorsAfterFirst, 0u);

    EXPECT_EQ(TIFFReadScanline(tif, row.data(), 1, 0), -1);
    ASSERT_GT(capture.errors().size(), errorsAfterFirst);
    EXPECT_TRUE(isDiag(capture.errors()[errorsAfterFirst], "TWebPDecode",
                       {"Scanline", "cannot be read due to previous error"}));
    EXPECT_FALSE(capture.errorsContain("ZIPDecode"));
    TIFFClose(tif);
}

TEST_F(Webp, BlobDimensionMismatchIsRejected)
{
    /* A valid 8x8 WebP blob in a file declaring a 12x8 strip: libtiff
     * verifies the blob dimensions against the declared segment before
     * decoding. */
    const std::vector<uint8_t> pixels = patternPixels(8, 8, 3);
    const std::vector<uint8_t> blob = encodeLossless(pixels, 8, 8, 3);
    ASSERT_FALSE(blob.empty());

    MemoryTiff mem;
    buildWebpFile(mem, blob, 12, 8, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(12 * 8 * 3, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TWebPDecode",
                       {"blob dimension is 8x8", "Expected 12x8"}));
    TIFFClose(tif);
}

TEST_F(Webp, BlobWithAlphaInRgbFileIsRejected)
{
    /* A 4-band RGBA blob in a file declaring 3 samples per pixel is
     * rejected by the band-count check. */
    constexpr uint32_t kDim = 8;
    std::vector<uint8_t> pixels(static_cast<size_t>(kDim) * kDim * 4);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        pixels[i] = static_cast<uint8_t>(i % 4 == 3 ? (i / 4) * 5 : i * 11);
    }
    const std::vector<uint8_t> blob = encodeLossless(pixels, kDim, kDim, 4);
    ASSERT_FALSE(blob.empty());

    MemoryTiff mem;
    buildWebpFile(mem, blob, kDim, kDim, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim * 3, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TWebPDecode",
                       {"band count is 4", "Expected 3"}));
    TIFFClose(tif);
}

TEST_F(Webp, RgbBlobInRgbaFileReadsOpaqueAlpha)
{
    /* The converse mismatch is accepted deliberately: a 3-band blob in
     * a 4-sample file decodes with a fully opaque alpha channel (the
     * writer omits the alpha plane when it is entirely opaque). */
    constexpr uint32_t kDim = 8;
    const std::vector<uint8_t> rgb = patternPixels(kDim, kDim, 3);
    const std::vector<uint8_t> blob = encodeLossless(rgb, kDim, kDim, 3);
    ASSERT_FALSE(blob.empty());

    MemoryTiff mem;
    buildWebpFile(mem, blob, kDim, kDim, 4);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(static_cast<size_t>(kDim) * kDim * 4, 0xAA);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    for (size_t px = 0; px < static_cast<size_t>(kDim) * kDim; px++)
    {
        EXPECT_EQ(out[px * 4 + 0], rgb[px * 3 + 0]) << px;
        EXPECT_EQ(out[px * 4 + 1], rgb[px * 3 + 1]) << px;
        EXPECT_EQ(out[px * 4 + 2], rgb[px * 3 + 2]) << px;
        EXPECT_EQ(out[px * 4 + 3], 255) << px;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_F(Webp, TruncatedStreamFailsAndZeroFills)
{
    const std::vector<uint8_t> pixels = patternPixels(16, 16, 3);
    std::vector<uint8_t> blob = encodeLossless(pixels, 16, 16, 3);
    ASSERT_GT(blob.size(), 64u); /* room to truncate past the header */
    blob.resize(blob.size() / 2);

    MemoryTiff mem;
    buildWebpFile(mem, blob, 16, 16, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(16 * 16 * 3, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    for (uint8_t byte : out)
    {
        EXPECT_EQ(byte, 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TWebPDecode",
                       {"Unable to decode WebP data"}));
    TIFFClose(tif);
}

TEST_F(Webp, ZeroByteCountStripFailsCleanly)
{
    MemoryTiff mem;
    buildWebpFile(mem, {}, 8, 4, 3);
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> out(8 * 4 * 3, 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(-1));
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(capture.errorsContain("Invalid strip byte count"));
    TIFFClose(tif);
}

TEST_F(Webp, FractionalScanlineReadFailsButIsRecoverable)
{
    /* A read whose size is not a whole number of rows is refused with a
     * zero-filled buffer, but does not poison the strip: a following
     * well-formed read of the same strip succeeds. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 4;
    const std::vector<uint8_t> pixels = patternPixels(kWidth, kLength, 3);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    const tmsize_t fractional = static_cast<tmsize_t>(pixels.size()) - 1;
    std::vector<uint8_t> out(pixels.size(), 0xAA);
    EXPECT_EQ(TIFFReadEncodedStrip(r, 0, out.data(), fractional),
              static_cast<tmsize_t>(-1));
    for (tmsize_t i = 0; i < fractional; i++)
    {
        EXPECT_EQ(out[static_cast<size_t>(i)], 0);
    }
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TWebPDecode",
                       {"Fractional scanlines cannot be read"}));

    ASSERT_EQ(TIFFReadEncodedStrip(r, 0, out.data(),
                                   static_cast<tmsize_t>(out.size())),
              static_cast<tmsize_t>(out.size()));
    EXPECT_EQ(out, pixels);
    TIFFClose(r);
}

TEST_F(Webp, WriteFaultFailsEncodedStrip)
{
    /* The compressed blob is written to the file when the strip is
     * flushed at the end of encoding; an I/O fault there fails the
     * write with the codec's flush diagnostic.  After clearing the
     * fault the same handle can write the strip again and the file
     * round-trips. */
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels = patternPixels(kWidth, kLength, 3);

    MemoryTiff mem;
    ErrorCapture capture;
    TIFF *w = mem.open("w", capture.options());
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);

    mem.failWritesAfter(0);
    EXPECT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(-1));
    EXPECT_TRUE(capture.errorsContain("Error flushing TIFF WebP encoder"));

    mem.resetFaults();
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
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

TEST_F(Webp, ReadFaultFailsEncodedStripRead)
{
    constexpr uint32_t kWidth = 8;
    constexpr uint32_t kLength = 2;
    const std::vector<uint8_t> pixels = patternPixels(kWidth, kLength, 3);

    MemoryTiff mem;
    TIFF *w = mem.open("w");
    ASSERT_NE(w, nullptr);
    setFields(w, kWidth, kLength, kLength);
    ASSERT_EQ(TIFFSetField(w, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(w, 0, const_cast<uint8_t *>(pixels.data()),
                                    static_cast<tmsize_t>(pixels.size())),
              static_cast<tmsize_t>(pixels.size()));
    TIFFClose(w);

    ErrorCapture capture;
    TIFF *r = mem.open("r", capture.options());
    ASSERT_NE(r, nullptr);
    mem.failReadsAfter(0); /* fail fetching the strip data */
    std::vector<uint8_t> out(pixels.size());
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

/* ===================================================================== */
/* Ported plain-C WebP programs (gtest consolidation batch 5).           */
/* ===================================================================== */

namespace
{

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* The 4x3 lossless RGB layout of the ported test_webp_separate.c. */
void setWebpSeparateFields(TIFF *tif, uint16_t planar)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, planar), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_WEBP), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 3), 1);
}

/* Whether any error since `mark` is the TWebPSetupEncode contiguity
 * refusal. */
bool hasSetupEncodeContigError(ErrorCapture &cap, size_t mark)
{
    for (size_t i = mark; i < cap.errors().size(); i++)
    {
        if (isDiag(cap.errors()[i], "TWebPSetupEncode",
                   {"requires data to be stored contiguously"}))
        {
            return true;
        }
    }
    return false;
}

bool hasNotInitializedError(ErrorCapture &cap, size_t mark)
{
    for (size_t i = mark; i < cap.errors().size(); i++)
    {
        if (cap.errors()[i].find("not initialized for encoding") !=
            std::string::npos)
        {
            return true;
        }
    }
    return false;
}

} // namespace

/* ported from test/test_webp_separate.c
 *
 * The WebP encoder refuses PlanarConfig=Separate, for a new file and when
 * rewriting a strip of an existing separate-plane file opened "r+" (which
 * the reader reports but still decodes).  The rewrite refusal must come
 * from TWebPSetupEncode, propagated by TWebPPreEncode, not from the
 * encoder's later state check. */
TEST_F(Webp, SeparatePlanesAreRefusedByTheEncoder)
{
    unsigned char pixels[36] = {0};

    /* A new separate-plane file. */
    MemoryTiff memSep;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(memSep.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setWebpSeparateFields(tif.get(), PLANARCONFIG_SEPARATE));
        const size_t mark = cap.errors().size();
        EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, pixels, 12), -1)
            << "writing separate-plane WebP data was accepted";
        EXPECT_TRUE(hasSetupEncodeContigError(cap, mark))
            << "TWebPSetupEncode did not refuse separate-plane data";
    }

    /* A contiguous file, which can be read and written back. */
    MemoryTiff memContig;
    {
        TiffPtr tif = adopt(memContig.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setWebpSeparateFields(tif.get(), PLANARCONFIG_CONTIG));
        ASSERT_NE(TIFFWriteEncodedStrip(tif.get(), 0, pixels, sizeof(pixels)),
                  -1);
    }
    {
        unsigned char buf[36];
        TiffPtr tif = adopt(memContig.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf, sizeof(buf)),
                  (tmsize_t)sizeof(buf));
        EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf, sizeof(buf)),
                  (tmsize_t)sizeof(buf))
            << "rewriting a contiguous strip failed";
    }

    /* An existing separate-plane file, made by storing the 4x3 RGB WebP
     * blob of the contiguous file as the strip of each plane, as older
     * encoder versions did. */
    unsigned char blob[4096];
    tmsize_t blobSize;
    {
        TiffPtr tif = adopt(memContig.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        blobSize = TIFFReadRawStrip(tif.get(), 0, blob, sizeof(blob));
        ASSERT_GT(blobSize, 0);
        ASSERT_NE(blobSize, (tmsize_t)sizeof(blob));
    }
    {
        TiffPtr tif = adopt(memSep.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            setWebpSeparateFields(tif.get(), PLANARCONFIG_SEPARATE));
        for (uint16_t s = 0; s < 3; s++)
        {
            ASSERT_EQ(TIFFWriteRawStrip(tif.get(), s, blob, blobSize), blobSize)
                << "writing raw strip " << s;
        }
    }
    {
        unsigned char buf[36];
        const size_t mark = cap.errors().size();
        TiffPtr tif = adopt(memSep.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, buf, sizeof(buf)), 12);
        EXPECT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, buf, 12), -1)
            << "rewriting a separate-plane strip was accepted";
        EXPECT_TRUE(hasSetupEncodeContigError(cap, mark))
            << "TWebPSetupEncode did not refuse the rewrite";
        EXPECT_FALSE(hasNotInitializedError(cap, mark))
            << "the rewrite reached the encoder without a successful "
               "setup";
    }
}

/* ported from test/test_webp_write.c
 *
 * A WebP strip of which only some rows were written must not contain
 * uninitialized memory: the unwritten rows read back as zero. */
TEST_F(Webp, PartiallyWrittenStripReadsBackZeroFilled)
{
    constexpr int kW = 64;
    constexpr int kRps = 16;
    constexpr int kLen = 2 * kRps;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kLen), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kRps), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_WEBP), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_WEBP_LOSSLESS, 1), 1);

        /* The whole first strip with a non-zero pattern, then only the
         * first row of the second strip. */
        unsigned char row[kW * 3];
        memset(row, 0xAB, sizeof(row));
        for (uint32_t i = 0; i < kRps; i++)
        {
            ASSERT_GE(TIFFWriteScanline(t, row, i, 0), 0) << "row " << i;
        }
        memset(row, 0x11, sizeof(row));
        ASSERT_GE(TIFFWriteScanline(t, row, kRps, 0), 0);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const tmsize_t size = TIFFStripSize(tif.get());
    std::vector<unsigned char> buf((size_t)size);
    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 1, buf.data(), size), size);
    constexpr tmsize_t kRowSize = kW * 3;
    for (tmsize_t i = 0; i < kRowSize; i++)
    {
        ASSERT_EQ(buf[(size_t)i], 0x11)
            << "the written row does not round-trip at byte " << i;
    }
    for (tmsize_t i = kRowSize; i < size; i++)
    {
        ASSERT_EQ(buf[(size_t)i], 0)
            << "the unwritten part of the strip is not zero at byte " << i;
    }
}
