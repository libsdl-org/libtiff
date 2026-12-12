/*
 * Black-box tests of the tiffcrop command-line tool (tools/tiffcrop.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the tiffcrop shell scripts and their CMake twins,
 * and extend them: where the scripts checked only the exit status plus a
 * `tiffinfo -D` walk, these tests compute the expected output pixels
 * from the source image (rotation, flip, crop region) and compare every
 * pixel, alongside structural and tag checks.
 *
 * Replaced scripts (Autotools) and CMake test definitions:
 *  - tiffcrop-R90-<image>.sh / add_convert_tests(tiffcrop R90 "-R90")
 *                                            -> TiffcropR90
 *  - tiffcrop-doubleflip-<image>.sh / add_convert_tests(tiffcrop
 *    doubleflip "-F both")                   -> TiffcropDoubleflip
 *
 * Output files follow the "<suite>_<test>_..." naming convention from
 * tiff_image_compare.h and are removed when each test ends.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"
#include "tool_test_images.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::imagesClose;
using tifftest::imagesIdentical;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolImage;
using tifftest::ToolResult;

namespace
{

/* GTEST_SKIP() only returns from the function it appears in, so the
 * guard must be a macro used directly in the test body. */
#define SKIP_WITHOUT_CODEC(compression, name)                                  \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(compression))                               \
            GTEST_SKIP() << (name) << " support is not configured";            \
    } while (0)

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

/* Run tiffcrop and require success; failures show the captured stderr. */
void runTiffcropOk(const std::vector<std::string> &args)
{
    ToolResult result = runTool("tiffcrop", args);
    ASSERT_EQ(result.exitCode, 0) << "tiffcrop failed; stderr:\n"
                                  << result.errors << "\nstdout:\n"
                                  << result.output;
}

/* Rotate 90 degrees clockwise: dst(x, y) = src(y, H-1-x). */
DecodedImage rotate90(const DecodedImage &src)
{
    DecodedImage dst;
    dst.width = src.height;
    dst.height = src.width;
    dst.pixels.resize(src.pixels.size());
    for (uint32_t y = 0; y < dst.height; y++)
    {
        for (uint32_t x = 0; x < dst.width; x++)
        {
            dst.pixels[static_cast<size_t>(y) * dst.width + x] =
                src.pixels[static_cast<size_t>(src.height - 1 - x) * src.width +
                           y];
        }
    }
    return dst;
}

/* Flip both ways (180-degree rotation): dst(x, y) = src(W-1-x, H-1-y). */
DecodedImage flipBoth(const DecodedImage &src)
{
    DecodedImage dst;
    dst.width = src.width;
    dst.height = src.height;
    dst.pixels.assign(src.pixels.rbegin(), src.pixels.rend());
    return dst;
}

/* The JPEG matrix cell re-encodes through libjpeg, which is lossy; the
 * worst channel difference observed with libjpeg-turbo was 41 for one
 * pass (see the tiffcp suite); a rotation pass stays in the same range,
 * pinned with the same headroom. */
constexpr int kJpegTolerance = 56;

/* Run "tiffcrop <args...> <src> <out>" and compare against the expected
 * rendering; expected.width/height also pin the output's dimension tags. */
void runTransformCase(const ToolImage &param,
                      const std::vector<std::string> &args, const char *outTag,
                      const DecodedImage &expected)
{
    const std::string source = imagePath(param.name);
    const std::string out =
        std::string("tool_tiffcrop_") + outTag + "_" + param.name;

    std::vector<std::string> argv = args;
    argv.push_back(source);
    argv.push_back(out);
    runTiffcropOk(argv);

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    /* tiffcrop re-encodes with the source's compression scheme. */
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION),
              readTag16(source, TIFFTAG_COMPRESSION));

    std::string error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_EQ(outImage->width, expected.width);
    EXPECT_EQ(outImage->height, expected.height);
    if (param.requiredCodec == COMPRESSION_JPEG)
    {
        EXPECT_TRUE(imagesClose(expected, *outImage, kJpegTolerance));
    }
    else
    {
        EXPECT_TRUE(imagesIdentical(expected, *outImage));
    }

    (void)std::remove(out.c_str());
}

std::string transformName(const testing::TestParamInfo<ToolImage> &info)
{
    std::string name = info.param.name;
    for (char &c : name)
    {
        if (c == '.' || c == '-')
        {
            c = '_';
        }
    }
    return name;
}

/* --------------------------- rotation (R90) --------------------------- */

class TiffcropR90 : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropR90, RotatesNinetyDegrees)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-R90"}, "r90", rotate90(*sourceImage));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropR90,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

/* ------------------------- flip both (-F both) ------------------------ */

class TiffcropDoubleflip : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropDoubleflip, FlipsHorizontallyAndVertically)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-F", "both"}, "doubleflip",
                     flipBoth(*sourceImage));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropDoubleflip,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

/* ------------------------- extract (-U px -E top) --------------------- */

/* The top-left region -U px -E top -X <w> -Y <h> selects, clamped to the
 * image size. */
DecodedImage extractRegion(const DecodedImage &src, uint32_t width,
                           uint32_t height)
{
    DecodedImage dst;
    dst.width = std::min(width, src.width);
    dst.height = std::min(height, src.height);
    dst.pixels.resize(static_cast<size_t>(dst.width) * dst.height);
    for (uint32_t y = 0; y < dst.height; y++)
    {
        for (uint32_t x = 0; x < dst.width; x++)
        {
            dst.pixels[static_cast<size_t>(y) * dst.width + x] =
                src.pixels[static_cast<size_t>(y) * src.width + x];
        }
    }
    return dst;
}

class TiffcropExtract : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropExtract, ExtractsTheTopLeftRegion)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-U", "px", "-E", "top", "-X", "60", "-Y", "60"},
                     "extract", extractRegion(*sourceImage, 60, 60));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropExtract,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

/* ------------------------- zones (-E left -Z) ------------------------- */

/* Composite zone selection from the left edge: zone seg:total covers the
 * columns [floor(W*(seg-1)/total), max(same, floor(W*seg/total)-1)], and
 * the selected zones' columns are spliced together in the order given
 * (tools/tiffcrop.c getCropOffsets, EDGE_LEFT).  On tiny images zones
 * can overlap (each clamps to column 0), so the composite can be wider
 * than the source. */
DecodedImage zoneComposite(const DecodedImage &src,
                           const std::vector<int> &segments, int total)
{
    if (src.width == 0)
    {
        return src; /* no columns to select */
    }
    std::vector<uint32_t> columns;
    for (int seg : segments)
    {
        uint32_t x1 =
            static_cast<uint32_t>(src.width * 1.0 * (seg - 1) / total);
        uint32_t x2 = static_cast<uint32_t>(src.width * 1.0 * seg / total);
        if (x2 > 0)
        {
            x2 = x2 - 1;
        }
        if (x2 < x1)
        {
            x2 = x1;
        }
        if (x2 >= src.width)
        {
            x2 = src.width - 1;
        }
        for (uint32_t x = x1; x <= x2; x++)
        {
            columns.push_back(x);
        }
    }
    DecodedImage dst;
    dst.width = static_cast<uint32_t>(columns.size());
    dst.height = src.height;
    dst.pixels.resize(static_cast<size_t>(dst.width) * dst.height);
    for (uint32_t y = 0; y < dst.height; y++)
    {
        for (uint32_t x = 0; x < dst.width; x++)
        {
            dst.pixels[static_cast<size_t>(y) * dst.width + x] =
                src.pixels[static_cast<size_t>(y) * src.width + columns[x]];
        }
    }
    return dst;
}

class TiffcropZones : public testing::TestWithParam<ToolImage>
{
};

TEST_P(TiffcropZones, CompositesTheFirstTwoQuartersFromTheLeft)
{
    const ToolImage &param = GetParam();
    if (param.requiredCodec != 0)
    {
        SKIP_WITHOUT_CODEC(param.requiredCodec, param.name);
    }

    std::string error;
    std::optional<DecodedImage> sourceImage =
        decodeRGBA(imagePath(param.name), 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << param.name << ": " << error;

    runTransformCase(param, {"-E", "left", "-Z", "1:4,2:4"}, "zones",
                     zoneComposite(*sourceImage, {1, 2}, 4));
}

INSTANTIATE_TEST_SUITE_P(Images, TiffcropZones,
                         testing::ValuesIn(tifftest::kToolImages),
                         transformName);

/* ----------------------------- pipeline ------------------------------- */

void setEnvVar(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void unsetEnvVar(const char *name)
{
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

/* Port of tiffcrop-tiled-bilevel.sh: tiffcrop must copy a tiled bilevel
 * image unchanged, whatever the heap holds. */
TEST(TiffcropPipeline, TiledBilevelCopiesUnchanged)
{
    const std::string source = imagePath("miniswhite-1c-1b.tiff");
    const std::string tiled = "tool_tiffcrop_tiled_bilevel_in.tiff";
    const std::string out = "tool_tiffcrop_tiled_bilevel_out.tiff";

    ToolResult tile = runTool(
        "tiffcp", {"-c", "none", "-t", "-w", "16", "-l", "16", source, tiled});
    ASSERT_EQ(tile.exitCode, 0) << "tiffcp failed; stderr:\n" << tile.errors;

    /* The shell script exported MALLOC_PERTURB_=170 so that glibc fills
     * new heap blocks with a nonzero byte, as AddressSanitizer does; it
     * is inherited by the child and ignored by other C libraries, where
     * the sanitizer builds cover the same ground. */
    setEnvVar("MALLOC_PERTURB_", "170");
    ToolResult crop = runTool("tiffcrop", {"-c", "none", "-s", tiled, out});
    unsetEnvVar("MALLOC_PERTURB_");
    ASSERT_EQ(crop.exitCode, 0) << "tiffcrop failed; stderr:\n" << crop.errors;

    EXPECT_TRUE(structurallySound(out));

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesIdentical(*sourceImage, *outImage));

    (void)std::remove(tiled.c_str());
    (void)std::remove(out.c_str());
}

/* --------------------------- conversions ------------------------------ */

/* Port of tiffcrop-32bpp-None-jpeg.sh: re-encode as YCbCr JPEG.  Despite
 * its name, images/32bpp-None-jpeg.tiff is a 3-sample PackBits RGB image
 * whose 16-row strips satisfy the JPEG codec (see the findings list). */
TEST(TiffcropConvert, JpegFromRgb)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");

    const std::string source = imagePath("32bpp-None-jpeg.tiff");
    const std::string out = "tool_tiffcrop_jpeg_32bpp.tiff";

    runTiffcropOk({"-c", "jpeg", source, out});

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_YCBCR);

    std::string error;
    std::optional<DecodedImage> sourceImage = decodeRGBA(source, 0, &error);
    ASSERT_TRUE(sourceImage.has_value()) << source << ": " << error;
    std::optional<DecodedImage> outImage = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(outImage.has_value()) << out << ": " << error;
    /* Decode + re-encode through libjpeg is lossy, and 2x2 chroma
     * subsampling smears sharp primary-colour edges; the tiffcp suite
     * pins 200 for the same reason on a similar synthetic image. */
    EXPECT_TRUE(imagesClose(*sourceImage, *outImage, 200));

    (void)std::remove(out.c_str());
}

/* When the codec refuses the strip geometry (JPEG requires RowsPerStrip
 * to be a multiple of 16, and this source has 12-row strips of 4
 * samples), tiffcrop must report the failed write and exit non-zero
 * rather than leave a truncated output behind with a success status
 * (#998). */
TEST(TiffcropConvert, FailedJpegEncodeFails)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");

    const std::string source = imagePath("32bpp-None.tiff");
    const std::string out = "tool_tiffcrop_jpeg_failed.tiff";

    ToolResult result = runTool("tiffcrop", {"-c", "jpeg", source, out});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_NE(result.errors.find("can't write strip"), std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("Unable to write contiguous strip data"),
              std::string::npos)
        << result.errors;

    (void)std::remove(out.c_str());
}

/* ------------------------- write failures ----------------------------- */

/* #998: a failure while writing the image data (here a 1024x1024 output
 * tile needs a 3 MiB buffer, which the 1 MiB -k limit refuses) must give
 * a non-zero exit status, not an output file with no tile offsets. */
TEST(TiffcropWriteFailure, CroppedImageTileBufferRefused)
{
    const std::string source = imagePath("rgb-3c-8b.tiff");
    const std::string out = "tool_tiffcrop_write_failure_cropped.tiff";

    ToolResult result = runTool(
        "tiffcrop", {"-k", "1", "-t", "-w", "1024", "-l", "1024", source, out});
    EXPECT_NE(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Unable to write contiguous tile data"),
              std::string::npos)
        << result.errors;

    (void)std::remove(out.c_str());
}

/* #998: the same failure through the section path (-S), which used to
 * ignore the write functions' return values silently. */
TEST(TiffcropWriteFailure, SectionTileBufferRefused)
{
    const std::string source = imagePath("rgb-3c-8b.tiff");
    const std::string out = "tool_tiffcrop_write_failure_section.tiff";

    ToolResult result =
        runTool("tiffcrop", {"-k", "1", "-t", "-w", "1024", "-l", "1024", "-H",
                             "72", "-V", "72", "-S", "1:1", source, out});
    EXPECT_NE(result.exitCode, 0) << result.errors;
    EXPECT_NE(result.errors.find("Unable to write image section"),
              std::string::npos)
        << result.errors;

    (void)std::remove(out.c_str());
}

/* Control for the two tests above: without the -k limit the same tiled
 * output is written and is readable. */
TEST(TiffcropWriteFailure, LargeTileWithoutLimitSucceeds)
{
    const std::string source = imagePath("rgb-3c-8b.tiff");
    const std::string out = "tool_tiffcrop_write_failure_control.tiff";

    runTiffcropOk({"-t", "-w", "1024", "-l", "1024", source, out});
    EXPECT_TRUE(structurallySound(out));

    (void)std::remove(out.c_str());
}

/* ------------------------- directory count ---------------------------- */

/* Write a 1x1 8-bit greyscale classic TIFF whose only IFD lacks the
 * 4-byte link to the next IFD.  TIFFOpen() reads the directory, but
 * TIFFNumberOfDirectories() cannot follow the link and returns 0. */
void writeTiffWithoutDirectoryLink(const std::string &path)
{
    std::vector<unsigned char> b = {'I', 'I', 42, 0, 10, 0, 0, 0, 0x80, 0};
    auto put16 = [&b](uint32_t v)
    {
        b.push_back(static_cast<unsigned char>(v & 0xff));
        b.push_back(static_cast<unsigned char>((v >> 8) & 0xff));
    };
    auto put32 = [&put16](uint32_t v)
    {
        put16(v & 0xffff);
        put16(v >> 16);
    };
    struct Entry
    {
        uint16_t tag;
        uint16_t type;
        uint32_t value;
    };
    const Entry entries[] = {
        {TIFFTAG_IMAGEWIDTH, TIFF_SHORT, 1},
        {TIFFTAG_IMAGELENGTH, TIFF_SHORT, 1},
        {TIFFTAG_BITSPERSAMPLE, TIFF_SHORT, 8},
        {TIFFTAG_COMPRESSION, TIFF_SHORT, COMPRESSION_NONE},
        {TIFFTAG_PHOTOMETRIC, TIFF_SHORT, PHOTOMETRIC_MINISBLACK},
        {TIFFTAG_STRIPOFFSETS, TIFF_LONG, 8},
        {TIFFTAG_SAMPLESPERPIXEL, TIFF_SHORT, 1},
        {TIFFTAG_ROWSPERSTRIP, TIFF_SHORT, 1},
        {TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG, 1},
    };
    put16(sizeof(entries) / sizeof(entries[0]));
    for (const Entry &e : entries)
    {
        put16(e.tag);
        put16(e.type);
        put32(1);
        if (e.type == TIFF_SHORT)
        {
            put16(e.value);
            put16(0);
        }
        else
        {
            put32(e.value);
        }
    }
    /* No next-IFD offset. */
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(b.data()),
               static_cast<std::streamsize>(b.size()));
}

/* #962: with no countable directories, "-N last" computed the directory
 * index as 0 - 1 and reported "Invalid image number 0, File contains
 * only 0 images".  tiffcrop must reject such a file with its own error,
 * with or without an image list. */
TEST(TiffcropDirectoryCount, ZeroDirectoriesRejected)
{
    const std::string source = "tool_tiffcrop_zero_dirs_in.tiff";
    const std::string out = "tool_tiffcrop_zero_dirs_out.tiff";
    writeTiffWithoutDirectoryLink(source);

    for (const std::vector<std::string> &args :
         {std::vector<std::string>{source, out},
          std::vector<std::string>{"-N", "last", source, out}})
    {
        ToolResult result = runTool("tiffcrop", args);
        EXPECT_NE(result.exitCode, 0) << result.errors;
        EXPECT_NE(result.errors.find("File contains no readable directories"),
                  std::string::npos)
            << result.errors;
        EXPECT_EQ(result.errors.find("Invalid image number"), std::string::npos)
            << result.errors;
        (void)std::remove(out.c_str());
    }

    (void)std::remove(source.c_str());
}

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiffcrop. */

namespace
{
const char *const kCliUsage =
    "usage: tiffcrop [options] source1 ... sourceN  destination";

} // namespace

TEST(TiffcropCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcrop", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcropCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffcrop", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(TiffcropCli, UnknownOptionPointsToHelpAndFails)
{
    /* tiffcrop prints a one-line pointer to -h rather than the usage. */
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcrop_cli_unknown_out.tif");
    const ToolResult result =
        runTool("tiffcrop", {"-Q", imagePath("minisblack-1c-8b.tiff"), out});
    EXPECT_TRUE(
        tifftest::failsWith(result, 1, "For valid options type: tiffcrop -h"));
    EXPECT_TRUE(tifftest::getoptMentions(result.errors, 'Q')) << result.errors;
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcropCli, MissingOptionValuePointsToHelpAndFails)
{
    const ToolResult result = runTool("tiffcrop", {"-k"});
    EXPECT_TRUE(
        tifftest::failsWith(result, 1, "For valid options type: tiffcrop -h"));
    EXPECT_TRUE(tifftest::getoptMentions(result.errors, 'k')) << result.errors;
}

TEST(TiffcropCli, InvalidFillOrderFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcrop", {"-f", "bogus", "in.tif", "out.tif"}), 1,
        "Unknown fill order"));
}

TEST(TiffcropCli, InvalidMemoryLimitShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcrop", {"-k", "junk", "in.tif", "out.tif"}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcropCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffcrop", {imagePath("minisblack-1c-8b.tiff")}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(TiffcropCli, MissingInputExitsOne)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiffcrop_cli_missing_out.tif");
    const ToolResult result =
        runTool("tiffcrop", {"tool_tiffcrop_cli_no_such.tif", out});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(
        tifftest::contains(result.errors, "An input file cannot be opened"))
        << result.errors;
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(TiffcropCli, NonTiffInputExitsOne)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiffcrop_cli_junk.tif");
    const std::string out = scratch.add("tool_tiffcrop_cli_junk_out.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    const ToolResult result = runTool("tiffcrop", {junk, out});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_TRUE(tifftest::contains(result.errors, "Not a TIFF"))
        << result.errors;
}

TEST(TiffcropCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcrop", {imagePath("minisblack-1c-8b.tiff"),
                             "tool_tiffcrop_cli_no_such_dir/out.tif"}),
        1, "Unable to open output file"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(TiffcropCli, InvalidNumbersFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-l", "16x"}, {"-w", "abc"},        {"-r", "-2"},  {"-H", "300dpi"},
        {"-V", ""},    {"-J", "x"},          {"-K", "x"},   {"-X", "1in"},
        {"-Y", "x"},   {"-m", "1,2,x,4"},    {"-N", "1,x"}, {"-N", "1-x"},
        {"-S", "2:x"}, {"-S", "4294967296"}, {"-Z", "1:x"}, {"-D", "lev=x"}};
    for (const auto &args : cases)
    {
        EXPECT_TRUE(tifftest::failsWith(
            runTool("tiffcrop", {args[0], args[1], "in.tif", "out.tif"}), 1,
            "Invalid number"))
            << args[0] << " " << args[1];
    }
}

/* A -z region or -P page size that is not a list of numbers is rejected,
 * rather than read up to the first character that is not a number. */
TEST(TiffcropCli, InvalidRegionAndPageSizeFail)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcrop", {"-z", "1,2,3,4x", "in.tif", "out.tif"}), 1,
        "Unable to parse coordinates for region"));
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiffcrop", {"-P", "8.5x11in", "in.tif", "out.tif"}), 1,
        "Invalid paper size"));
}
