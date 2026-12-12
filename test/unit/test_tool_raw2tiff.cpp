/*
 * Black-box tests of the raw2tiff command-line tool (tools/raw2tiff.c),
 * run as a child process through tool_runner.h.
 *
 * The tests write small raw sample files, convert them, and read the
 * resulting TIFF back with libtiff.  "-i band" input is band sequential:
 * every row of band 0, then every row of band 1, and so on.
 *
 * Files are named "tool_raw2tiff_<test>_*" in the working directory and
 * removed before and after each test.
 */

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::contains;
using tifftest::failsWith;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: raw2tiff [options] input.raw output.tif";

void writeBytes(const std::string &path, const std::vector<uint8_t> &bytes)
{
    ASSERT_TRUE(
        tifftest::writeTextFile(path, std::string(bytes.begin(), bytes.end())))
        << path;
}

/* A 16 x 4 greyscale ramp, one byte per sample. */
std::vector<uint8_t> greyRamp()
{
    std::vector<uint8_t> bytes(16 * 4);
    for (size_t i = 0; i < bytes.size(); i++)
    {
        bytes[i] = static_cast<uint8_t>(i * 3 + 1);
    }
    return bytes;
}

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

/* Every decoded scanline of @p path, concatenated. */
std::vector<uint8_t> readAllScanlines(const std::string &path)
{
    std::vector<uint8_t> all;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        ADD_FAILURE() << "cannot open " << path;
        return all;
    }
    uint32_t length = 0;
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length);
    std::vector<uint8_t> line(static_cast<size_t>(TIFFScanlineSize(tif)));
    for (uint32_t row = 0; row < length; row++)
    {
        if (TIFFReadScanline(tif, line.data(), row, 0) < 0)
        {
            ADD_FAILURE() << "cannot read row " << row << " of " << path;
            break;
        }
        all.insert(all.end(), line.begin(), line.end());
    }
    TIFFClose(tif);
    return all;
}

/* A 16 x 16 RGB image with smooth gradients, pixel interleaved. */
std::vector<uint8_t> rgbGradient()
{
    std::vector<uint8_t> bytes;
    for (uint32_t row = 0; row < 16; row++)
    {
        for (uint32_t col = 0; col < 16; col++)
        {
            bytes.push_back(static_cast<uint8_t>(col * 16));
            bytes.push_back(static_cast<uint8_t>(row * 16));
            bytes.push_back(static_cast<uint8_t>(128 + col * 4));
        }
    }
    return bytes;
}

/* The same image with each band stored in turn. */
std::vector<uint8_t> bandInterleaved(const std::vector<uint8_t> &pixels)
{
    std::vector<uint8_t> bytes;
    for (size_t band = 0; band < 3; band++)
    {
        for (size_t i = band; i < pixels.size(); i += 3)
        {
            bytes.push_back(pixels[i]);
        }
    }
    return bytes;
}

/* Decode a 16 x 16 file as RGBA, and compare it with pixel-interleaved
 * RGB input, allowing for JPEG loss. */
void expectDecodesToRgb(const std::string &path,
                        const std::vector<uint8_t> &input)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    std::vector<uint32_t> raster(16 * 16);
    const int ok = TIFFReadRGBAImageOriented(tif, 16, 16, raster.data(),
                                             ORIENTATION_TOPLEFT, 0);
    TIFFClose(tif);
    ASSERT_EQ(ok, 1);
    for (size_t i = 0; i < raster.size(); i++)
    {
        const uint32_t pixel = raster[i];
        const uint8_t got[3] = {static_cast<uint8_t>(TIFFGetR(pixel)),
                                static_cast<uint8_t>(TIFFGetG(pixel)),
                                static_cast<uint8_t>(TIFFGetB(pixel))};
        for (size_t c = 0; c < 3; c++)
        {
            EXPECT_NEAR(got[c], input[i * 3 + c], 16)
                << "pixel " << i << " sample " << c;
        }
    }
}

void runRaw2TiffOk(const std::vector<std::string> &args)
{
    const ToolResult result = runTool("raw2tiff", args);
    ASSERT_EQ(result.exitCode, 0) << "raw2tiff failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
}

} // namespace

/* ----------------------------- raw2tiff CLI ----------------------------- */

TEST(Raw2TiffCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("raw2tiff", {}), 1, Stream::Err, kUsage));
}

TEST(Raw2TiffCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(
        showsUsage(runTool("raw2tiff", {"-h"}), 0, Stream::Out, kUsage));
}

TEST(Raw2TiffCli, UnknownOptionShowsUsage)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_unknown.raw");
    const std::string out = scratch.add("tool_raw2tiff_unknown_out.tif");
    writeBytes(raw, greyRamp());
    const ToolResult result =
        runTool("raw2tiff", {"-Q", "-w", "16", "-l", "4", raw, out});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_TRUE(tifftest::getoptMentions(result.errors, 'Q')) << result.errors;
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Raw2TiffCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("raw2tiff", {"-w"}), 1, Stream::Err, kUsage));
}

TEST(Raw2TiffCli, InvalidCompressionShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("raw2tiff", {"-c", "bogus", "in.raw", "out.tif"}), 1,
                   Stream::Err, kUsage));
}

namespace
{

/* raw2tiff with option @p option set to "bogus" shows its usage text and
 * creates no output. */
void expectInvalidValueShowsUsage(const char *option)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_invalid.raw");
    const std::string out = scratch.add("tool_raw2tiff_invalid_out.tif");
    writeBytes(raw, greyRamp());
    EXPECT_TRUE(showsUsage(
        runTool("raw2tiff", {"-w", "16", "-l", "4", option, "bogus", raw, out}),
        1, Stream::Err, kUsage))
        << option;
    EXPECT_FALSE(tifftest::fileExists(out)) << option;
}

} // namespace

TEST(Raw2TiffCli, InvalidSampleTypeShowsUsage)
{
    expectInvalidValueShowsUsage("-d");
}

TEST(Raw2TiffCli, InvalidPhotometricShowsUsage)
{
    expectInvalidValueShowsUsage("-p");
}

TEST(Raw2TiffCli, InvalidInterleavingShowsUsage)
{
    expectInvalidValueShowsUsage("-i");
}

TEST(Raw2TiffCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("raw2tiff", {"in.raw"}), 1, Stream::Err, kUsage));
}

TEST(Raw2TiffCli, MissingInputFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_raw2tiff_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("raw2tiff", {"tool_raw2tiff_no_such.raw", out}), 1,
                  "tool_raw2tiff_no_such.raw: Cannot open input file."));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Raw2TiffCli, UnwritableOutputFails)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_unwritable.raw");
    writeBytes(raw, greyRamp());
    EXPECT_TRUE(
        failsWith(runTool("raw2tiff", {"-w", "16", "-l", "4", raw,
                                       "tool_raw2tiff_no_such_dir/out.tif"}),
                  1, "Cannot open file for output."));
}

TEST(Raw2TiffCli, InputTooSmallFails)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_small.raw");
    const std::string out = scratch.add("tool_raw2tiff_small_out.tif");
    writeBytes(raw, greyRamp());
    EXPECT_TRUE(
        failsWith(runTool("raw2tiff", {"-w", "16", "-l", "8", raw, out}), 1,
                  "Input file too small."));
}

/* --------------------------- raw2tiff convert --------------------------- */

TEST(Raw2TiffConvert, GreyBytesBecomeTiff)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_grey.raw");
    const std::string out = scratch.add("tool_raw2tiff_grey_out.tif");
    writeBytes(raw, greyRamp());
    runRaw2TiffOk({"-w", "16", "-l", "4", raw, out});
    EXPECT_EQ(readTag32(out, TIFFTAG_IMAGEWIDTH), 16u);
    EXPECT_EQ(readTag32(out, TIFFTAG_IMAGELENGTH), 4u);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 1);
    EXPECT_EQ(readAllScanlines(out), greyRamp());
}

TEST(Raw2TiffConvert, HeaderIsSkipped)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_header.raw");
    const std::string out = scratch.add("tool_raw2tiff_header_out.tif");
    std::vector<uint8_t> bytes(8, 0xEE);
    const std::vector<uint8_t> ramp = greyRamp();
    bytes.insert(bytes.end(), ramp.begin(), ramp.end());
    writeBytes(raw, bytes);
    runRaw2TiffOk({"-H", "8", "-w", "16", "-l", "4", raw, out});
    EXPECT_EQ(readAllScanlines(out), ramp);
}

TEST(Raw2TiffConvert, PixelAndBandInterleavingAgree)
{
    constexpr uint32_t width = 4;
    constexpr uint32_t length = 2;
    constexpr uint32_t bands = 3;
    std::vector<uint8_t> pixel; /* row, column, band */
    std::vector<uint8_t> band;  /* band, row, column */
    for (uint32_t row = 0; row < length; row++)
    {
        for (uint32_t col = 0; col < width; col++)
        {
            for (uint32_t b = 0; b < bands; b++)
            {
                pixel.push_back(static_cast<uint8_t>(b * 100 + row * 10 + col));
            }
        }
    }
    for (uint32_t b = 0; b < bands; b++)
    {
        for (uint32_t row = 0; row < length; row++)
        {
            for (uint32_t col = 0; col < width; col++)
            {
                band.push_back(static_cast<uint8_t>(b * 100 + row * 10 + col));
            }
        }
    }
    ScratchFiles scratch;
    const std::string pixelRaw = scratch.add("tool_raw2tiff_pixel.raw");
    const std::string bandRaw = scratch.add("tool_raw2tiff_band.raw");
    const std::string pixelOut = scratch.add("tool_raw2tiff_pixel_out.tif");
    const std::string bandOut = scratch.add("tool_raw2tiff_band_out.tif");
    writeBytes(pixelRaw, pixel);
    writeBytes(bandRaw, band);
    runRaw2TiffOk({"-w", "4", "-l", "2", "-b", "3", "-p", "rgb", "-i", "pixel",
                   pixelRaw, pixelOut});
    runRaw2TiffOk({"-w", "4", "-l", "2", "-b", "3", "-p", "rgb", "-i", "band",
                   bandRaw, bandOut});
    EXPECT_EQ(readTag16(pixelOut, TIFFTAG_SAMPLESPERPIXEL), 3);
    EXPECT_EQ(readTag16(pixelOut, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readAllScanlines(pixelOut), pixel);
    EXPECT_EQ(readAllScanlines(bandOut), pixel);
}

TEST(Raw2TiffConvert, SixteenBitSwap)
{
    /* Write each 16-bit sample byte-swapped relative to this host, so
     * that -s restores the intended values whatever the host order. */
    const uint16_t values[] = {0x0102, 0x0304, 0xA0B0, 0xFFFE};
    std::vector<uint8_t> bytes;
    for (uint16_t value : values)
    {
        const uint16_t swapped =
            static_cast<uint16_t>((value >> 8) | (value << 8));
        const uint8_t *p = reinterpret_cast<const uint8_t *>(&swapped);
        bytes.push_back(p[0]);
        bytes.push_back(p[1]);
    }
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_swap.raw");
    const std::string out = scratch.add("tool_raw2tiff_swap_out.tif");
    writeBytes(raw, bytes);
    runRaw2TiffOk({"-w", "4", "-l", "1", "-d", "short", "-s", raw, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 16);
    const std::vector<uint8_t> decoded = readAllScanlines(out);
    ASSERT_EQ(decoded.size(), sizeof(values));
    const uint16_t *samples =
        reinterpret_cast<const uint16_t *>(decoded.data());
    for (size_t i = 0; i < 4; i++)
    {
        EXPECT_EQ(samples[i], values[i]) << "sample " << i;
    }
}

TEST(Raw2TiffConvert, LengthIsInferredFromFileSize)
{
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_guess.raw");
    const std::string out = scratch.add("tool_raw2tiff_guess_out.tif");
    writeBytes(raw, greyRamp());
    const ToolResult result = runTool("raw2tiff", {"-w", "16", raw, out});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(contains(result.errors, "Height is guessed as 4."))
        << result.errors;
    EXPECT_EQ(readTag32(out, TIFFTAG_IMAGELENGTH), 4u);
    EXPECT_EQ(readAllScanlines(out), greyRamp());
}

/* -c jpeg converts RGB input to YCbCr, which compresses better: the
 * output must say so, and decode back to (about) the input. */
TEST(Raw2TiffConvert, JpegRgbIsWrittenAsYCbCr)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_jpeg.raw");
    const std::string out = scratch.add("tool_raw2tiff_jpeg_out.tif");
    const std::vector<uint8_t> input = rgbGradient();
    writeBytes(raw, input);
    runRaw2TiffOk({"-w", "16", "-l", "16", "-b", "3", "-p", "rgb", "-c", "jpeg",
                   raw, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_JPEG);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_YCBCR);
    expectDecodesToRgb(out, input);
}

/* -i band only describes the input: raw2tiff interleaves the bands, so the
 * output is contiguous and the codec can still convert it to YCbCr. */
TEST(Raw2TiffConvert, JpegBandInterleavedRgbIsWrittenAsYCbCr)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_jpegband.raw");
    const std::string out = scratch.add("tool_raw2tiff_jpegband_out.tif");
    const std::vector<uint8_t> input = rgbGradient();
    writeBytes(raw, bandInterleaved(input));
    runRaw2TiffOk({"-w", "16", "-l", "16", "-b", "3", "-p", "rgb", "-i", "band",
                   "-c", "jpeg", raw, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_PLANARCONFIG), PLANARCONFIG_CONTIG);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_YCBCR);
    expectDecodesToRgb(out, input);
}

/* Raw JPEG colour mode (-c jpeg:r) keeps the RGB photometric. */
TEST(Raw2TiffConvert, JpegRawColourModeStaysRgb)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }
    ScratchFiles scratch;
    const std::string raw = scratch.add("tool_raw2tiff_jpegraw.raw");
    const std::string out = scratch.add("tool_raw2tiff_jpegraw_out.tif");
    writeBytes(raw, rgbGradient());
    runRaw2TiffOk({"-w", "16", "-l", "16", "-b", "3", "-p", "rgb", "-c",
                   "jpeg:r", raw, out});
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Raw2TiffCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-H", "-1"}, {"-w", "abc"}, {"-l", "4294967296"},
        {"-b", "2x"}, {"-r", "x"},   {"-c", "zip:-1"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("raw2tiff", argv), 1,
                                         tifftest::Stream::Err, kUsage))
            << args[0] << " " << args[1];
    }
}
