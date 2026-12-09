/*
 * Black-box tests of the tiffcp command-line tool (tools/tiffcp.c), run
 * as a child process through tool_runner.h.
 *
 * These tests replace the tiffcp shell scripts and their CMake twins,
 * and extend them: where the scripts checked only the exit status (plus
 * a `tiffinfo -D` walk for some), these tests additionally verify that
 * every output decodes (structurallySound), that the basic metadata
 * survives the copy, and that the decoded pixels match the source
 * (exactly for lossless paths, within a pinned tolerance for lossy
 * ones).
 *
 * Replaced scripts (Autotools) and CMake test definitions:
 *  - tiffcp-TIFFIMG-* (add_convert_tests TIFFIMG)  -> TiffcpRoundTrip
 *  - tiffcp-g3.sh, -g3-1d.sh, -g3-1d-fill.sh, -g3-2d.sh, -g3-2d-fill.sh,
 *    -g4.sh                                        -> Convert.G3*, G4
 *  - tiffcp-lzw-compat.sh                          -> Convert.NoneFromOldLzw
 *  - tiffcp-lzw-scanline-decode.sh                 ->
 * Convert.NoneSingleRowStrips
 *  - tiffcp-logluv.sh                              -> Convert.LogLuvPipeline
 *  - tiffcp-32bpp-None-jpeg.sh                     -> Convert.Jpeg32bpp
 *  - tiffcp-lzw-single-strip-jbig.sh               -> Convert.JbigFromBilevel
 *  - tiffcp float64 CMake tests                    ->
 * Convert.Float64Predictor2*
 *  - tiffcp webp_lossless CMake test               ->
 * Convert.NoneFromLosslessWebp
 *  - tiffcp testfax3_bug54_1dnoEOL CMake test      -> (golden tests, see
 *    the TiffcpGolden suite added with the pipeline tests)
 *
 * Output files follow the "<suite>_<test>_..." naming convention from
 * tiff_image_compare.h and are removed when each test ends.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <fstream>
#include <iterator>

#include <memory>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::imagesClose;
using tifftest::imagesIdentical;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolResult;

namespace
{

/* The tags whose values a plain copy must preserve. */
struct BasicTags
{
    uint32_t width = 0;
    uint32_t length = 0;
    uint16_t bitsPerSample = 0;
    uint16_t samplesPerPixel = 0;
    uint16_t photometric = 0;
    uint16_t compression = 0;
};

bool readBasicTags(const std::string &path, BasicTags &tags)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return false;
    }
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &tags.width);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &tags.length);
    (void)TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE,
                                &tags.bitsPerSample);
    (void)TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL,
                                &tags.samplesPerPixel);
    (void)TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &tags.photometric);
    (void)TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &tags.compression);
    TIFFClose(tif);
    return true;
}

/* Read a single uint16 tag; 0 when absent. */
uint16_t readTag16(const std::string &path, uint32_t tag)
{
    uint16_t value = 0;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        (void)TIFFGetFieldDefaulted(tif, tag, &value);
        TIFFClose(tif);
    }
    return value;
}

/* Read a single uint32 tag; 0 when absent. */
uint32_t readTag32(const std::string &path, uint32_t tag)
{
    uint32_t value = 0;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        (void)TIFFGetField(tif, tag, &value);
        TIFFClose(tif);
    }
    return value;
}

/* Accumulate every scanline of every directory, for files that cannot be
 * decoded to RGBA (e.g. 64-bit floating point samples).  Returns false on
 * any read failure. */
bool readScanlines(const std::string &path, std::vector<uint8_t> &data,
                   uint32_t &width, uint32_t &length)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return false;
    }
    width = 0;
    length = 0;
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length);
    tmsize_t scanline = TIFFScanlineSize(tif);
    if (scanline <= 0)
    {
        TIFFClose(tif);
        return false;
    }
    data.assign(static_cast<size_t>(scanline) * length, 0);
    for (uint32_t row = 0; row < length; row++)
    {
        if (TIFFReadScanline(tif,
                             data.data() + static_cast<size_t>(scanline) * row,
                             row) < 0)
        {
            TIFFClose(tif);
            return false;
        }
    }
    TIFFClose(tif);
    return true;
}

/* GTEST_SKIP() only returns from the function it appears in, so the
 * guard must be a macro used directly in the test body. */
#define SKIP_WITHOUT_CODEC(compression, name)                                  \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(compression))                               \
            GTEST_SKIP() << (name) << " support is not configured";            \
    } while (0)

ToolResult runTiffcp(const std::vector<std::string> &args)
{
    return runTool("tiffcp", args);
}

/* Run tiffcp and require success; on failure the captured stderr is shown. */
void runTiffcpOk(const std::vector<std::string> &args)
{
    ToolResult result = runTiffcp(args);
    ASSERT_EQ(result.exitCode, 0) << "tiffcp failed; stderr:\n"
                                  << result.errors << "\nstdout:\n"
                                  << result.output;
}

/* ------------------------- round-trip matrix ------------------------- */

enum class PixelCheck
{
    /* Decode source and output to RGBA and require identity. */
    Exact,
    /* As Exact, but allow the pinned per-channel tolerance (lossy codec
     * in the path, whose exact output varies with the codec library). */
    Tolerant,
    /* The source does not decode to RGBA; verify structure and metadata
     * only. */
    Structural,
};

struct RoundTripCase
{
    const char *image; /* file name under test/images */
    PixelCheck check;
    int tolerance;          /* for Tolerant */
    uint16_t requiredCodec; /* skip without it; 0 = none required */
};

class TiffcpRoundTrip : public testing::TestWithParam<RoundTripCase>
{
};

TEST_P(TiffcpRoundTrip, CopyPreservesPixelsAndStructure)
{
    const RoundTripCase &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.image);
    }

    const std::string source = imagePath(param.image);
    const std::string out = std::string("tool_tiffcp_roundtrip_") + param.image;

    runTiffcpOk({source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), directoryCount(source));

    BasicTags sourceTags;
    BasicTags outTags;
    ASSERT_TRUE(readBasicTags(source, sourceTags));
    ASSERT_TRUE(readBasicTags(out, outTags));
    EXPECT_EQ(outTags.width, sourceTags.width);
    EXPECT_EQ(outTags.length, sourceTags.length);
    EXPECT_EQ(outTags.bitsPerSample, sourceTags.bitsPerSample);
    EXPECT_EQ(outTags.samplesPerPixel, sourceTags.samplesPerPixel);
    EXPECT_EQ(outTags.photometric, sourceTags.photometric);
    /* A plain copy re-encodes with the source's compression scheme. */
    EXPECT_EQ(outTags.compression, sourceTags.compression);

    if (param.check != PixelCheck::Structural)
    {
        std::string error;
        std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
        ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
        std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
        ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
        if (param.check == PixelCheck::Exact)
        {
            EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));
        }
        else
        {
            EXPECT_TRUE(imagesClose(*sourceImage, *outImage, param.tolerance));
        }
    }

    (void)std::remove(out.c_str());
}

std::string roundTripName(const testing::TestParamInfo<RoundTripCase> &info)
{
    std::string name = info.param.image;
    for (char &c : name)
    {
        if (c == '.' || c == '-')
        {
            c = '_';
        }
    }
    return name;
}

/* The TIFFIMAGES list that the scripts and CMake matrices iterated. */
INSTANTIATE_TEST_SUITE_P(
    Images, TiffcpRoundTrip,
    testing::Values(
        RoundTripCase{"custom_dir_EXIF_GPS.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"logluv-3c-16b.tiff", PixelCheck::Exact, 0,
                      COMPRESSION_SGILOG},
        RoundTripCase{"minisblack-1c-16b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"minisblack-1c-8b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"minisblack-2c-8b-alpha.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"miniswhite-1c-1b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"palette-1c-1b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"palette-1c-4b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"palette-1c-8b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"rgb-3c-16b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"rgb-3c-8b.tiff", PixelCheck::Exact, 0, 0},
        RoundTripCase{"quad-lzw-compat.tiff", PixelCheck::Exact, 0,
                      COMPRESSION_LZW},
        RoundTripCase{"lzw-single-strip.tiff", PixelCheck::Exact, 0,
                      COMPRESSION_LZW},
        RoundTripCase{"testfax4.tiff", PixelCheck::Exact, 0,
                      COMPRESSION_CCITTFAX4},
        RoundTripCase{"testfax3_bug_513.tiff", PixelCheck::Exact, 0,
                      COMPRESSION_CCITTFAX3},
        RoundTripCase{"32bpp-None.tiff", PixelCheck::Exact, 0, 0},
        /* Decode + re-encode through libjpeg is lossy; 41 was the worst
         * channel difference observed with libjpeg-turbo, with headroom
         * for other libjpeg implementations. */
        RoundTripCase{"quad-tile.jpg.tiff", PixelCheck::Tolerant, 56,
                      COMPRESSION_JPEG}),
    roundTripName);

/* --------------------------- conversions ---------------------------- */

/* Convert miniswhite-1c-1b.tiff (bilevel) with the given -c option and
 * verify the output's compression tag and pixel identity. */
void convertBilevel(const char *testName, const char *codecOption,
                    uint16_t expectedCompression, uint32_t expectedG3Opts)
{
    const std::string source = imagePath("miniswhite-1c-1b.tiff");
    const std::string out = std::string("tool_tiffcp_") + testName + ".tiff";

    runTiffcpOk({"-c", codecOption, source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), expectedCompression);
    if (expectedCompression == COMPRESSION_CCITTFAX3)
    {
        EXPECT_EQ(readTag32(out, TIFFTAG_GROUP3OPTIONS), expectedG3Opts);
    }

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(out.c_str());
}

TEST(TiffcpConvert, G3Default)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    /* Plain -c g3 is 1-dimensional encoding without fill bits. */
    convertBilevel("g3_default", "g3", COMPRESSION_CCITTFAX3, 0);
}

TEST(TiffcpConvert, G31d)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertBilevel("g3_1d", "g3:1d", COMPRESSION_CCITTFAX3, 0);
}

TEST(TiffcpConvert, G31dFill)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertBilevel("g3_1d_fill", "g3:1d:fill", COMPRESSION_CCITTFAX3,
                   GROUP3OPT_FILLBITS);
}

TEST(TiffcpConvert, G32d)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertBilevel("g3_2d", "g3:2d", COMPRESSION_CCITTFAX3,
                   GROUP3OPT_2DENCODING);
}

TEST(TiffcpConvert, G32dFill)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertBilevel("g3_2d_fill", "g3:2d:fill", COMPRESSION_CCITTFAX3,
                   GROUP3OPT_2DENCODING | GROUP3OPT_FILLBITS);
}

TEST(TiffcpConvert, G4)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX4, "CCITT Group 4");
    convertBilevel("g4", "g4", COMPRESSION_CCITTFAX4, 0);
}

/* tiffcp-lzw-compat.sh: decode old-LZW data (quad-lzw-compat.tiff) to an
 * uncompressed copy. */
TEST(TiffcpConvert, NoneFromOldLzw)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    const std::string source = imagePath("quad-lzw-compat.tiff");
    const std::string out = "tool_tiffcp_none_from_old_lzw.tiff";

    runTiffcpOk({"-c", "none", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_NONE);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(out.c_str());
}

/* tiffcp-lzw-scanline-decode.sh: scanline-decode a single-strip LZW file
 * into one-row strips. */
TEST(TiffcpConvert, NoneSingleRowStrips)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    const std::string source = imagePath("lzw-single-strip.tiff");
    const std::string out = "tool_tiffcp_none_r1.tiff";

    runTiffcpOk({"-c", "none", "-r", "1", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_NONE);
    EXPECT_EQ(readTag32(out, TIFFTAG_ROWSPERSTRIP), 1u);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(out.c_str());
}

/* The float64 predictor-2 files cannot be decoded to RGBA; compare the
 * accumulated scanlines bit for bit after an lzw:2 recompression. */
void convertFloat64(const char *testName, const char *image)
{
    const std::string source = imagePath(image);
    const std::string out = std::string("tool_tiffcp_") + testName + ".tiff";

    runTiffcpOk({"-c", "lzw:2", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_LZW);
    EXPECT_EQ(readTag16(out, TIFFTAG_PREDICTOR), 2);

    std::vector<uint8_t> sourceData;
    std::vector<uint8_t> outData;
    uint32_t sourceWidth = 0, sourceLength = 0;
    uint32_t outWidth = 0, outLength = 0;
    ASSERT_TRUE(readScanlines(source, sourceData, sourceWidth, sourceLength));
    ASSERT_TRUE(readScanlines(out, outData, outWidth, outLength));
    EXPECT_EQ(outWidth, sourceWidth);
    EXPECT_EQ(outLength, sourceLength);
    EXPECT_EQ(outData, sourceData);

    (void)std::remove(out.c_str());
}

TEST(TiffcpConvert, Float64Predictor2LE)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    convertFloat64("float64_le", "test_float64_predictor2_le_lzw.tif");
}

TEST(TiffcpConvert, Float64Predictor2BE)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    convertFloat64("float64_be", "test_float64_predictor2_be_lzw.tif");
}

/* tiffcp-logluv.sh: decode SGILog to uncompressed LogLuv and re-encode it
 * as SGILog. */
TEST(TiffcpConvert, LogLuvPipeline)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_SGILOG, "SGILog");
    const std::string source = imagePath("logluv-3c-16b.tiff");
    const std::string middle = "tool_tiffcp_logluv_none.tiff";
    const std::string out = "tool_tiffcp_logluv_sgilog.tiff";

    runTiffcpOk({"-c", "none", source, middle});
    EXPECT_EQ(readTag16(middle, TIFFTAG_COMPRESSION), COMPRESSION_NONE);
    EXPECT_TRUE(structurallySound(middle));

    runTiffcpOk({"-c", "sgilog", middle, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_SGILOG);
    EXPECT_TRUE(structurallySound(out));

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(middle.c_str());
    (void)std::remove(out.c_str());
}

/* tiffcp-lzw-single-strip-jbig.sh: convert a bilevel image to JBIG. */
TEST(TiffcpConvert, JbigFromBilevel)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JBIG, "JBIG");
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    const std::string source = imagePath("lzw-single-strip.tiff");
    const std::string out = "tool_tiffcp_jbig.tiff";

    runTiffcpOk({"-c", "jbig", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_JBIG);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(out.c_str());
}

/* tiffcp-32bpp-None-jpeg.sh: JPEG-compress an uncompressed image. */
TEST(TiffcpConvert, Jpeg32bpp)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    const std::string source = imagePath("32bpp-None-jpeg.tiff");
    const std::string out = "tool_tiffcp_jpeg_32bpp.tiff";

    runTiffcpOk({"-c", "jpeg", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    /* The encode is YCbCr with 2x2 chroma subsampling and the image has
     * sharp primary-colour edges, where subsampling loses the chroma of
     * single pixels entirely: 173 was the worst channel difference
     * observed with libjpeg-turbo.  The checks above carry the
     * regression value; this bound only catches gross decode damage. */
    EXPECT_TRUE(imagesClose(*sourceImage, *outImage, 200));

    (void)std::remove(out.c_str());
}

#ifdef TIFFTEST_HAVE_JPEG16
/* 16-bit JPEG is lossless (#635), with no colour conversion: an RGB image
 * stays RGB, is not subsampled, and copies back exactly. */
TEST(TiffcpConvert, Jpeg16bppRgbIsLossless)
{
    const std::string source = "tool_tiffcp_jpeg16_in.tif";
    const std::string jpeg = "tool_tiffcp_jpeg16.tif";
    const std::string back = "tool_tiffcp_jpeg16_back.tif";
    constexpr uint32_t kWidth = 37;
    constexpr uint32_t kLength = 23;
    {
        TIFF *tif = TIFFOpen(source.c_str(), "w");
        ASSERT_NE(tif, nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 8);
        std::vector<uint16_t> row(static_cast<size_t>(kWidth) * 3);
        for (uint32_t y = 0; y < kLength; y++)
        {
            for (uint32_t i = 0; i < row.size(); i++)
            {
                row[i] =
                    static_cast<uint16_t>((i * 40503U) ^ (y * 2654435761U));
            }
            ASSERT_EQ(TIFFWriteScanline(tif, row.data(), y, 0), 1);
        }
        TIFFClose(tif);
    }

    runTiffcpOk({"-c", "jpeg", source, jpeg});
    EXPECT_EQ(readTag16(jpeg, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    EXPECT_EQ(readTag16(jpeg, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readTag16(jpeg, TIFFTAG_BITSPERSAMPLE), 16);
    runTiffcpOk({"-c", "none", jpeg, back});

    std::vector<uint8_t> expected, actual;
    uint32_t width = 0, length = 0;
    ASSERT_TRUE(readScanlines(source, expected, width, length));
    ASSERT_TRUE(readScanlines(jpeg, actual, width, length));
    EXPECT_EQ(actual, expected);
    ASSERT_TRUE(readScanlines(back, actual, width, length));
    EXPECT_EQ(actual, expected);

    (void)std::remove(source.c_str());
    (void)std::remove(jpeg.c_str());
    (void)std::remove(back.c_str());
}
#endif

/* ------------------- unconverted YCbCr (not subsampled) ----------------- */

constexpr uint32_t kYccWidth = 37;
constexpr uint32_t kYccLength = 24;
constexpr float kYccCoefficients[3] = {0.2125F, 0.7154F, 0.0721F};
constexpr float kYccRefBW8[6] = {16.0F, 235.0F, 128.0F, 240.0F, 128.0F, 240.0F};
constexpr float kYccRefBW16[6] = {4096.0F,  60160.0F, 32768.0F,
                                  61440.0F, 32768.0F, 61440.0F};

/* Write an uncompressed YCbCr image with 1x1 sampling and non-default
 * colour tags.  The samples are smooth gradients, so that lossy JPEG
 * changes them only slightly. */
void writeYCbCr(const std::string &path, uint16_t bps)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kYccWidth);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kYccLength);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 1, 1);
    TIFFSetField(tif, TIFFTAG_YCBCRCOEFFICIENTS, kYccCoefficients);
    TIFFSetField(tif, TIFFTAG_YCBCRPOSITIONING, YCBCRPOSITION_COSITED);
    TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE,
                 bps == 16 ? kYccRefBW16 : kYccRefBW8);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 8);
    const unsigned scale = bps == 16 ? 257U : 1U;
    std::vector<uint8_t> row(static_cast<size_t>(kYccWidth) * 3 * (bps / 8));
    for (uint32_t y = 0; y < kYccLength; y++)
    {
        for (uint32_t x = 0; x < kYccWidth; x++)
        {
            const unsigned v[3] = {60U + 4U * x, 100U + 2U * y, 150U - 2U * x};
            for (unsigned c = 0; c < 3; c++)
            {
                const size_t i = static_cast<size_t>(x) * 3 + c;
                if (bps == 16)
                {
                    const uint16_t v16 = static_cast<uint16_t>(v[c] * scale);
                    std::memcpy(row.data() + i * 2, &v16, sizeof(v16));
                }
                else
                {
                    row[i] = static_cast<uint8_t>(v[c]);
                }
            }
        }
        ASSERT_EQ(TIFFWriteScanline(tif, row.data(), y, 0), 1);
    }
    TIFFClose(tif);
}

/* The output describes unconverted YCbCr samples: Photometric YCbCr,
 * 1x1 sampling, and the source's colour tags. */
void expectYCbCrTags(const std::string &path, uint16_t bps)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    uint16_t photometric = 0;
    uint16_t h = 0, v = 0;
    uint16_t positioning = 0;
    float *coefficients = nullptr;
    float *refBW = nullptr;
    EXPECT_TRUE(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric));
    EXPECT_EQ(photometric, PHOTOMETRIC_YCBCR);
    EXPECT_TRUE(TIFFGetField(tif, TIFFTAG_YCBCRSUBSAMPLING, &h, &v));
    EXPECT_EQ(h, 1);
    EXPECT_EQ(v, 1);
    EXPECT_TRUE(TIFFGetField(tif, TIFFTAG_YCBCRPOSITIONING, &positioning));
    EXPECT_EQ(positioning, YCBCRPOSITION_COSITED);
    ASSERT_TRUE(TIFFGetField(tif, TIFFTAG_YCBCRCOEFFICIENTS, &coefficients));
    ASSERT_TRUE(TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &refBW));
    const float *expectedRefBW = bps == 16 ? kYccRefBW16 : kYccRefBW8;
    for (int i = 0; i < 3; i++)
    {
        EXPECT_FLOAT_EQ(coefficients[i], kYccCoefficients[i]) << i;
    }
    for (int i = 0; i < 6; i++)
    {
        EXPECT_FLOAT_EQ(refBW[i], expectedRefBW[i]) << i;
    }
    TIFFClose(tif);
}

/* Uncompressed (not JPEG) YCbCr input is copied without conversion, so it
 * must stay YCbCr rather than be labelled RGB. */
TEST(TiffcpConvert, YCbCrCopiedUnconverted)
{
    for (const uint16_t bps : {uint16_t{8}, uint16_t{16}})
    {
        for (const char *codec : {"none", "lzw"})
        {
            SCOPED_TRACE(std::to_string(bps) + "-bit -c " + codec);
            const std::string source = "tool_tiffcp_ycc_in.tif";
            const std::string out = "tool_tiffcp_ycc_out.tif";
            writeYCbCr(source, bps);
            runTiffcpOk({"-c", codec, source, out});
            expectYCbCrTags(out, bps);

            std::vector<uint8_t> expected, actual;
            uint32_t width = 0, length = 0;
            ASSERT_TRUE(readScanlines(source, expected, width, length));
            ASSERT_TRUE(readScanlines(out, actual, width, length));
            EXPECT_EQ(actual, expected);

            (void)std::remove(source.c_str());
            (void)std::remove(out.c_str());
        }
    }
}

/* 8-bit uncompressed YCbCr input to JPEG: the samples are YCbCr already,
 * so they are compressed as 1x1 YCbCr without colour conversion.  They
 * used to be treated as RGB and converted again. */
TEST(TiffcpConvert, Jpeg8bppYCbCrIsNotConvertedAgain)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    const std::string source = "tool_tiffcp_ycc8_in.tif";
    const std::string jpeg = "tool_tiffcp_ycc8.tif";
    const std::string back = "tool_tiffcp_ycc8_back.tif";
    writeYCbCr(source, 8);

    runTiffcpOk({"-c", "jpeg:95", source, jpeg});
    EXPECT_EQ(readTag16(jpeg, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    expectYCbCrTags(jpeg, 8);

    /* Read without colour conversion, the JPEG samples are close to the
     * source's YCbCr samples. */
    std::vector<uint8_t> expected, actual;
    uint32_t width = 0, length = 0;
    ASSERT_TRUE(readScanlines(source, expected, width, length));
    ASSERT_TRUE(readScanlines(jpeg, actual, width, length));
    ASSERT_EQ(actual.size(), expected.size());
    int worst = 0;
    for (size_t i = 0; i < actual.size(); i++)
    {
        worst = std::max(worst, std::abs(static_cast<int>(actual[i]) -
                                         static_cast<int>(expected[i])));
    }
    EXPECT_LE(worst, 2);

    /* 8-bit JPEG YCbCr input is converted to RGB, and labelled RGB */
    runTiffcpOk({"-c", "none", jpeg, back});
    EXPECT_EQ(readTag16(back, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    std::string error;
    std::optional<DecodedImage> jpegImage = decodeRGBA(jpeg, 0, &error);
    ASSERT_TRUE(jpegImage.has_value()) << error;
    std::optional<DecodedImage> backImage = decodeRGBA(back, 0, &error);
    ASSERT_TRUE(backImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*jpegImage, *backImage));

    (void)std::remove(source.c_str());
    (void)std::remove(jpeg.c_str());
    (void)std::remove(back.c_str());
}

#ifdef TIFFTEST_HAVE_JPEG16
/* 16-bit YCbCr through lossless JPEG and back: exact, and still YCbCr
 * with 1x1 sampling (the 2x2 default would be rejected by the encoder). */
TEST(TiffcpConvert, Jpeg16bppYCbCrIsLossless)
{
    const std::string source = "tool_tiffcp_ycc16_in.tif";
    const std::string jpeg = "tool_tiffcp_ycc16.tif";
    const std::string back = "tool_tiffcp_ycc16_back.tif";
    writeYCbCr(source, 16);

    runTiffcpOk({"-c", "jpeg", source, jpeg});
    EXPECT_EQ(readTag16(jpeg, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    expectYCbCrTags(jpeg, 16);
    runTiffcpOk({"-c", "none", jpeg, back});
    expectYCbCrTags(back, 16);

    std::vector<uint8_t> expected, actual;
    uint32_t width = 0, length = 0;
    ASSERT_TRUE(readScanlines(source, expected, width, length));
    ASSERT_TRUE(readScanlines(jpeg, actual, width, length));
    EXPECT_EQ(actual, expected);
    ASSERT_TRUE(readScanlines(back, actual, width, length));
    EXPECT_EQ(actual, expected);

    (void)std::remove(source.c_str());
    (void)std::remove(jpeg.c_str());
    (void)std::remove(back.c_str());
}
#endif

/* The JPEG r option (RGB output) cannot be honoured for YCbCr samples
 * that are copied unconverted: tiffcp rejects them instead of writing
 * YCbCr data, or YCbCr data labelled RGB. */
TEST(TiffcpConvert, JpegRgbOptionRejectsUnconvertedYCbCr)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    for (const uint16_t bps : {uint16_t{8}, uint16_t{16}})
    {
        SCOPED_TRACE(std::to_string(bps) + "-bit");
        const std::string source = "tool_tiffcp_yccr_in.tif";
        const std::string out = "tool_tiffcp_yccr_out.tif";
        writeYCbCr(source, bps);
        const ToolResult result = runTiffcp({"-c", "jpeg:r", source, out});
        EXPECT_NE(result.exitCode, 0);
        EXPECT_NE(result.errors.find("Can't convert YCbCr image to RGB"),
                  std::string::npos)
            << result.errors;
        (void)std::remove(source.c_str());
        (void)std::remove(out.c_str());
    }
}

/* 8-bit JPEG YCbCr input is converted to RGB when it is read, so the r
 * option still gives RGB JPEG output. */
TEST(TiffcpConvert, JpegRgbOptionConvertsJpegYCbCr)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    const std::string source = "tool_tiffcp_yccr8_in.tif";
    const std::string jpeg = "tool_tiffcp_yccr8.tif";
    const std::string rgb = "tool_tiffcp_yccr8_rgb.tif";
    writeYCbCr(source, 8);
    runTiffcpOk({"-c", "jpeg:95", source, jpeg});
    ASSERT_EQ(readTag16(jpeg, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_YCBCR);

    runTiffcpOk({"-c", "jpeg:r:95", jpeg, rgb});
    EXPECT_EQ(readTag16(rgb, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    EXPECT_EQ(readTag16(rgb, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    std::string error;
    std::optional<DecodedImage> jpegImage = decodeRGBA(jpeg, 0, &error);
    ASSERT_TRUE(jpegImage.has_value()) << error;
    std::optional<DecodedImage> rgbImage = decodeRGBA(rgb, 0, &error);
    ASSERT_TRUE(rgbImage.has_value()) << error;
    EXPECT_TRUE(imagesClose(*jpegImage, *rgbImage, 4));

    (void)std::remove(source.c_str());
    (void)std::remove(jpeg.c_str());
    (void)std::remove(rgb.c_str());
}

/* ------------------------ split / join pipeline ---------------------- */

/* The seven uncompressed images conjoined by tiffcp-split{,-join}.sh and
 * TiffSplitTest.cmake. */
const char *const kUncompressedImages[] = {
    "minisblack-1c-16b.tiff", "minisblack-1c-8b.tiff", "miniswhite-1c-1b.tiff",
    "palette-1c-1b.tiff",     "palette-1c-4b.tiff",    "palette-1c-8b.tiff",
    "rgb-3c-8b.tiff",
};
constexpr unsigned kUncompressedImageCount =
    sizeof(kUncompressedImages) / sizeof(kUncompressedImages[0]);

/* The name tiffsplit generates for the n-th output file (1-based), as
 * pinned by the tiffsplit suite. */
std::string splitName(const std::string &prefix, unsigned n)
{
    char number[16];
    std::snprintf(number, sizeof(number), "%07u", n);
    return prefix + number + ".tif";
}

/* Decode page `dir` of a multi-page file and require identity with the
 * single page of the named distributed image. */
void expectPageMatchesImage(const std::string &path, uint16_t dir,
                            const char *image)
{
    std::string error;
    std::optional<DecodedImage> expected =
        decodeRGBA(imagePath(image), 0, &error);
    ASSERT_TRUE(expected.has_value()) << image << ": " << error;
    std::optional<DecodedImage> page = decodeRGBA(path, dir, &error);
    ASSERT_TRUE(page.has_value())
        << path << " directory " << dir << ": " << error;
    EXPECT_TRUE(imagesIdentical(*expected, *page))
        << path << " directory " << dir << " vs " << image;
}

TEST(TiffcpSplitJoin, ConjoinSplitRejoinPreservesEveryPage)
{
    const std::string conjoined = "tool_tiffcp_sj_conjoined.tiff";
    const std::string prefix = "tool_tiffcp_sj_piece_";
    const std::string rejoined = "tool_tiffcp_sj_rejoined.tiff";

    /* Conjoin the seven images into one multi-directory file. */
    std::vector<std::string> args;
    for (const char *image : kUncompressedImages)
    {
        args.push_back(imagePath(image));
    }
    args.push_back(conjoined);
    runTiffcpOk(args);
    ASSERT_EQ(directoryCount(conjoined), kUncompressedImageCount);
    EXPECT_TRUE(structurallySound(conjoined));
    for (unsigned i = 0; i < kUncompressedImageCount; i++)
    {
        expectPageMatchesImage(conjoined, static_cast<uint16_t>(i),
                               kUncompressedImages[i]);
    }

    /* Split it into single-page files. */
    ToolResult split = runTool("tiffsplit", {conjoined, prefix});
    ASSERT_EQ(split.exitCode, 0) << split.errors;
    std::vector<std::string> pieces;
    for (unsigned i = 0; i < kUncompressedImageCount; i++)
    {
        pieces.push_back(splitName(prefix, i + 1));
        EXPECT_TRUE(structurallySound(pieces.back()));
        expectPageMatchesImage(pieces.back(), 0, kUncompressedImages[i]);
    }

    /* Rejoin the pieces and compare every page once more. */
    std::vector<std::string> joinArgs = pieces;
    joinArgs.push_back(rejoined);
    runTiffcpOk(joinArgs);
    ASSERT_EQ(directoryCount(rejoined), kUncompressedImageCount);
    for (unsigned i = 0; i < kUncompressedImageCount; i++)
    {
        expectPageMatchesImage(rejoined, static_cast<uint16_t>(i),
                               kUncompressedImages[i]);
    }

    (void)std::remove(conjoined.c_str());
    (void)std::remove(rejoined.c_str());
    for (const std::string &piece : pieces)
    {
        (void)std::remove(piece.c_str());
    }
}

/* --------------------- thumbnail pipeline (tiffcp-thumbnail.sh) ------ */

TEST(TiffcpPipeline, ThumbnailFromG3)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    const std::string source = imagePath("miniswhite-1c-1b.tiff");
    const std::string middle = "tool_tiffcp_thumb_in.tif";
    const std::string out = "tool_tiffcp_thumb_out.tif";

    runTiffcpOk({"-c", "g3:1d", source, middle});

    ToolResult result = runTool("thumbnail", {middle, out});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    /* The tool prints per-row tracing ("bpr=..., sy=...") on stdout in
     * normal operation; only the exit status is contractual. */
    EXPECT_TRUE(structurallySound(out));

    /* The main directory chain holds one reduced-resolution image of the
     * tool's default thumbnail size, with the original page attached as
     * a SubIFD. */
    EXPECT_EQ(directoryCount(out), 1u);
    TIFF *tif = TIFFOpen(out.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    uint32_t width = 0, length = 0, subfileType = 0;
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length);
    (void)TIFFGetField(tif, TIFFTAG_SUBFILETYPE, &subfileType);
    EXPECT_EQ(width, 216u);
    EXPECT_EQ(length, 274u);
    EXPECT_EQ(subfileType, static_cast<uint32_t>(FILETYPE_REDUCEDIMAGE));

    uint16_t subIfdCount = 0;
    toff_t *subIfdOffsets = nullptr;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SUBIFD, &subIfdCount, &subIfdOffsets),
              1);
    ASSERT_EQ(subIfdCount, 1);
    toff_t subIfd = subIfdOffsets[0];
    /* The SubIFD carries the original page, byte for byte. */
    ASSERT_EQ(TIFFSetSubDirectory(tif, subIfd), 1);
    uint32_t subWidth = 0, subLength = 0;
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &subWidth);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &subLength);
    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    EXPECT_EQ(subWidth, sourceImage->width);
    EXPECT_EQ(subLength, sourceImage->height);
    DecodedImage subImage;
    subImage.width = subWidth;
    subImage.height = subLength;
    subImage.pixels.resize(static_cast<size_t>(subWidth) * subLength);
    ASSERT_EQ(TIFFReadRGBAImageOriented(tif, subWidth, subLength,
                                        subImage.pixels.data(),
                                        ORIENTATION_TOPLEFT, 0),
              1);
    EXPECT_TRUE(imagesIdentical(*sourceImage, subImage));
    TIFFClose(tif);

    (void)std::remove(middle.c_str());
    (void)std::remove(out.c_str());
}

/* -------------------- golden-reference conversions ------------------- */

/* Convert and compare the decoded output against a reference file under
 * test/refs (replacing the scripts' tiffcmp invocation). */
void convertAgainstGolden(const char *testName,
                          const std::vector<std::string> &codecArgs,
                          const char *image, const char *ref)
{
    const std::string source = imagePath(image);
    const std::string out = std::string("tool_tiffcp_") + testName + ".tiff";

    std::vector<std::string> args = codecArgs;
    args.push_back(source);
    args.push_back(out);
    runTiffcpOk(args);
    EXPECT_TRUE(structurallySound(out));

    std::string error;
    std::optional<DecodedImage> expected =
        decodeRGBA(tifftest::refPath(ref), 0, &error);
    ASSERT_TRUE(expected.has_value()) << ref << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*expected, *outImage));

    (void)std::remove(out.c_str());
}

/* testfax4.sh: a CCITT Group 4 file with zero-length runs. */
TEST(TiffcpGolden, Fax4ZeroRuns)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX4, "CCITT Group 4");
    SKIP_WITHOUT_CODEC(COMPRESSION_LZW, "LZW");
    convertAgainstGolden("fax4", {"-c", "lzw"}, "testfax4.tiff",
                         "o-testfax4.tiff");
}

/* testfax3_bug_513.sh: Group 3 decoding regression (issue #513). */
TEST(TiffcpGolden, Fax3Bug513)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertAgainstGolden("fax3_bug513", {"-c", "none"}, "testfax3_bug_513.tiff",
                         "o-testfax3_bug_513.tiff");
}

/* testfax3_bug54_1dnoEOL.sh: Group 3 1-D data without EOL codes
 * (issue #54); also registered as a plain conversion in CMake. */
TEST(TiffcpGolden, Fax3Bug54NoEol)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");
    convertAgainstGolden("fax3_bug54", {"-c", "none"},
                         "testfax3_bug54_1dnoEOL.tif",
                         "o-testfax3_bug54_1dnoEOL.tiff");
}

/* testdeflatelaststripextradata.sh: a deflate file whose last strip
 * contains more data than its four rows need, recompressed to strips and
 * to tiles. */
TEST(TiffcpGolden, DeflateLastStripExtraData)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_ADOBE_DEFLATE, "Deflate");
    convertAgainstGolden("deflate_extra", {"-c", "zip"},
                         "deflate-last-strip-extra-data.tiff",
                         "o-deflate-last-strip-extra-data.tiff");
    convertAgainstGolden("deflate_extra_tiled",
                         {"-c", "zip", "-t", "-w", "256", "-l", "256"},
                         "deflate-last-strip-extra-data.tiff",
                         "o-deflate-last-strip-extra-data.tiff");
}

/* The webp_lossless CMake test: decode a lossless-WebP TIFF to an
 * uncompressed copy. */
TEST(TiffcpConvert, NoneFromLosslessWebp)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_WEBP, "WebP");
    const std::string source =
        imagePath("webp_lossless_rgba_alpha_fully_opaque.tif");
    const std::string out = "tool_tiffcp_none_from_webp.tiff";

    runTiffcpOk({"-c", "none", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_NONE);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(out.c_str());
}

/* ------------- separate-planar multi-byte copy regression ------------- */
/*
 * Ported from test/test_tiffcp_multibyte_separate.c (Doron Gal):
 * regression tests for tiffcp's separate-planar buffer paths, which
 * assumed bytes-per-sample == 1 and silently corrupted 16-bit
 * separate-planar images:
 *  - readSeparateStripsIntoBuffer()  (strips -> tiles)
 *  - writeBufferToSeparateStrips()   (tiles -> strips)
 *  - writeBufferToSeparateTiles()    (tiles -> differently sized tiles)
 * 8-bit cells are controls that passed before and after the fix.  With
 * SamplesPerPixel == 1 the separate and contiguous layouts are identical
 * and rows are copied whole, so sub-byte and 12-bit single-sample images
 * convert through the same path: covered at 1, 4 and 12 bits.
 */

constexpr uint32_t kMsWidth = 64;
constexpr uint32_t kMsHeight = 64;
constexpr uint16_t kMsSamples = 3;

/* Sample value at (sample, x, y): fits in both 8 and 16 bits. */
unsigned msPatternValue(unsigned s, uint32_t x, uint32_t y, unsigned bps)
{
    if (bps == 8)
    {
        return (s * 85 + y * 3 + x * 5) & 0xFF;
    }
    return (s + 1) * 1000 + y * kMsWidth + x;
}

/* Write a separate-planar uncompressed RGB image with the deterministic
 * pattern, as strips or 32x32 tiles. */
void msWriteReference(const std::string &path, bool tiled, unsigned bps,
                      uint32_t rowsPerStrip)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr) << path;
    const unsigned bytesPerSample = bps / 8;
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kMsWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kMsHeight), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, kMsSamples), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT), 1);
    if (tiled)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, 32), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, 32), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
    }

    for (uint16_t s = 0; s < kMsSamples; s++)
    {
        std::vector<uint8_t> plane(static_cast<size_t>(kMsWidth) * kMsHeight *
                                   bytesPerSample);
        for (uint32_t y = 0; y < kMsHeight; y++)
        {
            for (uint32_t x = 0; x < kMsWidth; x++)
            {
                unsigned v = msPatternValue(s, x, y, bps);
                uint8_t *p =
                    plane.data() +
                    (static_cast<size_t>(y) * kMsWidth + x) * bytesPerSample;
                p[0] = static_cast<uint8_t>(v & 0xFF);
                if (bytesPerSample == 2)
                {
                    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                }
            }
        }
        if (tiled)
        {
            for (uint32_t tiley = 0; tiley < kMsHeight; tiley += 32)
            {
                for (uint32_t tilex = 0; tilex < kMsWidth; tilex += 32)
                {
                    uint8_t tilebuf[32 * 32 * 2];
                    for (uint32_t ty = 0; ty < 32; ty++)
                    {
                        for (uint32_t tx = 0; tx < 32; tx++)
                        {
                            const uint8_t *src =
                                plane.data() +
                                (static_cast<size_t>(tiley + ty) * kMsWidth +
                                 tilex + tx) *
                                    bytesPerSample;
                            memcpy(tilebuf +
                                       (static_cast<size_t>(ty) * 32 + tx) *
                                           bytesPerSample,
                                   src, bytesPerSample);
                        }
                    }
                    ASSERT_GE(TIFFWriteTile(tif, tilebuf, tilex, tiley, 0, s),
                              0);
                }
            }
        }
        else
        {
            const size_t planeRowSize =
                static_cast<size_t>(kMsWidth) * bytesPerSample;
            for (uint32_t y = 0; y < kMsHeight; y++)
            {
                ASSERT_GE(
                    TIFFWriteScanline(tif,
                                      plane.data() +
                                          static_cast<size_t>(y) * planeRowSize,
                                      y, s),
                    0);
            }
        }
    }
    TIFFClose(tif);
}

/* Read back a separate-planar uncompressed image and verify every sample
 * against the deterministic pattern. */
testing::AssertionResult msCheckPattern(const std::string &path)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return testing::AssertionFailure() << "cannot open " << path;
    }
    uint32_t w = 0, h = 0;
    uint16_t bps = 0, spp = 0, planar = 0, photometric = 0;
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    (void)TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    (void)TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    (void)TIFFGetField(tif, TIFFTAG_PLANARCONFIG, &planar);
    (void)TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric);
    if (w != kMsWidth || h != kMsHeight || spp != kMsSamples ||
        planar != PLANARCONFIG_SEPARATE || (bps != 8 && bps != 16))
    {
        TIFFClose(tif);
        return testing::AssertionFailure()
               << path << ": unexpected geometry w=" << w << " h=" << h
               << " bps=" << bps << " spp=" << spp << " planar=" << planar;
    }
    /* RGB inputs must round-trip as RGB (no photometric conversion). */
    if (photometric != PHOTOMETRIC_RGB)
    {
        TIFFClose(tif);
        return testing::AssertionFailure()
               << path << ": unexpected photometric " << photometric;
    }
    const bool tiled = TIFFIsTiled(tif) != 0;
    const unsigned bytesPerSample = bps / 8u;
    std::vector<uint8_t> rowbuf(static_cast<size_t>(kMsWidth) * bytesPerSample);
    for (uint16_t s = 0; s < kMsSamples; s++)
    {
        for (uint32_t y = 0; y < kMsHeight; y++)
        {
            if (tiled)
            {
                uint32_t tw = 0, th = 0;
                (void)TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
                (void)TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
                if (tw == 0 || th == 0 || tw > kMsWidth || th > kMsHeight)
                {
                    TIFFClose(tif);
                    return testing::AssertionFailure()
                           << path << ": unexpected tile geometry " << tw << "x"
                           << th;
                }
                std::vector<uint8_t> tilebuf(static_cast<size_t>(tw) * th *
                                             bytesPerSample);
                for (uint32_t tilex = 0; tilex < kMsWidth; tilex += tw)
                {
                    const uint32_t ntx =
                        kMsWidth - tilex < tw ? kMsWidth - tilex : tw;
                    if (TIFFReadTile(tif, tilebuf.data(), tilex, y - (y % th),
                                     0, s) < 0)
                    {
                        TIFFClose(tif);
                        return testing::AssertionFailure()
                               << path << ": tile read failed at " << tilex
                               << "," << y;
                    }
                    for (uint32_t tx = 0; tx < ntx; tx++)
                    {
                        memcpy(rowbuf.data() +
                                   (static_cast<size_t>(tilex) + tx) *
                                       bytesPerSample,
                               tilebuf.data() +
                                   (static_cast<size_t>(y % th) * tw + tx) *
                                       bytesPerSample,
                               bytesPerSample);
                    }
                }
            }
            else if (TIFFReadScanline(tif, rowbuf.data(), y, s) < 0)
            {
                TIFFClose(tif);
                return testing::AssertionFailure()
                       << path << ": scanline read failed at " << y;
            }
            for (uint32_t x = 0; x < kMsWidth; x++)
            {
                const unsigned expect = msPatternValue(s, x, y, bps);
                const uint8_t *p =
                    rowbuf.data() + static_cast<size_t>(x) * bytesPerSample;
                const unsigned got =
                    bytesPerSample == 1
                        ? p[0]
                        : static_cast<unsigned>(p[0]) |
                              (static_cast<unsigned>(p[1]) << 8);
                if (got != expect)
                {
                    TIFFClose(tif);
                    return testing::AssertionFailure()
                           << path << ": pixel mismatch sample " << s
                           << " x=" << x << " y=" << y << ": got " << got
                           << " expected " << expect;
                }
            }
        }
    }
    TIFFClose(tif);
    return testing::AssertionSuccess();
}

/* Run one conversion cell: convert `in` with `args` and verify the
 * pattern survived. */
void msRunCell(const std::vector<std::string> &args, const std::string &in,
               const std::string &out)
{
    std::vector<std::string> full = args;
    full.push_back(in);
    full.push_back(out);
    runTiffcpOk(full);
    EXPECT_TRUE(msCheckPattern(out));
    (void)std::remove(out.c_str());
}

class TiffcpMultibyteSeparate : public testing::Test
{
  protected:
    void SetUp() override
    {
        /* Each test writes the reference inputs it needs and removes
         * them again; the pattern writer asserts internally. */
    }
    void writeAndCheck(const std::string &path, bool tiled, unsigned bps)
    {
        msWriteReference(path, tiled, bps, 21);
        if (!HasFatalFailure())
        {
            EXPECT_TRUE(msCheckPattern(path));
        }
    }
};

TEST_F(TiffcpMultibyteSeparate, SixteenBitStripsToTiles)
{
    /* readSeparateStripsIntoBuffer(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_strips.tif";
    writeAndCheck(in, false, 16);
    msRunCell({"-c", "none", "-t", "-w", "32", "-l", "32"}, in,
              "tool_tiffcp_ms16_out_tiles.tif");
    (void)std::remove(in.c_str());
}

TEST_F(TiffcpMultibyteSeparate, SixteenBitTilesToStrips)
{
    /* writeBufferToSeparateStrips(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_tiles.tif";
    writeAndCheck(in, true, 16);
    msRunCell({"-c", "none", "-s"}, in, "tool_tiffcp_ms16_out_strips.tif");
    (void)std::remove(in.c_str());
}

TEST_F(TiffcpMultibyteSeparate, SixteenBitTilesToResizedTiles)
{
    /* writeBufferToSeparateTiles(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_tiles2.tif";
    writeAndCheck(in, true, 16);
    msRunCell({"-c", "none", "-t", "-w", "16", "-l", "16"}, in,
              "tool_tiffcp_ms16_out_tiles16.tif");
    (void)std::remove(in.c_str());
}

TEST_F(TiffcpMultibyteSeparate, EightBitControls)
{
    /* 8-bit cells pass before and after the fix. */
    const std::string strips = "tool_tiffcp_ms8_strips.tif";
    const std::string tiles = "tool_tiffcp_ms8_tiles.tif";
    writeAndCheck(strips, false, 8);
    writeAndCheck(tiles, true, 8);
    msRunCell({"-c", "none", "-t", "-w", "32", "-l", "32"}, strips,
              "tool_tiffcp_ms8_out_tiles.tif");
    msRunCell({"-c", "none", "-s"}, tiles, "tool_tiffcp_ms8_out_strips.tif");
    msRunCell({"-c", "none", "-t", "-w", "16", "-l", "16"}, tiles,
              "tool_tiffcp_ms8_out_tiles16.tif");
    (void)std::remove(strips.c_str());
    (void)std::remove(tiles.c_str());
}

/* Single-sample images with sub-byte or 12-bit samples: with spp == 1
 * the separate and contiguous layouts are identical, so tiffcp converts
 * them with a whole-row copy whatever the bit depth.  Samples are packed
 * MSB-first within each row, as FillOrder MSB2LSB requires. */

constexpr uint32_t kSbWidth = 37;
constexpr uint32_t kSbHeight = 29;

unsigned sbPattern(uint32_t x, uint32_t y, unsigned bps)
{
    return (x * 5u + y * 3u + 1u) & ((1u << bps) - 1u);
}

void sbPackRow(uint8_t *row, uint32_t y, unsigned bps)
{
    for (uint32_t x = 0; x < kSbWidth; x++)
    {
        const unsigned v = sbPattern(x, y, bps);
        for (unsigned b = 0; b < bps; b++)
        {
            if ((v >> (bps - 1u - b)) & 1u)
            {
                const size_t pos = static_cast<size_t>(x) * bps + b;
                row[pos >> 3] |= static_cast<uint8_t>(0x80u >> (pos & 7u));
            }
        }
    }
}

void sbWriteReference(const std::string &path, unsigned bps)
{
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr) << path;
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kSbWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kSbHeight), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 5), 1);
    const tmsize_t rowsize = TIFFScanlineSize(tif);
    ASSERT_GT(rowsize, 0);
    std::vector<uint8_t> row(static_cast<size_t>(rowsize));
    for (uint32_t y = 0; y < kSbHeight; y++)
    {
        std::fill(row.begin(), row.end(), 0);
        sbPackRow(row.data(), y, bps);
        ASSERT_GE(TIFFWriteScanline(tif, row.data(), y, 0), 0);
    }
    TIFFClose(tif);
}

/* Verify a contiguous tiled single-sample output against sbPattern(). */
testing::AssertionResult sbCheckTiles(const std::string &path, unsigned bps)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return testing::AssertionFailure() << "cannot open " << path;
    }
    uint32_t w = 0, h = 0, tw = 0, th = 0;
    uint16_t fbps = 0, spp = 0;
    (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    (void)TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &fbps);
    (void)TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    (void)TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
    (void)TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
    if (w != kSbWidth || h != kSbHeight || fbps != bps || spp != 1 ||
        !TIFFIsTiled(tif) || tw == 0 || th == 0)
    {
        TIFFClose(tif);
        return testing::AssertionFailure()
               << path << ": unexpected geometry w=" << w << " h=" << h
               << " bps=" << fbps << " spp=" << spp << " tw=" << tw
               << " th=" << th;
    }
    const tmsize_t tileRowSize = TIFFTileRowSize(tif);
    const tmsize_t tileSize = TIFFTileSize(tif);
    if (tileRowSize <= 0 || tileSize <= 0)
    {
        TIFFClose(tif);
        return testing::AssertionFailure() << path << ": bad tile sizes";
    }
    std::vector<uint8_t> tilebuf(static_cast<size_t>(tileSize));
    for (uint32_t tiley = 0; tiley < h; tiley += th)
    {
        for (uint32_t tilex = 0; tilex < w; tilex += tw)
        {
            if (TIFFReadTile(tif, tilebuf.data(), tilex, tiley, 0, 0) < 0)
            {
                TIFFClose(tif);
                return testing::AssertionFailure()
                       << path << ": cannot read tile at " << tilex << ","
                       << tiley;
            }
            for (uint32_t y = tiley; y < tiley + th && y < h; y++)
            {
                const uint8_t *rowp =
                    tilebuf.data() + static_cast<size_t>(y - tiley) *
                                         static_cast<size_t>(tileRowSize);
                for (uint32_t x = tilex; x < tilex + tw && x < w; x++)
                {
                    const unsigned expect = sbPattern(x, y, bps);
                    unsigned got = 0;
                    for (unsigned b = 0; b < bps; b++)
                    {
                        const size_t pos =
                            static_cast<size_t>(x - tilex) * bps + b;
                        got = (got << 1) |
                              ((static_cast<unsigned>(rowp[pos >> 3]) >>
                                (7u - (pos & 7u))) &
                               1u);
                    }
                    if (got != expect)
                    {
                        TIFFClose(tif);
                        return testing::AssertionFailure()
                               << path << ": pixel mismatch x=" << x
                               << " y=" << y << ": got " << got << " expected "
                               << expect;
                    }
                }
            }
        }
    }
    TIFFClose(tif);
    return testing::AssertionSuccess();
}

class TiffcpSubByteSeparate : public testing::TestWithParam<unsigned>
{
};

TEST_P(TiffcpSubByteSeparate, SeparateStripsToContigTiles)
{
    const unsigned bps = GetParam();
    const std::string in =
        "tool_tiffcp_sb" + std::to_string(bps) + "_strips.tif";
    const std::string out =
        "tool_tiffcp_sb" + std::to_string(bps) + "_out_tiles.tif";
    sbWriteReference(in, bps);
    if (HasFatalFailure())
    {
        return;
    }
    runTiffcpOk(
        {"-c", "none", "-p", "contig", "-t", "-w", "16", "-l", "16", in, out});
    EXPECT_TRUE(sbCheckTiles(out, bps));
    (void)std::remove(in.c_str());
    (void)std::remove(out.c_str());
}

INSTANTIATE_TEST_SUITE_P(BitDepths, TiffcpSubByteSeparate,
                         testing::Values(1u, 4u, 12u),
                         [](const testing::TestParamInfo<unsigned> &info)
                         { return "bps" + std::to_string(info.param); });

} // namespace

/* ===================================================================== */
/* EXIF copying (issue #793): tiffcp copies the EXIF IFD of each source  */
/* directory to the output, best-effort — EXIF content that cannot be    */
/* reproduced (unknown private tags, IFD-valued links, the MakerNote, an */
/* unreadable EXIF directory) is skipped with a warning rather than      */
/* failing the whole copy.  The TiffcpExif tests cover typed values,     */
/* byte order/BigTIFF variants and precise warning checks; the           */
/* TiffcpExifChain tests port the multi-page, self-link, zero-entry and  */
/* -o SubIFD-chain cells of the retired test/test_tiffcp_exif.c, whose   */
/* hand-built little-endian fixture is kept because the SubIFD chain     */
/* needs fixed forward offsets.                                          */
/* ===================================================================== */

namespace
{
using tifftest::RawTiff;
using Handle = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

struct Layout
{
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

class TiffcpExif : public ::testing::TestWithParam<Layout>
{
  protected:
    std::string input;
    std::string output;

    void SetUp() override
    {
        input = tifftest::internal::captureName("exif-input");
        output = tifftest::internal::captureName("exif-output");
    }

    void TearDown() override
    {
        (void)std::remove(input.c_str());
        (void)std::remove(output.c_str());
    }

    RawTiff raw() const
    {
        return RawTiff(GetParam().order, GetParam().variant);
    }

    void writeImage(RawTiff &file, uint64_t exifOffset)
    {
        const uint8_t pixel = 42;
        const uint64_t offset = file.addData(&pixel, 1);
        std::vector<RawTiff::Entry> fields{
            file.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
            file.entryLong(TIFFTAG_IMAGELENGTH, {1}),
            file.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            file.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            file.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
            file.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            file.entryLong(TIFFTAG_STRIPOFFSETS,
                           {static_cast<uint32_t>(offset)}),
            file.entryLong(TIFFTAG_STRIPBYTECOUNTS, {1}),
            file.entryLong(TIFFTAG_ROWSPERSTRIP, {1})};
        if (exifOffset)
        {
            auto link = file.entryLong8(TIFFTAG_EXIFIFD, {exifOffset});
            if (GetParam().variant == RawTiff::Variant::classic)
            {
                link = file.entryLong(TIFFTAG_EXIFIFD,
                                      {static_cast<uint32_t>(exifOffset)});
                link.type = TIFF_IFD;
            }
            else
            {
                link.type = TIFF_IFD8;
            }
            fields.push_back(link);
        }
        file.addIfd(std::move(fields));
        std::ofstream stream(input, std::ios::binary);
        ASSERT_TRUE(stream);
        const auto &bytes = file.bytes();
        stream.write(reinterpret_cast<const char *>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        stream.close();
        ASSERT_TRUE(stream);
    }

    void writeExif(RawTiff &file, const std::vector<RawTiff::Entry> &fields)
    {
        RawTiff::IfdOptions opts;
        opts.linkFromPrevious = false;
        const uint64_t offset = file.addIfd(fields, opts);
        writeImage(file, offset);
    }

    tifftest::ToolResult copy()
    {
        return tifftest::runTool(tifftest::toolPath("tiffcp"),
                                 {"-c", "none", input, output});
    }

    void checkImage(TIFF *tif)
    {
        ASSERT_EQ(TIFFNumberOfDirectories(tif), 1u);
        ASSERT_EQ(TIFFSetDirectory(tif, 0), 1);
        uint8_t pixel = 0;
        ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, &pixel, 1), 1);
        EXPECT_EQ(pixel, 42);
    }

    static RawTiff::Entry version()
    {
        return RawTiff::entryRaw(EXIFTAG_EXIFVERSION, TIFF_UNDEFINED, 4,
                                 {'0', '2', '3', '1'});
    }
};

TEST_P(TiffcpExif, CopiesTypedValuesAndRewritesMainDirectoryInPlace)
{
    auto file = raw();
    auto shutter = file.entryRational(EXIFTAG_SHUTTERSPEEDVALUE,
                                      static_cast<uint32_t>(-3), 2);
    shutter.type = TIFF_SRATIONAL;
    writeExif(file,
              {version(),
               file.entryAscii(EXIFTAG_DATETIMEORIGINAL, "2026:12:02 12:34:56"),
               file.entryShort(EXIFTAG_ISOSPEEDRATINGS, {100, 200}),
               file.entryShort(EXIFTAG_EXPOSUREPROGRAM, {3}),
               file.entryLong(EXIFTAG_PIXELXDIMENSION, {1234}),
               file.entryRational(EXIFTAG_FNUMBER, 28, 10),
               file.entryRational(EXIFTAG_SUBJECTDISTANCE, 3, 2),
               std::move(shutter)});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    EXPECT_LT(TIFFCurrentDirOffset(tif.get()), exif);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    const char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_DATETIMEORIGINAL, &text), 1);
    EXPECT_STREQ(text, "2026:12:02 12:34:56");
    const uint8_t *bytes = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXIFVERSION, &bytes), 1);
    EXPECT_EQ(std::vector<uint8_t>(bytes, bytes + 4),
              (std::vector<uint8_t>{'0', '2', '3', '1'}));
    uint16_t count = 0;
    const uint16_t *iso = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_ISOSPEEDRATINGS, &count, &iso),
              1);
    ASSERT_EQ(count, 2);
    EXPECT_EQ(iso[0], 100);
    EXPECT_EQ(iso[1], 200);
    uint16_t program = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXPOSUREPROGRAM, &program), 1);
    EXPECT_EQ(program, 3);
    uint32_t width = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_PIXELXDIMENSION, &width), 1);
    EXPECT_EQ(width, 1234u);
    float fnumber = 0, speed = 0;
    float distance = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_FNUMBER, &fnumber), 1);
    EXPECT_FLOAT_EQ(fnumber, 2.8f);
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_SHUTTERSPEEDVALUE, &speed), 1);
    EXPECT_FLOAT_EQ(speed, -1.5f);
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_SUBJECTDISTANCE, &distance), 1);
    EXPECT_FLOAT_EQ(distance, 1.5f);
}

TEST_P(TiffcpExif, EscapesAndBoundsMakerNoteWarningWithoutDroppingOtherTags)
{
    auto file = raw();
    const std::vector<uint8_t> prefix{'A',  '\t', '\b', '\r', '\n', '\v',
                                      '\f', '\\', '"',  0,    31,   255};
    std::vector<uint8_t> note(140, 'A');
    std::copy(prefix.begin(), prefix.end(), note.begin());
    std::fill(note.begin() + 128, note.end(), 'Z');
    writeExif(file,
              {version(), RawTiff::entryRaw(EXIFTAG_MAKERNOTE, TIFF_UNDEFINED,
                                            note.size(), note)});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    const std::string encoded = "\"A\\t\\b\\r\\n\\v\\f\\\\\\\"\\000\\037\\377" +
                                std::string(128 - prefix.size(), 'A') + "\"";
    EXPECT_NE(
        result.errors.find("Encoded value (128 of 140 bytes): " + encoded),
        std::string::npos)
        << result.errors;
    EXPECT_EQ(result.errors.find("ZZZZ"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), EXIFTAG_EXIFVERSION);
}

TEST_P(TiffcpExif, WarnsAboutPrivateAndIfdTagsAndKeepsSupportedTags)
{
    auto file = raw();
    auto link = file.entryLong(40965, {123456});
    link.type = TIFF_IFD;
    writeExif(file, {version(), file.entryShort(65000, {77}), std::move(link)});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Not copying unknown EXIF tag 65000"),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("40965"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), EXIFTAG_EXIFVERSION);
}

TEST_P(TiffcpExif, SkipsNonExifDefaultFieldsIncludingDotRange)
{
    auto file = raw();
    writeExif(file, {version(), file.entryShort(TIFFTAG_DOTRANGE, {0, 255}),
                     RawTiff::entryRaw(TIFFTAG_DNGVERSION, TIFF_BYTE, 4,
                                       {1, 4, 0, 0})});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Not copying unknown EXIF tag 336"),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("Not copying unknown EXIF tag 50706"),
              std::string::npos)
        << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exif), 1);
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), EXIFTAG_EXIFVERSION);
}

TEST_P(TiffcpExif, CopiesImageWithoutExif)
{
    auto file = raw();
    writeImage(file, 0);
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

TEST_P(TiffcpExif, UnreadableExifDoesNotPreventImageCopy)
{
    auto file = raw();
    writeImage(file, 100000);
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Ignoring unreadable EXIF directory"),
              std::string::npos)
        << result.errors;
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

TEST_P(TiffcpExif, MakerNoteOnlyDoesNotLeaveEmptyExifOrExtraImage)
{
    auto file = raw();
    writeExif(file, {RawTiff::entryRaw(EXIFTAG_MAKERNOTE, TIFF_UNDEFINED, 4,
                                       {'A', 'B', 'C', 'D'})});
    ASSERT_FALSE(HasFatalFailure());
    const auto result = copy();
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Encoded value (4 of 4 bytes): \"ABCD\""),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("it has no copyable tags"), std::string::npos);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    checkImage(tif.get());
    uint64_t exif = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif), 0);
}

INSTANTIATE_TEST_SUITE_P(FileLayouts, TiffcpExif,
                         ::testing::Values(Layout{RawTiff::ByteOrder::little,
                                                  RawTiff::Variant::classic},
                                           Layout{RawTiff::ByteOrder::big,
                                                  RawTiff::Variant::classic},
                                           Layout{RawTiff::ByteOrder::little,
                                                  RawTiff::Variant::bigtiff}));

/* ported from test/test_tiffcp_exif.c (multi-page, self-link, zero-entry
 * and -o SubIFD-chain cells; the others are covered by TiffcpExif
 * above). */

constexpr int kExcSize = 8;
constexpr uint32_t kExcRawSize = 4096;

const char *excDatetime(int page)
{
    return page ? "2026:01:02 12:00:00" : "2026:01:01 12:00:00";
}

float excFnumber(int page) { return page ? 4.0f : 2.8f; }

float excDistance(int page) { return page ? 2.5f : 1.5f; }

uint16_t excIso(int page) { return (uint16_t)(100 + 100 * page); }

unsigned char excPixel(int page) { return (unsigned char)(0x11 * (page + 1)); }

void excWriteExifFields(TIFF *tif, int page)
{
    static const uint8_t exifVersion[4] = {'0', '2', '3', '1'};
    uint16_t iso[2] = {excIso(page), 400};
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_EXIFVERSION, exifVersion), 1);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_DATETIMEORIGINAL, excDatetime(page)),
              1);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_FNUMBER, (double)excFnumber(page)), 1);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_ISOSPEEDRATINGS, (uint16_t)2, iso), 1);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_PIXELXDIMENSION, (uint32_t)kExcSize),
              1);
    ASSERT_EQ(
        TIFFSetField(tif, EXIFTAG_SUBJECTDISTANCE, (double)excDistance(page)),
        1);
}

void excWriteImagePage(TIFF *tif, int page)
{
    unsigned char row[kExcSize];
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kExcSize);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kExcSize);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kExcSize);
    memset(row, excPixel(page), sizeof(row));
    for (uint32_t y = 0; y < kExcSize; y++)
    {
        ASSERT_GE(TIFFWriteScanline(tif, row, y, 0), 0) << "row " << y;
    }
}

/* API-written input: npages pages, each with a well-formed EXIF IFD. */
void excWriteApiInput(const std::string &path, int npages)
{
    Handle tif(TIFFOpen(path.c_str(), "w"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    for (int page = 0; page < npages; page++)
    {
        ASSERT_NO_FATAL_FAILURE(excWriteImagePage(tif.get(), page));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
    for (int page = 0; page < npages; page++)
    {
        uint64_t exifOffset = 0;
        ASSERT_EQ(TIFFCreateEXIFDirectory(tif.get()), 0);
        ASSERT_NO_FATAL_FAILURE(excWriteExifFields(tif.get(), page));
        ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &exifOffset), 1);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)page), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_EXIFIFD, exifOffset), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
}

/* The hand-built little-endian classic fixture of the retired program:
 * fixed offsets, because the SubIFD chain needs forward cross-links. */
void excPut16(uint8_t *buf, uint32_t off, uint16_t v)
{
    buf[off] = (uint8_t)(v & 0xff);
    buf[off + 1] = (uint8_t)(v >> 8);
}

void excPut32(uint8_t *buf, uint32_t off, uint32_t v)
{
    buf[off] = (uint8_t)(v & 0xff);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xff);
    buf[off + 2] = (uint8_t)((v >> 16) & 0xff);
    buf[off + 3] = (uint8_t)((v >> 24) & 0xff);
}

struct ExcRawTag
{
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    uint32_t value; /* inline value, little-endian */
};

void excRawIfd(uint8_t *buf, uint32_t off, const ExcRawTag *tags, int n,
               uint32_t next)
{
    excPut16(buf, off, (uint16_t)n);
    for (int i = 0; i < n; i++)
    {
        const uint32_t entry = off + 2 + 12 * (uint32_t)i;
        excPut16(buf, entry, tags[i].tag);
        excPut16(buf, entry + 2, tags[i].type);
        excPut32(buf, entry + 4, tags[i].count);
        excPut32(buf, entry + 8, tags[i].value);
    }
    excPut32(buf, off + 2 + 12 * (uint32_t)n, next);
}

/* A 1x1 8-bit grey image IFD; the single pixel lives at pixpos. */
void excRawImageIfd(uint8_t *buf, uint32_t off, uint32_t pixpos, uint8_t pixel,
                    uint32_t next, uint32_t exif, uint32_t subifd)
{
    ExcRawTag tags[12];
    int n = 0;
    tags[n++] = {256, 4, 1, 1};      /* ImageWidth */
    tags[n++] = {257, 4, 1, 1};      /* ImageLength */
    tags[n++] = {258, 3, 1, 8};      /* BitsPerSample */
    tags[n++] = {259, 3, 1, 1};      /* Compression */
    tags[n++] = {262, 3, 1, 1};      /* Photometric */
    tags[n++] = {273, 4, 1, pixpos}; /* StripOffsets */
    tags[n++] = {277, 3, 1, 1};      /* SamplesPerPixel */
    tags[n++] = {278, 4, 1, 1};      /* RowsPerStrip */
    tags[n++] = {279, 4, 1, 1};      /* StripByteCounts */
    tags[n++] = {284, 3, 1, 1};      /* PlanarConfig */
    if (subifd != 0)
    {
        tags[n++] = {330, 4, 1, subifd}; /* SubIFD */
    }
    if (exif != 0)
    {
        tags[n++] = {34665, 4, 1, exif}; /* ExifIFD */
    }
    buf[pixpos] = pixel;
    excRawIfd(buf, off, tags, n, next);
}

enum class ExcRawKind
{
    selfLink,
    zeroEntry,
    subChain
};

constexpr uint32_t kExcExifVersionValue = (uint32_t)'0' | ((uint32_t)'2' << 8) |
                                          ((uint32_t)'3' << 16) |
                                          ((uint32_t)'1' << 24);

void excWriteRawFixture(const std::string &path, ExcRawKind kind)
{
    uint8_t buf[kExcRawSize];
    memset(buf, 0, sizeof(buf));
    buf[0] = 'I';
    buf[1] = 'I';
    excPut16(buf, 2, 42);
    excPut32(buf, 4, 8);

    if (kind == ExcRawKind::subChain)
    {
        /* Main chain: pixels 1, 20.  SubIFD chain at 400: pixels 10, 30,
         * with an EXIF IFD on the first SubIFD image. */
        excRawImageIfd(buf, 8, 3000, 1, 600, 0, 400);
        excRawImageIfd(buf, 400, 3001, 10, 1000, 800, 0);
        excRawImageIfd(buf, 600, 3002, 20, 0, 0, 0);
        excRawImageIfd(buf, 1000, 3003, 30, 0, 0, 0);
        const ExcRawTag exif[1] = {
            {36864, 7, 4, kExcExifVersionValue}}; /* ExifVersion */
        excRawIfd(buf, 800, exif, 1, 0);
    }
    else
    {
        /* selfLink points the EXIF link back at IFD0; zeroEntry links to
         * an EXIF IFD with no entries. */
        const uint32_t exifLink = kind == ExcRawKind::selfLink ? 8 : 800;
        excRawImageIfd(buf, 8, 3000, 42, 0, exifLink, 0);
        if (kind == ExcRawKind::zeroEntry)
        {
            excRawIfd(buf, 800, nullptr, 0, 0);
        }
    }

    std::ofstream stream(path, std::ios::binary);
    ASSERT_TRUE(stream);
    stream.write(reinterpret_cast<const char *>(buf),
                 static_cast<std::streamsize>(sizeof(buf)));
    stream.close();
    ASSERT_TRUE(stream);
}

class TiffcpExifChain : public ::testing::Test
{
  protected:
    std::string input;
    std::string output;

    void SetUp() override
    {
        input = tifftest::internal::captureName("exifchain-input");
        output = tifftest::internal::captureName("exifchain-output");
    }

    void TearDown() override
    {
        (void)std::remove(input.c_str());
        (void)std::remove(output.c_str());
    }
};

/* Read the single pixel of 1x1 page `dir`, or the first pixel of an
 * kExcSize-wide page. */
void excReadPixel(const std::string &path, tdir_t dir, unsigned char *pixel)
{
    Handle tif(TIFFOpen(path.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    unsigned char row[kExcSize] = {0};
    ASSERT_EQ(TIFFSetDirectory(tif.get(), dir), 1);
    ASSERT_GE(TIFFReadScanline(tif.get(), row, 0, 0), 0);
    *pixel = row[0];
}

TEST_F(TiffcpExifChain, MultiPageExifIsCopiedPerPage)
{
    ASSERT_NO_FATAL_FAILURE(excWriteApiInput(input, 2));
    const ToolResult result =
        runTool(tifftest::toolPath("tiffcp"), {input, output});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    ASSERT_EQ(directoryCount(output), 2);
    for (int page = 0; page < 2; page++)
    {
        unsigned char pixel = 0;
        ASSERT_NO_FATAL_FAILURE(excReadPixel(output, (tdir_t)page, &pixel));
        EXPECT_EQ(pixel, excPixel(page)) << "page " << page;

        Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)page), 1);
        const uint64_t mainOffset = TIFFCurrentDirOffset(tif.get());
        uint64_t exifOffset = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exifOffset), 1)
            << "page " << page;
        /* The main IFD is written before the EXIF IFD and then rewritten
         * with the final EXIFIFD value; the rewrite must reuse its
         * reserved slot instead of orphaning a stale copy of itself. */
        EXPECT_LT(mainOffset, exifOffset) << "page " << page;
        ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exifOffset), 1)
            << "page " << page;

        const uint8_t *version = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXIFVERSION, &version), 1);
        EXPECT_EQ(memcmp(version, "0231", 4), 0) << "page " << page;
        const char *datetime = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_DATETIMEORIGINAL, &datetime),
                  1);
        EXPECT_STREQ(datetime, excDatetime(page)) << "page " << page;
        float fnumber = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_FNUMBER, &fnumber), 1);
        EXPECT_NEAR(fnumber, excFnumber(page), 0.01) << "page " << page;
        uint16_t isoCount = 0;
        uint16_t *iso = nullptr;
        ASSERT_EQ(
            TIFFGetField(tif.get(), EXIFTAG_ISOSPEEDRATINGS, &isoCount, &iso),
            1);
        ASSERT_EQ(isoCount, 2) << "page " << page;
        EXPECT_EQ(iso[0], excIso(page)) << "page " << page;
        EXPECT_EQ(iso[1], 400) << "page " << page;
        uint32_t xdim = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_PIXELXDIMENSION, &xdim), 1);
        EXPECT_EQ(xdim, (uint32_t)kExcSize) << "page " << page;
        float distance = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_SUBJECTDISTANCE, &distance),
                  1);
        EXPECT_NEAR(distance, excDistance(page), 0.01) << "page " << page;
    }
}

/* EXIF IFDs with nothing copyable: the image must be copied without an
 * EXIFIFD tag, with no empty EXIF directory and no bogus extra page. */
void excCheckNothingCopyable(const std::string &input,
                             const std::string &output)
{
    const ToolResult result =
        runTool(tifftest::toolPath("tiffcp"), {input, output});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    ASSERT_EQ(directoryCount(output), 1);
    unsigned char pixel = 0;
    ASSERT_NO_FATAL_FAILURE(excReadPixel(output, 0, &pixel));
    EXPECT_EQ(pixel, 42);
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    uint64_t exifOffset = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exifOffset), 0)
        << "output still has an EXIFIFD tag";
}

TEST_F(TiffcpExifChain, SelfLinkedExifIsSkipped)
{
    ASSERT_NO_FATAL_FAILURE(excWriteRawFixture(input, ExcRawKind::selfLink));
    ASSERT_NO_FATAL_FAILURE(excCheckNothingCopyable(input, output));
}

TEST_F(TiffcpExifChain, ZeroEntryExifIsSkipped)
{
    ASSERT_NO_FATAL_FAILURE(excWriteRawFixture(input, ExcRawKind::zeroEntry));
    ASSERT_NO_FATAL_FAILURE(excCheckNothingCopyable(input, output));
}

TEST_F(TiffcpExifChain, SubIfdChainCopyContinuesInTheChain)
{
    /* tiffcp -o into a SubIFD chain: the EXIF copy must restore the
     * input position by offset so that the copy continues in the SubIFD
     * chain, not in the main chain. */
    ASSERT_NO_FATAL_FAILURE(excWriteRawFixture(input, ExcRawKind::subChain));
    const ToolResult result =
        runTool(tifftest::toolPath("tiffcp"), {"-o", "400", input, output});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    ASSERT_EQ(directoryCount(output), 2);
    unsigned char pixel = 0;
    ASSERT_NO_FATAL_FAILURE(excReadPixel(output, 0, &pixel));
    EXPECT_EQ(pixel, 10) << "first SubIFD chain image was not copied";
    ASSERT_NO_FATAL_FAILURE(excReadPixel(output, 1, &pixel));
    EXPECT_EQ(pixel, 30) << "copy did not continue in the SubIFD chain";
    Handle tif(TIFFOpen(output.c_str(), "r"), TIFFClose);
    ASSERT_NE(tif, nullptr);
    uint64_t exifOffset = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exifOffset), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exifOffset), 1);
    const uint8_t *version = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), EXIFTAG_EXIFVERSION, &version), 1);
    EXPECT_EQ(memcmp(version, "0231", 4), 0);
}

} // namespace

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiffcp. */

namespace
{
const char *const kCliUsage = "usage: tiffcp [options] input... output";
} // namespace

TEST(TiffcpCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcp", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcpCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcp", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(TiffcpCli, UnknownOptionShowsUsageAndFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_unknown_out.tif");
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcp", {"-Q", imagePath("minisblack-1c-8b.tiff"), out}), 1,
        tifftest::Stream::Err, kCliUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcp", {"-c"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcpCli, InvalidOptionValuesShowUsageAndFail)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_invalid_out.tif");
    for (const char *option : {"-c", "-p", "-f"})
    {
        EXPECT_TRUE(tifftest::showsUsage(
            runTool("tiffcp",
                    {option, "bogus", imagePath("minisblack-1c-8b.tiff"), out}),
            1, tifftest::Stream::Err, kCliUsage))
            << option;
        EXPECT_FALSE(tifftest::fileExists(out)) << option;
    }
}

TEST(TiffcpCli, NonNumericDirectoryOffsetShowsUsage)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_offset_out.tif");
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcp",
                {"-o", "bogus", imagePath("minisblack-1c-8b.tiff"), out}),
        1, tifftest::Stream::Err, kCliUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, TrailingJunkInDirectoryOffsetShowsUsage)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_offset8x_out.tif");
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcp",
                {"-o", "8x", imagePath("minisblack-1c-8b.tiff"), out}),
        1, tifftest::Stream::Err, kCliUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, LargeDirectoryOffsetIsParsed)
{
    /* 2^32 does not fit in a 32-bit long: it must reach
     * TIFFSetSubDirectory() intact, which then fails for this file. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_offset_big_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp",
                {"-o", "0x100000000", imagePath("minisblack-1c-8b.tiff"), out}),
        1, "4294967296"));
}

TEST(TiffcpCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcp", {imagePath("minisblack-1c-8b.tiff")}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcpCli, MissingInputFailsWithoutOutput)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_missing_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {"tool_tiffcp_cli_no_such.tif", out}), 1,
        "tool_tiffcp_cli_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, MissingInputRemovesAnExistingOutputFile)
{
    /* Opening the output truncated it, so a failed run removes it rather
     * than leave an empty TIFF behind. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_existing_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(out, "old contents"));
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {"tool_tiffcp_cli_no_such.tif", out}), 1,
        "tool_tiffcp_cli_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, MissingInputKeepsAFifoOutput)
{
    /* An output that is not a regular file, such as /dev/null, is
     * never removed. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_fifo_out");
    if (!tifftest::makeFifo(out))
    {
        GTEST_SKIP() << "cannot create a FIFO";
    }
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {"tool_tiffcp_cli_no_such.tif", out}), 1,
        "tool_tiffcp_cli_no_such.tif"));
    EXPECT_TRUE(tifftest::isFifo(out));
}

TEST(TiffcpCli, AppendToNewOutputWithMissingInputCreatesNothing)
{
    /* -a with an output that did not exist: the run created it, so it
     * is removed. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_append_new_out.tif");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {"-a", "tool_tiffcp_cli_no_such.tif", out}), 1,
        "tool_tiffcp_cli_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcpCli, AppendWithMissingInputKeepsOutput)
{
    /* With -a the output is the user's existing file: a failed run must
     * leave it as it was, not remove it. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcp_cli_append_out.tif");
    {
        const ToolResult copy =
            runTool("tiffcp", {imagePath("minisblack-1c-8b.tiff"), out});
        ASSERT_EQ(copy.exitCode, 0) << copy.errors;
    }
    const auto readAll = [](const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in),
                           std::istreambuf_iterator<char>());
    };
    const std::string before = readAll(out);
    ASSERT_FALSE(before.empty());
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {"-a", "tool_tiffcp_cli_no_such.tif", out}), 1,
        "tool_tiffcp_cli_no_such.tif"));
    EXPECT_EQ(readAll(out), before);
}

TEST(TiffcpCli, NonTiffInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiffcp_cli_junk.tif");
    const std::string out = scratch.add("tool_tiffcp_cli_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(
        tifftest::failsWith(runTool("tiffcp", {junk, out}), 1, "Not a TIFF"));
}

TEST(TiffcpCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcp", {imagePath("minisblack-1c-8b.tiff"),
                           "tool_tiffcp_cli_no_such_dir/out.tif"}),
        1, "tool_tiffcp_cli_no_such_dir/out.tif"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(TiffcpCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-r", "abc"},   {"-r", "4294967296"}, {"-w", "16x"},
        {"-l", "-5"},    {"-c", "lzw:x2"},     {"-c", "zip:p9x"},
        {"-c", "zip:s"}, {"-c", "lerc:0.5x"},  {"-c", "jpeg:9o"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcp", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}
