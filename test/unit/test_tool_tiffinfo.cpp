/*
 * Black-box tests of the tiffinfo command-line tool (tools/tiffinfo.c).
 *
 * The tool is run as a child process through tool_runner.h, and the tests
 * pin the exit status and the discriminating lines of its standard output
 * and standard error.  Input files are written with libtiff (or
 * hand-assembled with RawTiff where the writer would refuse to produce
 * them) in the test's working directory, and removed after each test.
 *
 * The tests characterise current behaviour; where it is surprising, a
 * "Surprise:" comment records the fact rather than silently encoding it
 * as desirable.  Diagnostics arrive on the child's standard error, not
 * through the library's handlers, so the tests assert on
 * ToolResult::errors directly, using discriminating substrings rather
 * than whole-stream equality (the exact wording of diagnostics is not
 * part of the tool's interface, and a sanitizer-instrumented build must
 * pass the same assertions as a plain one).
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_image_compare.h"
#include "tiff_test_support.h"
#include "tiffio.h"
#include "tool_runner.h"

using tifftest::ErrorCapture;
using tifftest::RawTiff;
using tifftest::ToolResult;

namespace
{

ToolResult runTiffinfo(const std::vector<std::string> &args)
{
    return tifftest::runTool("tiffinfo", args);
}

/* Removes the named file on destruction, so that each test cleans up its
 * input files even when an assertion fails. */
class TempFile
{
  public:
    explicit TempFile(std::string path) : path_(std::move(path)) {}
    ~TempFile() { std::remove(path_.c_str()); }
    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    const std::string &path() const { return path_; }

  private:
    std::string path_;
};

struct TiffCloser
{
    void operator()(TIFF *tif) const
    {
        if (tif != nullptr)
        {
            TIFFClose(tif);
        }
    }
};
using TiffPtr = std::unique_ptr<TIFF, TiffCloser>;

/* Whether `line` occurs in `text` as a complete line. */
bool hasLine(const std::string &text, const std::string &line)
{
    const std::string padded = "\n" + text;
    return padded.find("\n" + line + "\n") != std::string::npos;
}

/* Expect each of `lines` to occur as a complete line, in the given order. */
void expectLinesInOrder(const std::string &text,
                        const std::vector<std::string> &lines)
{
    const std::string padded = "\n" + text;
    size_t pos = 0;
    for (const std::string &line : lines)
    {
        const std::string needle = "\n" + line + "\n";
        const size_t at = padded.find(needle, pos);
        EXPECT_NE(at, std::string::npos)
            << "complete line not found in order: \"" << line << "\"\noutput:\n"
            << text;
        if (at == std::string::npos)
        {
            return;
        }
        pos = at + 1;
    }
}

/* Expect each of `pieces` to occur as a substring, in the given order. */
void expectInOrder(const std::string &text,
                   const std::vector<std::string> &pieces)
{
    size_t pos = 0;
    for (const std::string &piece : pieces)
    {
        const size_t at = text.find(piece, pos);
        EXPECT_NE(at, std::string::npos)
            << "substring not found in order: \"" << piece << "\"\noutput:\n"
            << text;
        if (at == std::string::npos)
        {
            return;
        }
        pos = at + piece.size();
    }
}

size_t countOf(const std::string &text, const std::string &piece)
{
    size_t count = 0;
    for (size_t pos = text.find(piece); pos != std::string::npos;
         pos = text.find(piece, pos + piece.size()))
    {
        count++;
    }
    return count;
}

/* Set the tags of an 8-bit single-sample greyscale image. */
void setGreyFields(TIFF *tif, uint32_t width, uint32_t length,
                   uint32_t rowsPerStrip)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE}), 1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}),
        1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
}

/*
 * Write a width x length 8-bit greyscale image, one byte per pixel.
 * `extra` may set further fields before the pixel data is written.
 */
void writeGreyFile(const std::string &path, uint32_t width, uint32_t length,
                   uint32_t rowsPerStrip, const std::vector<uint8_t> &pixels,
                   const std::function<void(TIFF *)> &extra = nullptr)
{
    ASSERT_EQ(pixels.size(), size_t{width} * length);
    ErrorCapture cap;
    TiffPtr tif(TIFFOpenExt(path.c_str(), "w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(
        setGreyFields(tif.get(), width, length, rowsPerStrip));
    if (extra)
    {
        extra(tif.get());
    }
    std::vector<uint8_t> row(width);
    for (uint32_t y = 0; y < length; y++)
    {
        std::copy_n(pixels.begin() + size_t{y} * width, width, row.begin());
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), y, 0), 1);
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
}

/* Write arbitrary bytes (a RawTiff image, or a non-TIFF file). */
void writeBytes(const std::string &path, const std::vector<uint8_t> &bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    ASSERT_FALSE(out.fail());
}

/* Write a file of 1-row greyscale directories with the given widths. */
void writeMultiDirFile(const std::string &path,
                       const std::vector<uint32_t> &widths)
{
    ErrorCapture cap;
    TiffPtr tif(TIFFOpenExt(path.c_str(), "w", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t width : widths)
    {
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), width, 1, 1));
        std::vector<uint8_t> row(width, 0x40);
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
}

/* A two-strip greyscale file whose strip offsets point past end of file. */
void writeCorruptStripFile(const std::string &path)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {4}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {2}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {100000, 100004}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {4, 4}),
    });
    writeBytes(path, raw.bytes());
}

/* The decimal value of the first "  Rows/Strip: N" line, or -1. */
long rowsPerStripOf(const std::string &text)
{
    const std::string key = "  Rows/Strip: ";
    const size_t at = text.find(key);
    if (at == std::string::npos)
    {
        return -1;
    }
    return std::strtol(text.c_str() + at + key.size(), nullptr, 10);
}

/* The "(decimal)" directory offsets of each directory header, in order. */
std::vector<uint64_t> directoryOffsets(const std::string &text)
{
    std::vector<uint64_t> offsets;
    const std::string key = "TIFF Directory at offset 0x";
    for (size_t pos = text.find(key); pos != std::string::npos;
         pos = text.find(key, pos + key.size()))
    {
        const size_t open = text.find('(', pos);
        if (open == std::string::npos)
        {
            break;
        }
        offsets.push_back(std::strtoull(text.c_str() + open + 1, nullptr, 10));
    }
    return offsets;
}

/* ===================================================================
 * Usage and exit contract
 * =================================================================== */

TEST(TiffinfoUsage, NoArgumentsFailsWithUsageOnStderr)
{
    const ToolResult result = runTiffinfo({});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.output.empty()) << "stdout was: " << result.output;
    EXPECT_NE(result.errors.find("LIBTIFF, Version"), std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("usage: tiffinfo [options] input..."),
              std::string::npos)
        << result.errors;
    EXPECT_NE(result.errors.find("Display information about TIFF files"),
              std::string::npos)
        << result.errors;
}

TEST(TiffinfoUsage, HelpOptionPrintsUsageOnStdoutAndSucceeds)
{
    const ToolResult result = runTiffinfo({"-h"});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_NE(result.output.find("LIBTIFF, Version"), std::string::npos);
    EXPECT_NE(result.output.find("usage: tiffinfo [options] input..."),
              std::string::npos);
    EXPECT_NE(result.output.find(" -s\t\tdisplay strip offsets and byte "
                                 "counts"),
              std::string::npos)
        << result.output;
    EXPECT_NE(result.output.find(" -h\t\tdisplay this help and exit"),
              std::string::npos)
        << result.output;
}

TEST(TiffinfoUsage, UnknownOptionFailsWithUsage)
{
    const ToolResult result = runTiffinfo({"-Q", "whatever.tif"});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.output.empty()) << "stdout was: " << result.output;
    /* getopt()'s own message wording differs between platforms; the
     * usage text that follows it is the tool's own. */
    EXPECT_NE(result.errors.find("usage: tiffinfo [options] input..."),
              std::string::npos)
        << result.errors;
}

TEST(TiffinfoUsage, RemovedOptionsFailWithUsage)
{
    /* Regression test for #1019: -S, -l, -m and -v were accepted and
     * silently ignored, as remnants of historical options. */
    for (const char *opt : {"-S", "-l", "-m", "-v"})
    {
        const ToolResult result = runTiffinfo({opt, "whatever.tif"});
        EXPECT_EQ(result.exitCode, 1) << opt;
        EXPECT_FALSE(result.signalled) << opt;
        EXPECT_TRUE(result.output.empty()) << opt << ": " << result.output;
        EXPECT_NE(result.errors.find("usage: tiffinfo [options] input..."),
                  std::string::npos)
            << opt << ": " << result.errors;
    }
}

TEST(TiffinfoUsage, BadOptionArgumentsFailWithUsage)
{
    const ToolResult badOrder = runTiffinfo({"-f", "bogus", "whatever.tif"});
    EXPECT_EQ(badOrder.exitCode, 1);
    EXPECT_TRUE(badOrder.output.empty()) << badOrder.output;
    EXPECT_NE(badOrder.errors.find("usage: tiffinfo"), std::string::npos)
        << badOrder.errors;

    const ToolResult badLimit = runTiffinfo({"-M", "junk", "whatever.tif"});
    EXPECT_EQ(badLimit.exitCode, 1);
    EXPECT_TRUE(badLimit.output.empty()) << badLimit.output;
    EXPECT_NE(badLimit.errors.find("usage: tiffinfo"), std::string::npos)
        << badLimit.errors;

    const ToolResult negativeLimit = runTiffinfo({"-M", "-1", "whatever.tif"});
    EXPECT_EQ(negativeLimit.exitCode, 1);
    EXPECT_TRUE(negativeLimit.output.empty()) << negativeLimit.output;
    EXPECT_NE(negativeLimit.errors.find("usage: tiffinfo"), std::string::npos)
        << negativeLimit.errors;
}

TEST(TiffinfoUsage, MissingFileFailsWithDiagnostic)
{
    const ToolResult result = runTiffinfo({"tiffinfo-does-not-exist.tif"});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.output.empty()) << "stdout was: " << result.output;
    EXPECT_NE(result.errors.find("tiffinfo-does-not-exist.tif"),
              std::string::npos)
        << result.errors;
    /* POSIX TIFFOpen() reports strerror(ENOENT); the Win32 file I/O
     * path reports a plain "Cannot open". */
    const bool explained =
        result.errors.find("No such file or directory") != std::string::npos ||
        result.errors.find("Cannot open") != std::string::npos;
    EXPECT_TRUE(explained) << result.errors;
}

TEST(TiffinfoUsage, NonTiffInputFailsWithDiagnostic)
{
    TempFile file("tiffinfo-not-a-tiff.tif");
    const std::string text = "This is not a TIFF file at all.\n";
    ASSERT_NO_FATAL_FAILURE(
        writeBytes(file.path(), {text.begin(), text.end()}));

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.output.empty()) << "stdout was: " << result.output;
    /* "Not a TIFF file" or "Not a TIFF or MDI file", depending on
     * whether the build configures MDI support. */
    EXPECT_NE(result.errors.find("Not a TIFF"), std::string::npos)
        << result.errors;
    /* The magic number reported is the one read from the file ("Th"). */
    EXPECT_NE(result.errors.find("bad magic number 26708 (0x6854)"),
              std::string::npos)
        << result.errors;
}

/* ===================================================================
 * Default listing
 * =================================================================== */

TEST(TiffinfoListing, GreyscaleListingPrintsExpectedLines)
{
    TempFile file("tiffinfo-grey.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x00, 0x11, 0x22, 0x33},
                      [](TIFF *tif)
                      {
                          ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT,
                                                 uint16_t{SAMPLEFORMAT_UINT}),
                                    1);
                      }));

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_NE(result.output.find("TIFF Directory at offset 0x"),
              std::string::npos)
        << result.output;
    expectLinesInOrder(result.output,
                       {
                           "=== TIFF directory 0 ===",
                           "  Image Width: 4 Image Length: 1",
                           "  Bits/Sample: 8",
                           "  Sample Format: unsigned integer",
                           "  Compression Scheme: None",
                           "  Photometric Interpretation: min-is-black",
                           "  Samples/Pixel: 1",
                           "  Rows/Strip: 1",
                           "  Planar Configuration: single image plane",
                       });
    /* The data is not read, let alone dumped, without -d/-D. */
    EXPECT_EQ(result.output.find("Strip 0:"), std::string::npos);
}

TEST(TiffinfoListing, RgbListingPrintsExpectedLines)
{
    TempFile file("tiffinfo-rgb.tif");
    {
        ErrorCapture cap;
        TiffPtr tif(TIFFOpenExt(file.path().c_str(), "w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{2}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{2}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{3}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               uint16_t{PHOTOMETRIC_RGB}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               uint16_t{COMPRESSION_NONE}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                               uint16_t{PLANARCONFIG_CONTIG}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, uint32_t{2}),
                  1);
        uint8_t row[6] = {10, 20, 30, 40, 50, 60};
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row, 0, 0), 1);
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row, 1, 0), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
    }

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output,
                       {
                           "=== TIFF directory 0 ===",
                           "  Image Width: 2 Image Length: 2",
                           "  Bits/Sample: 8",
                           "  Compression Scheme: None",
                           "  Photometric Interpretation: RGB color",
                           "  Samples/Pixel: 3",
                           "  Rows/Strip: 2",
                           "  Planar Configuration: single image plane",
                       });
}

TEST(TiffinfoListing, SamplesPerPixelIsPrintedInHexadecimal)
{
    /*
     * Surprise: TIFFPrintDirectory() (libtiff/tif_print.c, the
     * "Samples/Pixel" line) prints the samples-per-pixel count with
     * PRIx16, so a 16-sample image is listed as "Samples/Pixel: 10"
     * with no indication of the base.  Every other count in the listing
     * is decimal.
     */
    TempFile file("tiffinfo-spp16.tif");
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const std::vector<uint8_t> pixel(16, 0x7F);
    const uint64_t data = raw.addData(pixel.data(), pixel.size());
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {1}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE,
                       {8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {16}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {16}),
    });
    ASSERT_NO_FATAL_FAILURE(writeBytes(file.path(), raw.bytes()));

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(hasLine(result.output, "  Samples/Pixel: 10")) << result.output;
    /* The reader warns that the extra channels have no ExtraSamples tag;
     * the warning is incidental to this test. */
}

/* ===================================================================
 * Information options
 * =================================================================== */

TEST(TiffinfoOptions, StripsOptionListsOffsetsAndByteCounts)
{
    TempFile file("tiffinfo-strips.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 2, 1, {0, 1, 2, 3, 4, 5, 6, 7}));

    const ToolResult plain = runTiffinfo({file.path()});
    EXPECT_EQ(plain.exitCode, 0);
    EXPECT_EQ(plain.output.find(" Strips:"), std::string::npos) << plain.output;

    const ToolResult result = runTiffinfo({"-s", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    /* The pixel data is written from offset 8, directly after the header:
     * strip 0 at offset 8 and strip 1 at offset 12, 4 bytes each. */
    expectLinesInOrder(result.output, {
                                          "  2 Strips:",
                                          "      0: [       8,        4]",
                                          "      1: [      12,        4]",
                                      });
}

TEST(TiffinfoOptions, ColormapOptionPrintsEntries)
{
    TempFile file("tiffinfo-palette.tif");
    {
        ErrorCapture cap;
        TiffPtr tif(TIFFOpenExt(file.path().c_str(), "w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), 2, 1, 1));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               uint16_t{PHOTOMETRIC_PALETTE}),
                  1);
        std::vector<uint16_t> red(256), green(256), blue(256);
        red[0] = 1;
        green[0] = 2;
        blue[0] = 3;
        red[1] = 1000;
        green[1] = 2000;
        blue[1] = 3000;
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, red.data(),
                               green.data(), blue.data()),
                  1);
        uint8_t row[2] = {0, 1};
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row, 0, 0), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
    }

    const ToolResult plain = runTiffinfo({file.path()});
    EXPECT_EQ(plain.exitCode, 0);
    EXPECT_TRUE(hasLine(plain.output, "  Color Map: (present)"))
        << plain.output;

    const ToolResult result = runTiffinfo({"-c", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    /* Note the trailing space after "Color Map:". */
    expectInOrder(result.output, {
                                     "  Color Map: \n",
                                     "       0:     1     2     3\n",
                                     "       1:  1000  2000  3000\n",
                                 });
    EXPECT_FALSE(hasLine(result.output, "  Color Map: (present)"));
}

TEST(TiffinfoOptions, DecodedDataDumpShowsStripBytes)
{
    TempFile file("tiffinfo-decoded.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x00, 0x11, 0x22, 0x33}));

    const ToolResult result = runTiffinfo({"-d", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output, {
                                          "  Image Width: 4 Image Length: 1",
                                          "Strip 0:",
                                          " 00 11 22 33",
                                      });
}

TEST(TiffinfoOptions, ReadDataOnlyOptionProducesNoDump)
{
    TempFile file("tiffinfo-readonly.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x00, 0x11, 0x22, 0x33}));

    const ToolResult result = runTiffinfo({"-D", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_TRUE(hasLine(result.output, "  Image Width: 4 Image Length: 1"));
    EXPECT_EQ(result.output.find("Strip 0:"), std::string::npos)
        << result.output;
}

TEST(TiffinfoOptions, RawDataDumpShowsRawBytes)
{
    TempFile file("tiffinfo-raw.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x00, 0x11, 0x22, 0x33}));

    const ToolResult result = runTiffinfo({"-r", "-d", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    /* The raw dump indents the bytes one further than the decoded dump. */
    expectLinesInOrder(result.output, {
                                          "Strip 0:",
                                          "  00 11 22 33",
                                      });
}

TEST(TiffinfoOptions, RawDataDumpInWords)
{
    TempFile file("tiffinfo-words.tif");
    /* Byte-symmetric pairs, so the dumped words do not depend on the
     * endianness of the host running the tool. */
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x11, 0x11, 0x22, 0x22}));

    const ToolResult result = runTiffinfo({"-r", "-d", "-w", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output, {
                                          "Strip 0:",
                                          "  1111 2222",
                                      });
}

TEST(TiffinfoOptions, FillOrderOverrideBitReversesRawDump)
{
    TempFile file("tiffinfo-fillorder.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 4, 1, 1, {0x01, 0x80, 0xF0, 0x0F}));

    /* The file's fill order is the default msb-to-lsb; forcing lsb2msb
     * makes the raw dump bit-reverse each byte and say so. */
    const ToolResult result =
        runTiffinfo({"-r", "-d", "-f", "lsb2msb", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output, {
                                          "Strip 0: (bit reversed)",
                                          "  80 01 0f f0",
                                      });

    /* Forcing the order the file already has does not reverse. */
    const ToolResult same =
        runTiffinfo({"-r", "-d", "-f", "msb2lsb", file.path()});
    EXPECT_EQ(same.exitCode, 0);
    EXPECT_EQ(same.output.find("(bit reversed)"), std::string::npos)
        << same.output;
    EXPECT_TRUE(hasLine(same.output, "  01 80 f0 0f")) << same.output;
}

TEST(TiffinfoOptions, StripChoppingOptionSplitsLargeStrips)
{
    TempFile file("tiffinfo-chop.tif");
    ASSERT_NO_FATAL_FAILURE(writeGreyFile(
        file.path(), 256, 64, 64, std::vector<uint8_t>(256 * 64, 0x55)));

    /* What the library's own strip chopping produces for this file; skip
     * when the build has chopping disabled. */
    uint32_t choppedRows = 0;
    {
        TiffPtr tif(TIFFOpen(file.path().c_str(), "rC"));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_ROWSPERSTRIP,
                                        &choppedRows),
                  1);
    }
    if (choppedRows == 64)
    {
        GTEST_SKIP() << "strip chopping not enabled in this build";
    }

    const ToolResult plain = runTiffinfo({file.path()});
    EXPECT_EQ(plain.exitCode, 0);
    EXPECT_TRUE(hasLine(plain.output, "  Rows/Strip: 64")) << plain.output;

    const ToolResult chopped = runTiffinfo({"-z", file.path()});
    EXPECT_EQ(chopped.exitCode, 0);
    EXPECT_TRUE(chopped.errors.empty()) << "stderr was: " << chopped.errors;
    EXPECT_TRUE(
        hasLine(chopped.output, "  Rows/Strip: " + std::to_string(choppedRows)))
        << chopped.output;
    EXPECT_LT(rowsPerStripOf(chopped.output), 64);
}

TEST(TiffinfoOptions, UnknownTagWarningOnlyWithOption)
{
    TempFile file("tiffinfo-unknown-tag.tif");
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint8_t pixel = 0x11;
    const uint64_t data = raw.addData(&pixel, 1);
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {1}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {1}),
        raw.entryShort(60000, {7}), /* no such registered tag */
    });
    ASSERT_NO_FATAL_FAILURE(writeBytes(file.path(), raw.bytes()));

    const ToolResult quiet = runTiffinfo({file.path()});
    EXPECT_EQ(quiet.exitCode, 0);
    EXPECT_TRUE(quiet.errors.empty()) << "stderr was: " << quiet.errors;

    const ToolResult warned = runTiffinfo({"-W", file.path()});
    EXPECT_EQ(warned.exitCode, 0);
    EXPECT_NE(warned.errors.find("Unknown field with tag 60000"),
              std::string::npos)
        << warned.errors;
    /* The unknown tag is still listed (as "Tag 60000") either way. */
    EXPECT_EQ(quiet.output, warned.output);
}

TEST(TiffinfoOptions, MemoryLimitBlocksOversizeStripRead)
{
    /* A single 2 MiB strip (2048 x 1024 x 8-bit). */
    TempFile file("tiffinfo-memlimit.tif");
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(file.path(), 2048, 1024, 1024,
                      std::vector<uint8_t>(size_t{2048} * 1024, 0)));

    const ToolResult blocked = runTiffinfo({"-M", "1", "-D", file.path()});
    EXPECT_NE(blocked.errors.find("over memory limit"), std::string::npos)
        << blocked.errors;
    EXPECT_TRUE(hasLine(blocked.output, "  Image Width: 2048 Image Length: "
                                        "1024"));
    /* Regression test for #1035: the refused read used to exit 0. */
    EXPECT_EQ(blocked.exitCode, 1);

    /* The raw data read path refuses the same strip. */
    const ToolResult blockedRaw =
        runTiffinfo({"-M", "1", "-r", "-D", file.path()});
    EXPECT_NE(blockedRaw.errors.find("over memory limit"), std::string::npos)
        << blockedRaw.errors;
    EXPECT_EQ(blockedRaw.exitCode, 1);

    const ToolResult allowed = runTiffinfo({"-M", "4", "-D", file.path()});
    EXPECT_EQ(allowed.exitCode, 0);
    EXPECT_TRUE(allowed.errors.empty()) << "stderr was: " << allowed.errors;

    const ToolResult unlimited = runTiffinfo({"-M", "0", "-D", file.path()});
    EXPECT_EQ(unlimited.exitCode, 0);
    EXPECT_TRUE(unlimited.errors.empty()) << "stderr was: " << unlimited.errors;
}

TEST(TiffinfoOptions, JpegTablesOptionIsANoOpForModernJpeg)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }

    TempFile file("tiffinfo-jpeg.tif");
    {
        ErrorCapture cap;
        TiffPtr tif(TIFFOpenExt(file.path().c_str(), "w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), 16, 16, 16));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               uint16_t{COMPRESSION_JPEG}),
                  1);
        std::vector<uint8_t> row(16, 0x80);
        for (uint32_t y = 0; y < 16; y++)
        {
            ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), y, 0), 1);
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
    }

    const ToolResult plain = runTiffinfo({file.path()});
    EXPECT_EQ(plain.exitCode, 0);
    EXPECT_TRUE(hasLine(plain.output, "  Compression Scheme: JPEG"))
        << plain.output;
    EXPECT_NE(plain.output.find("  JPEG Tables: ("), std::string::npos)
        << plain.output;

    /*
     * Surprise: -j ("show JPEG tables") makes no difference for the
     * modern JPEG codec: its printdir hook (JPEGPrintDir in
     * libtiff/tif_jpeg.c) ignores the TIFFPRINT_JPEG* flags and prints
     * the tables' size whenever the field is present, so the two
     * listings are identical.  The flags only ever mattered to the
     * old-style JPEG codec.
     */
    const ToolResult tables = runTiffinfo({"-j", file.path()});
    EXPECT_EQ(tables.exitCode, 0);
    EXPECT_EQ(tables.output, plain.output);
}

/* ===================================================================
 * Directory traversal and selection
 * =================================================================== */

TEST(TiffinfoDirectories, MultiDirectoryFileListsEveryDirectory)
{
    TempFile file("tiffinfo-multidir.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4, 5, 6}));

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output, {
                                          "=== TIFF directory 0 ===",
                                          "  Image Width: 4 Image Length: 1",
                                          "=== TIFF directory 1 ===",
                                          "  Image Width: 5 Image Length: 1",
                                          "=== TIFF directory 2 ===",
                                          "  Image Width: 6 Image Length: 1",
                                      });
    EXPECT_EQ(countOf(result.output, "=== TIFF directory"), 3u);
}

TEST(TiffinfoDirectories, NumericOptionSelectsOneDirectory)
{
    TempFile file("tiffinfo-dirnum.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4, 5, 6}));

    const ToolResult result = runTiffinfo({"-1", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_TRUE(hasLine(result.output, "  Image Width: 5 Image Length: 1"))
        << result.output;
    EXPECT_EQ(result.output.find("Image Width: 4"), std::string::npos);
    EXPECT_EQ(result.output.find("Image Width: 6"), std::string::npos);
    /* Surprise: with a selected directory the "=== TIFF directory N ==="
     * banner is not printed, so the output does not say which directory
     * it shows. */
    EXPECT_EQ(result.output.find("=== TIFF directory"), std::string::npos)
        << result.output;
}

TEST(TiffinfoDirectories, OutOfRangeDirectoryNumberFailsWithDiagnostic)
{
    TempFile file("tiffinfo-dirrange.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4, 5, 6}));

    /* Regression test for #1018: selecting a directory past the end of
     * the chain used to print nothing at all and exit 0. */
    const ToolResult result = runTiffinfo({"-9", file.path()});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.output.empty()) << "stdout was: " << result.output;
    EXPECT_NE(result.errors.find("Directory 9 does not exist"),
              std::string::npos)
        << result.errors;
}

TEST(TiffinfoDirectories, MultiDigitDirectoryNumberSelectsOneDirectory)
{
    TempFile file("tiffinfo-dirmulti.tif");
    std::vector<uint32_t> widths;
    for (uint32_t w = 1; w <= 13; w++)
    {
        widths.push_back(w);
    }
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), widths));

    const ToolResult result = runTiffinfo({"-12", file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_TRUE(hasLine(result.output, "  Image Width: 13 Image Length: 1"))
        << result.output;
    EXPECT_EQ(countOf(result.output, "Image Width:"), 1u) << result.output;

    /* Digits in separate arguments are separate numbers: the last wins. */
    const ToolResult last = runTiffinfo({"-12", "-3", file.path()});
    EXPECT_EQ(last.exitCode, 0);
    EXPECT_TRUE(hasLine(last.output, "  Image Width: 4 Image Length: 1"))
        << last.output;
    EXPECT_EQ(countOf(last.output, "Image Width:"), 1u) << last.output;

    /* A digit after another option letter in the same argument. */
    const ToolResult combined = runTiffinfo({"-s10", file.path()});
    EXPECT_EQ(combined.exitCode, 0);
    EXPECT_TRUE(hasLine(combined.output, "  Image Width: 11 Image Length: 1"))
        << combined.output;
    EXPECT_NE(combined.output.find("  1 Strips:"), std::string::npos)
        << combined.output;
}

TEST(TiffinfoDirectories, DirectoryNumberAfterFileNameSelectsOneDirectory)
{
    TempFile file("tiffinfo-dirafter.tif");
    std::vector<uint32_t> widths;
    for (uint32_t w = 1; w <= 13; w++)
    {
        widths.push_back(w);
    }
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), widths));

    /* Only a permuting getopt() (glibc) accepts options after an operand;
     * the others stop at the file name and take "-1" as a second file. */
    const ToolResult probe = runTiffinfo({file.path(), "-1"});
    if (probe.exitCode != 0)
    {
        GTEST_SKIP() << "getopt() does not permute arguments";
    }
    EXPECT_TRUE(hasLine(probe.output, "  Image Width: 2 Image Length: 1"))
        << probe.output;

    /* Regression test: glibc skips the operand before returning the first
     * digit, which was taken as the last letter of its argument, so this
     * selected directory 2. */
    const ToolResult result = runTiffinfo({file.path(), "-12"});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_TRUE(hasLine(result.output, "  Image Width: 13 Image Length: 1"))
        << result.output;
    EXPECT_EQ(countOf(result.output, "Image Width:"), 1u) << result.output;

    const ToolResult combined = runTiffinfo({file.path(), "-s10"});
    EXPECT_EQ(combined.exitCode, 0);
    EXPECT_TRUE(hasLine(combined.output, "  Image Width: 11 Image Length: 1"))
        << combined.output;
    EXPECT_NE(combined.output.find("  1 Strips:"), std::string::npos)
        << combined.output;
}

TEST(TiffinfoDirectories, TooLargeDirectoryNumberIsRejected)
{
    TempFile file("tiffinfo-dirhuge.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4}));

    /* Regression test for #965: the number used to be parsed with atoi()
     * and could overflow before being cast to tdir_t. */
    for (const char *arg :
         {"-99999999", "-4294967296", "-99999999999999999999"})
    {
        const ToolResult result = runTiffinfo({arg, file.path()});
        EXPECT_EQ(result.exitCode, 1) << arg;
        EXPECT_FALSE(result.signalled) << arg;
        EXPECT_TRUE(result.output.empty()) << arg << ": " << result.output;
        EXPECT_NE(result.errors.find("Directory number is too large"),
                  std::string::npos)
            << arg << ": " << result.errors;
    }
}

TEST(TiffinfoDirectories, OffsetOptionSelectsDirectoryByOffset)
{
    TempFile file("tiffinfo-diroff.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4, 5, 6}));

    /* Learn directory 1's offset from the full listing. */
    const ToolResult full = runTiffinfo({file.path()});
    const std::vector<uint64_t> offsets = directoryOffsets(full.output);
    ASSERT_EQ(offsets.size(), 3u) << full.output;

    const ToolResult result =
        runTiffinfo({"-o", std::to_string(offsets[1]), file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    EXPECT_TRUE(hasLine(result.output, "  Image Width: 5 Image Length: 1"))
        << result.output;
    EXPECT_EQ(result.output.find("Image Width: 4"), std::string::npos);
    EXPECT_EQ(result.output.find("=== TIFF directory"), std::string::npos);
}

TEST(TiffinfoDirectories, UnreadableOffsetFailsWithDiagnostic)
{
    TempFile file("tiffinfo-badoff.tif");
    ASSERT_NO_FATAL_FAILURE(writeMultiDirFile(file.path(), {4, 5, 6}));

    /* Regression test for #1018: an offset past the end of the file. */
    const ToolResult result = runTiffinfo({"-o", "1000000", file.path()});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_EQ(result.output.find("Image Width:"), std::string::npos)
        << result.output;
    EXPECT_NE(result.errors.find("Cannot read directory at offset 1000000"),
              std::string::npos)
        << result.errors;
}

TEST(TiffinfoDirectories, ExifAndGpsDirectoriesArePrinted)
{
    TempFile file("tiffinfo-exif.tif");
    {
        ErrorCapture cap;
        TiffPtr tif(TIFFOpenExt(file.path().c_str(), "w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), 4, 1, 1));
        uint8_t pixels[4] = {1, 2, 3, 4};
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, pixels, 4), 4);
        /* Placeholder pointers, then the custom directories, then the
         * real pointers (the TIFFCustomDirectory(3tiff) sequence). */
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_EXIFIFD, uint64_t{0}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_GPSIFD, uint64_t{0}), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

        ASSERT_EQ(TIFFCreateEXIFDirectory(tif.get()), 0);
        const uint8_t exifVersion[4] = {'0', '2', '3', '1'};
        ASSERT_EQ(TIFFSetField(tif.get(), EXIFTAG_EXIFVERSION, exifVersion), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), EXIFTAG_EXPOSURETIME, 0.125), 1);
        uint64_t exifOff = 0;
        ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &exifOff), 1);

        ASSERT_EQ(TIFFCreateGPSDirectory(tif.get()), 0);
        const uint8_t gpsVersion[4] = {2, 3, 0, 0};
        ASSERT_EQ(TIFFSetField(tif.get(), GPSTAG_VERSIONID, gpsVersion), 1);
        uint64_t gpsOff = 0;
        ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &gpsOff), 1);

        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_EXIFIFD, exifOff), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_GPSIFD, gpsOff), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
    }

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    /* Note the trailing space in the two banner lines. */
    expectLinesInOrder(result.output,
                       {
                           "=== TIFF directory 0 ===",
                           "  Image Width: 4 Image Length: 1",
                           "--- EXIF directory within directory 0 ",
                           "  ExifVersion: 0x30,0x32,0x33,0x31",
                           "--- GPS directory within directory 0 ",
                           "  VersionID: 2,3,0,0",
                       });
    EXPECT_TRUE(hasLine(result.output, "  ExposureTime: 0.125000"))
        << result.output;
}

TEST(TiffinfoDirectories, SubIfdChainIsPrinted)
{
    TempFile file("tiffinfo-subifd.tif");
    {
        ErrorCapture cap;
        TiffPtr tif(TIFFOpenExt(file.path().c_str(), "w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), 4, 1, 1));
        uint64_t subOffsets[1] = {0};
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SUBIFD, uint16_t{1}, subOffsets),
            1);
        uint8_t mainPixels[4] = {1, 2, 3, 4};
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, mainPixels, 4), 4);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        /* The next directory written becomes the SubIFD, and the library
         * patches the main directory's SubIFD offset. */
        ASSERT_NO_FATAL_FAILURE(setGreyFields(tif.get(), 2, 1, 1));
        uint8_t subPixels[2] = {9, 8};
        ASSERT_EQ(TIFFWriteEncodedStrip(tif.get(), 0, subPixels, 2), 2);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
    }

    const ToolResult result = runTiffinfo({file.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectInOrder(result.output,
                  {
                      "=== TIFF directory 0 ===",
                      "  Image Width: 4 Image Length: 1",
                      "  SubIFD Offsets:",
                      "--- SubIFD image descriptor tag within TIFF directory "
                      "0 with array of 1 SubIFD chains ---",
                      "--- SubIFD 0 of chain 0 at offset 0x",
                      "  Image Width: 2 Image Length: 1",
                  });
    /* The SubIFD is not part of the main chain. */
    EXPECT_EQ(result.output.find("=== TIFF directory 1 ==="), std::string::npos)
        << result.output;
}

/* ===================================================================
 * Multiple inputs and robustness
 * =================================================================== */

TEST(TiffinfoRobustness, MultipleFilesAreListedInOrder)
{
    TempFile first("tiffinfo-multi-a.tif");
    TempFile second("tiffinfo-multi-b.tif");
    ASSERT_NO_FATAL_FAILURE(writeGreyFile(first.path(), 4, 1, 1, {1, 2, 3, 4}));
    ASSERT_NO_FATAL_FAILURE(
        writeGreyFile(second.path(), 5, 1, 1, {1, 2, 3, 4, 5}));

    const ToolResult result = runTiffinfo({first.path(), second.path()});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.errors.empty()) << "stderr was: " << result.errors;
    expectLinesInOrder(result.output, {
                                          "File " + first.path() + ":",
                                          "  Image Width: 4 Image Length: 1",
                                          "File " + second.path() + ":",
                                          "  Image Width: 5 Image Length: 1",
                                      });
}

TEST(TiffinfoRobustness, FailingFileAmongMultipleSetsFailureStatus)
{
    TempFile good("tiffinfo-multi-good.tif");
    ASSERT_NO_FATAL_FAILURE(writeGreyFile(good.path(), 4, 1, 1, {1, 2, 3, 4}));

    /* The failure of the first (missing) file must survive the success
     * of the second: the exit status is sticky across inputs. */
    const ToolResult result =
        runTiffinfo({"tiffinfo-multi-missing.tif", good.path()});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_NE(result.errors.find("tiffinfo-multi-missing.tif"),
              std::string::npos)
        << result.errors;
    /* The per-file banner is printed before the open is attempted, so
     * the missing file still gets one, and the good file is still fully
     * listed. */
    expectLinesInOrder(result.output, {
                                          "File tiffinfo-multi-missing.tif:",
                                          "File " + good.path() + ":",
                                          "  Image Width: 4 Image Length: 1",
                                      });
}

TEST(TiffinfoRobustness, CorruptStripStopsUnlessIgnoreOptionGiven)
{
    TempFile file("tiffinfo-corrupt.tif");
    ASSERT_NO_FATAL_FAILURE(writeCorruptStripFile(file.path()));

    /* Without -D the bad strip data is never read: listing succeeds. */
    const ToolResult listing = runTiffinfo({file.path()});
    EXPECT_EQ(listing.exitCode, 0);
    EXPECT_TRUE(hasLine(listing.output, "  Image Width: 4 Image Length: 2"))
        << listing.output;

    /* Reading stops at the first bad strip... */
    const ToolResult stopped = runTiffinfo({"-D", file.path()});
    EXPECT_EQ(stopped.exitCode, 1);
    EXPECT_NE(stopped.errors.find("strip 0"), std::string::npos)
        << stopped.errors;
    EXPECT_EQ(stopped.errors.find("strip 1"), std::string::npos)
        << stopped.errors;
    EXPECT_TRUE(hasLine(stopped.output, "  Image Width: 4 Image Length: 2"));

    /* ...unless -i asks to continue, which reaches the second strip. */
    const ToolResult continued = runTiffinfo({"-i", "-D", file.path()});
    EXPECT_EQ(continued.exitCode, 1);
    EXPECT_NE(continued.errors.find("strip 0"), std::string::npos)
        << continued.errors;
    EXPECT_NE(continued.errors.find("strip 1"), std::string::npos)
        << continued.errors;
}

/* ====================================================================
 * Distributed reader files (ported from tiffinfo.sh and the CMake
 * add_reader_test invocations)
 * =================================================================== */

TEST(TiffinfoReader, FullFlagsOnExifGpsFile)
{
    const ToolResult result =
        runTiffinfo({"-c", "-D", "-d", "-j", "-s",
                     tifftest::imagePath("custom_dir_EXIF_GPS.tiff")});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    /* The EXIF and GPS custom directories are found and listed. */
    expectInOrder(result.output, {
                                     "EXIFIFDOffset: 738",
                                     "GPSIFDOffset: 444",
                                     "--- EXIF directory within directory 0",
                                     "TIFF Directory at offset 0x2e2 (738)",
                                     "--- GPS directory within directory 0",
                                     "TIFF Directory at offset 0x1bc (444)",
                                 });
}

TEST(TiffinfoReader, FullFlagsOnSixteenBitGreyscale)
{
    const ToolResult result =
        runTiffinfo({"-c", "-D", "-d", "-j", "-s",
                     tifftest::imagePath("minisblack-1c-16b.tiff")});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    expectInOrder(result.output, {
                                     "Bits/Sample: 16",
                                     "Strip ",
                                 });
}

TEST(TiffinfoReader, SubIfdChainsAreTraversed)
{
    /* The fixture's directories are LZW-compressed, and tiffinfo fails
     * on a directory whose codec is not configured. */
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    const ToolResult result =
        runTiffinfo({tifftest::imagePath("tiff_with_subifd_chain.tif")});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    expectInOrder(result.output,
                  {
                      "SubIFD Offsets:  1800  1324",
                      "--- SubIFD image descriptor tag within TIFF directory 0 "
                      "with array of 2 SubIFD chains ---",
                      "--- SubIFD 0 of chain 0 at offset 0x708 (1800):",
                      "--- SubIFD 0 of chain 1 at offset 0x52c (1324):",
                  });
}

} // namespace
