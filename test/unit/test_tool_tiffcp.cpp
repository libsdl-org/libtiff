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

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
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
        return false;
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
        return false;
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
            GTEST_SKIP() << name << " support is not configured";              \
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
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.image);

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
            EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));
        else
            EXPECT_TRUE(imagesClose(*sourceImage, *outImage, param.tolerance));
    }

    std::remove(out.c_str());
}

std::string roundTripName(const testing::TestParamInfo<RoundTripCase> &info)
{
    std::string name = info.param.image;
    for (char &c : name)
        if (c == '.' || c == '-')
            c = '_';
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
        EXPECT_EQ(readTag32(out, TIFFTAG_GROUP3OPTIONS), expectedG3Opts);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(middle.c_str());
    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(out.c_str());
}

} // namespace
