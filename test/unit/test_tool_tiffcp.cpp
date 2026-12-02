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
#include <cstring>
#include <optional>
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
        args.push_back(imagePath(image));
    args.push_back(conjoined);
    runTiffcpOk(args);
    ASSERT_EQ(directoryCount(conjoined), kUncompressedImageCount);
    EXPECT_TRUE(structurallySound(conjoined));
    for (unsigned i = 0; i < kUncompressedImageCount; i++)
        expectPageMatchesImage(conjoined, static_cast<uint16_t>(i),
                               kUncompressedImages[i]);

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
        expectPageMatchesImage(rejoined, static_cast<uint16_t>(i),
                               kUncompressedImages[i]);

    std::remove(conjoined.c_str());
    std::remove(rejoined.c_str());
    for (const std::string &piece : pieces)
        std::remove(piece.c_str());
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

    std::remove(middle.c_str());
    std::remove(out.c_str());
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

    std::remove(out.c_str());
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

    std::remove(out.c_str());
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
        return (s * 85 + y * 3 + x * 5) & 0xFF;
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
                    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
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
                ASSERT_GE(
                    TIFFWriteScanline(tif,
                                      plane.data() +
                                          static_cast<size_t>(y) * planeRowSize,
                                      y, s),
                    0);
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
        return testing::AssertionFailure() << "cannot open " << path;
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
                        memcpy(rowbuf.data() +
                                   (static_cast<size_t>(tilex) + tx) *
                                       bytesPerSample,
                               tilebuf.data() +
                                   (static_cast<size_t>(y % th) * tw + tx) *
                                       bytesPerSample,
                               bytesPerSample);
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
    std::remove(out.c_str());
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
            EXPECT_TRUE(msCheckPattern(path));
    }
};

TEST_F(TiffcpMultibyteSeparate, SixteenBitStripsToTiles)
{
    /* readSeparateStripsIntoBuffer(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_strips.tif";
    writeAndCheck(in, false, 16);
    msRunCell({"-c", "none", "-t", "-w", "32", "-l", "32"}, in,
              "tool_tiffcp_ms16_out_tiles.tif");
    std::remove(in.c_str());
}

TEST_F(TiffcpMultibyteSeparate, SixteenBitTilesToStrips)
{
    /* writeBufferToSeparateStrips(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_tiles.tif";
    writeAndCheck(in, true, 16);
    msRunCell({"-c", "none", "-s"}, in, "tool_tiffcp_ms16_out_strips.tif");
    std::remove(in.c_str());
}

TEST_F(TiffcpMultibyteSeparate, SixteenBitTilesToResizedTiles)
{
    /* writeBufferToSeparateTiles(): corrupt before the fix. */
    const std::string in = "tool_tiffcp_ms16_tiles2.tif";
    writeAndCheck(in, true, 16);
    msRunCell({"-c", "none", "-t", "-w", "16", "-l", "16"}, in,
              "tool_tiffcp_ms16_out_tiles16.tif");
    std::remove(in.c_str());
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
    std::remove(strips.c_str());
    std::remove(tiles.c_str());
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
        return testing::AssertionFailure() << "cannot open " << path;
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
        return;
    runTiffcpOk(
        {"-c", "none", "-p", "contig", "-t", "-w", "16", "-l", "16", in, out});
    EXPECT_TRUE(sbCheckTiles(out, bps));
    std::remove(in.c_str());
    std::remove(out.c_str());
}

INSTANTIATE_TEST_SUITE_P(BitDepths, TiffcpSubByteSeparate,
                         testing::Values(1u, 4u, 12u),
                         [](const testing::TestParamInfo<unsigned> &info)
                         { return "bps" + std::to_string(info.param); });

} // namespace
