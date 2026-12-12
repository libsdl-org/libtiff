/*
 * Black-box tests of the pal2rgb command-line tool (tools/pal2rgb.c), run
 * as a child process through tool_runner.h.
 *
 * The CLI tests characterise how pal2rgb handles bad command lines (see
 * the argument matrix in tool_cli.h); the conversion tests check that a
 * palette image is expanded to RGB with the same rendered pixels.
 *
 * This file also holds the self-tests of the shared tool_cli.h
 * assertions, run against synthetic ToolResult values.
 *
 * Output files are named "tool_pal2rgb_<test>_*" in the working directory
 * and are removed before and after each test.
 */

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::failsWith;
using tifftest::imagePath;
using tifftest::imagesClose;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: pal2rgb [options] input.tif output.tif";

/* Read a uint16 tag (defaulted); 0 when the file cannot be opened. */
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

/* Convert @p args (input and output last) and require exit 0. */
void runPal2RgbOk(const std::vector<std::string> &args)
{
    const ToolResult result = runTool("pal2rgb", args);
    ASSERT_EQ(result.exitCode, 0) << "pal2rgb failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
}

/* The rendered pixels of @p out match those of the palette source.
 * pal2rgb scales 16-bit colormap entries by 255/65535 while the RGBA
 * reader (tif_getimage.c) takes the high byte, so a channel may differ by
 * one; the comparison allows that rounding difference and no more. */
void expectSamePixelsAsSource(const std::string &out)
{
    std::string error;
    const std::optional<DecodedImage> source =
        decodeRGBA(imagePath("palette-1c-8b.tiff"), 0, &error);
    ASSERT_TRUE(source.has_value()) << error;
    const std::optional<DecodedImage> converted = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(converted.has_value()) << out << ": " << error;
    EXPECT_TRUE(imagesClose(*source, *converted, 1));
}

} // namespace

/* ----------------------- tool_cli.h self-tests ----------------------- */

TEST(ToolCliHelpers, ShowsUsageAcceptsMatchingResult)
{
    ToolResult r;
    r.exitCode = 1;
    r.errors = "LIBTIFF\nusage: x [options]\n";
    EXPECT_TRUE(showsUsage(r, 1, Stream::Err, "usage: x"));
}

TEST(ToolCliHelpers, ShowsUsageRejectsWrongExitCode)
{
    ToolResult r;
    r.exitCode = 0;
    r.errors = "usage: x";
    EXPECT_FALSE(showsUsage(r, 1, Stream::Err, "usage: x"));
}

TEST(ToolCliHelpers, ShowsUsageRejectsWrongStream)
{
    ToolResult r;
    r.exitCode = 1;
    r.output = "usage: x";
    EXPECT_FALSE(showsUsage(r, 1, Stream::Err, "usage: x"));
}

TEST(ToolCliHelpers, ShowsUsageRejectsOutputOnTheOtherStream)
{
    ToolResult r;
    r.exitCode = 0;
    r.output = "usage: x";
    r.errors = "warning";
    EXPECT_FALSE(showsUsage(r, 0, Stream::Out, "usage: x"));
}

TEST(ToolCliHelpers, ShowsUsageRejectsSignal)
{
    ToolResult r;
    r.signalled = true;
    r.errors = "usage: x";
    EXPECT_FALSE(showsUsage(r, -1, Stream::Err, "usage: x"));
}

TEST(ToolCliHelpers, FailsWithChecksExitCodeAndStderr)
{
    ToolResult r;
    r.exitCode = 2;
    r.output = "anything";
    r.errors = "cannot open foo";
    EXPECT_TRUE(failsWith(r, 2, "cannot open"));
    EXPECT_FALSE(failsWith(r, 1, "cannot open"));
    EXPECT_FALSE(failsWith(r, 2, "not there"));
    r.signalled = true;
    EXPECT_FALSE(failsWith(r, 2, "cannot open"));
}

TEST(ToolCliHelpers, GetoptMentionsAcceptsBothDiagnosticStyles)
{
    EXPECT_TRUE(tifftest::getoptMentions("x: illegal option -- Q\n", 'Q'));
    EXPECT_TRUE(tifftest::getoptMentions("x: invalid option -- 'Q'\n", 'Q'));
    EXPECT_TRUE(tifftest::getoptMentions("x: unrecognized option: Q\n", 'Q'));
    EXPECT_FALSE(tifftest::getoptMentions("x: invalid option -- 'R'\n", 'Q'));
    EXPECT_FALSE(tifftest::getoptMentions("x: unrecognized option: QR\n", 'Q'));
}

TEST(ToolCliHelpers, FailedToLoadRecognisesOnlyTheLoaderStatus)
{
    ToolResult r;
    r.exitCode = 1;
    EXPECT_FALSE(tifftest::failedToLoad(r));
    r.exitCode = static_cast<int>(0xC0000135u); /* STATUS_DLL_NOT_FOUND */
#ifdef _WIN32
    EXPECT_TRUE(tifftest::failedToLoad(r));
#else
    EXPECT_FALSE(tifftest::failedToLoad(r));
#endif
}

TEST(ToolCliHelpers, ScratchFilesRemovesBeforeAndAfter)
{
    const std::string name = "tool_cli_selftest_scratch.tmp";
    ASSERT_TRUE(tifftest::writeTextFile(name, ""));
    {
        ScratchFiles scratch;
        EXPECT_EQ(scratch.add(name), name);
        EXPECT_FALSE(tifftest::fileExists(name)) << "not removed on add";
        ASSERT_TRUE(tifftest::writeTextFile(name, ""));
        EXPECT_TRUE(tifftest::fileExists(name));
    }
    EXPECT_FALSE(tifftest::fileExists(name)) << "not removed on destruction";
}

/* ------------------------------ pal2rgb CLI ------------------------------ */

TEST(Pal2RgbCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("pal2rgb", {}), 1, Stream::Err, kUsage));
}

TEST(Pal2RgbCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(showsUsage(runTool("pal2rgb", {"-h"}), 0, Stream::Out, kUsage));
}

TEST(Pal2RgbCli, UnknownOptionShowsUsageAndFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_unknown_out.tif");
    const ToolResult result =
        runTool("pal2rgb", {"-Q", imagePath("palette-1c-8b.tiff"), out});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Pal2RgbCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("pal2rgb", {"-c"}), 1, Stream::Err, kUsage));
}

TEST(Pal2RgbCli, InvalidCompressionShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("pal2rgb", {"-c", "bogus", "in.tif", "out.tif"}), 1,
                   Stream::Err, kUsage));
}

TEST(Pal2RgbCli, InvalidPlanarConfigShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("pal2rgb", {"-p", "bogus", "in.tif", "out.tif"}), 1,
                   Stream::Err, kUsage));
}

TEST(Pal2RgbCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("pal2rgb", {"in.tif"}), 1, Stream::Err, kUsage));
}

TEST(Pal2RgbCli, ThreeOperandsShowUsageAndFail)
{
    EXPECT_TRUE(showsUsage(runTool("pal2rgb", {"a.tif", "b.tif", "c.tif"}), 1,
                           Stream::Err, kUsage));
}

TEST(Pal2RgbCli, MissingInputFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("pal2rgb", {"tool_pal2rgb_no_such_input.tif", out}),
                  1, "tool_pal2rgb_no_such_input.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Pal2RgbCli, NonPaletteInputIsRejected)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_nonpalette_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("pal2rgb", {imagePath("minisblack-1c-8b.tiff"), out}),
                  1, "Expecting a palette image."));
}

TEST(Pal2RgbCli, FourBitPaletteIsRejected)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_4bit_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("pal2rgb", {imagePath("palette-1c-4b.tiff"), out}), 1,
                  "Sorry, can only handle 8-bit images."));
}

TEST(Pal2RgbCli, UnwritableOutputFails)
{
    EXPECT_TRUE(
        failsWith(runTool("pal2rgb", {imagePath("palette-1c-8b.tiff"),
                                      "tool_pal2rgb_no_such_dir/out.tif"}),
                  1, "tool_pal2rgb_no_such_dir/out.tif"));
}

/* ---------------------------- pal2rgb convert ---------------------------- */

TEST(Pal2RgbConvert, PaletteBecomesRgb)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_rgb_out.tif");
    runPal2RgbOk({imagePath("palette-1c-8b.tiff"), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_RGB);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 3);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 8);
    EXPECT_EQ(readTag16(out, TIFFTAG_PLANARCONFIG), PLANARCONFIG_CONTIG);
    expectSamePixelsAsSource(out);
}

TEST(Pal2RgbConvert, SeparatePlanesMatchContig)
{
    ScratchFiles scratch;
    const std::string contig = scratch.add("tool_pal2rgb_sep_contig.tif");
    const std::string separate = scratch.add("tool_pal2rgb_sep_separate.tif");
    const ToolResult c =
        runTool("pal2rgb", {imagePath("palette-1c-8b.tiff"), contig});
    ASSERT_EQ(c.exitCode, 0) << c.errors;
    EXPECT_TRUE(c.errors.empty()) << c.errors;
    const ToolResult s =
        runTool("pal2rgb",
                {"-p", "separate", imagePath("palette-1c-8b.tiff"), separate});
    ASSERT_EQ(s.exitCode, 0) << s.errors;
    EXPECT_FALSE(s.signalled);
    EXPECT_TRUE(s.errors.empty()) << s.errors;
    EXPECT_EQ(readTag16(contig, TIFFTAG_PLANARCONFIG), PLANARCONFIG_CONTIG);
    EXPECT_EQ(readTag16(separate, TIFFTAG_PLANARCONFIG), PLANARCONFIG_SEPARATE);

    TIFF *ct = TIFFOpen(contig.c_str(), "r");
    ASSERT_NE(ct, nullptr);
    TIFF *st = TIFFOpen(separate.c_str(), "r");
    ASSERT_NE(st, nullptr);
    uint32_t width = 0;
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(ct, TIFFTAG_IMAGEWIDTH, &width), 1);
    ASSERT_EQ(TIFFGetField(ct, TIFFTAG_IMAGELENGTH, &length), 1);
    std::vector<uint8_t> crow(static_cast<size_t>(TIFFScanlineSize(ct)));
    std::vector<uint8_t> srow(static_cast<size_t>(TIFFScanlineSize(st)));
    ASSERT_GE(srow.size(), static_cast<size_t>(width));
    size_t mismatches = 0;
    for (uint16_t sample = 0; sample < 3; sample++)
    {
        for (uint32_t row = 0; row < length; row++)
        {
            ASSERT_EQ(TIFFReadScanline(ct, crow.data(), row, 0), 1);
            ASSERT_EQ(TIFFReadScanline(st, srow.data(), row, sample), 1)
                << "row " << row << " sample " << sample;
            for (uint32_t x = 0; x < width; x++)
            {
                if (srow[x] != crow[static_cast<size_t>(x) * 3 + sample])
                {
                    mismatches++;
                }
            }
        }
    }
    EXPECT_EQ(mismatches, 0u);
    TIFFClose(st);
    TIFFClose(ct);
}

TEST(Pal2RgbConvert, CorruptInputFailsWithoutOutput)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW support is not configured";
    }
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_pal2rgb_corrupt_in.tif");
    const std::string out = scratch.add("tool_pal2rgb_corrupt_out.tif");
    constexpr uint32_t kSide = 64;
    uint64_t stripOffset = 0;
    uint64_t stripSize = 0;
    {
        TIFF *tif = TIFFOpen(in.c_str(), "w");
        ASSERT_NE(tif, nullptr);
        std::vector<uint16_t> map(256);
        for (size_t i = 0; i < map.size(); i++)
        {
            map[i] = static_cast<uint16_t>(i * 257);
        }
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kSide);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kSide);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_PALETTE);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kSide);
        TIFFSetField(tif, TIFFTAG_COLORMAP, map.data(), map.data(), map.data());
        std::vector<uint8_t> row(kSide);
        for (uint32_t y = 0; y < kSide; y++)
        {
            for (uint32_t x = 0; x < kSide; x++)
            {
                row[x] = static_cast<uint8_t>(x * 3 + y);
            }
            ASSERT_EQ(TIFFWriteScanline(tif, row.data(), y, 0), 1);
        }
        ASSERT_EQ(TIFFWriteDirectory(tif), 1);
        ASSERT_EQ(TIFFSetDirectory(tif, 0), 1);
        stripOffset = TIFFGetStrileOffset(tif, 0);
        stripSize = TIFFGetStrileByteCount(tif, 0);
        TIFFClose(tif);
    }
    ASSERT_GT(stripSize, 8u);
    {
        /* Overwrite the LZW codes after the first few with all-ones
         * codes, which the decoder rejects. */
        std::FILE *f = std::fopen(in.c_str(), "r+b");
        ASSERT_NE(f, nullptr);
        ASSERT_EQ(std::fseek(f, static_cast<long>(stripOffset + 4), SEEK_SET),
                  0);
        const std::vector<uint8_t> junk(static_cast<size_t>(stripSize - 4),
                                        0xff);
        ASSERT_EQ(std::fwrite(junk.data(), 1, junk.size(), f), junk.size());
        ASSERT_EQ(std::fclose(f), 0);
    }
    for (const char *config : {"contig", "separate"})
    {
        const ToolResult result = runTool("pal2rgb", {"-p", config, in, out});
        EXPECT_EQ(result.exitCode, 1) << config << ": " << result.errors;
        EXPECT_FALSE(result.signalled);
        EXPECT_FALSE(result.errors.empty());
        EXPECT_FALSE(tifftest::fileExists(out)) << config;
    }
}

TEST(Pal2RgbConvert, CompressionOption)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW support is not configured";
    }
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_pal2rgb_lzw_out.tif");
    runPal2RgbOk({"-c", "lzw", imagePath("palette-1c-8b.tiff"), out});
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_LZW);
    expectSamePixelsAsSource(out);
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Pal2RgbCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {{"-C", "8x"},
                                                         {"-r", "abc"},
                                                         {"-c", "lzw:x2"},
                                                         {"-c", "zip:65536"},
                                                         {"-c", "jpeg:9o"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("pal2rgb", argv), 1,
                                         tifftest::Stream::Err, kUsage))
            << args[0] << " " << args[1];
    }
}
