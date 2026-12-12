/*
 * Black-box tests of the tiff2pdf command-line tool (tools/tiff2pdf.c),
 * run as a child process through tool_runner.h.
 *
 * The CLI and conversion tests check the command line, and that a
 * conversion prints no diagnostics, for single-page, multi-page and tiled
 * input.
 *
 * These tests replace:
 *  - tiff2pdf.sh / add_stdout_test(tiff2pdf)  -> Tiff2PdfSmoke, upgraded
 *    from exit-status-only to pinning the PDF header and trailer on the
 *    raw stdout bytes;
 *  - tiff2pdf-jpeg-passthrough.sh, Tiff2PdfJpegPassthroughTest.cmake and
 *    the test_tiff2pdf_jpeg helper program (merge request !811, issue
 *    #756)                                     -> Tiff2PdfJpegPassthrough.
 *
 * The passthrough checks are a faithful port of test_tiff2pdf_jpeg.c:
 * extract the DCTDecode stream from the PDF, validate its JPEG marker
 * structure against the strip layout of the input (single SOI/EOI, one
 * SOF, a DRI and sequentially numbered restart markers between strips,
 * at most one APP14 and exactly one for RGB), wrap it into a
 * single-strip JPEG TIFF, and require it to decode to the pixels of the
 * input — exactly, except within two rows of the strip boundaries of a
 * subsampled multi-strip image, where the decoder cannot interpolate
 * across strips and up to 64 of channel difference is allowed.
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::runToolRaw;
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

std::string slurpFile(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

/* Find the JPEG (DCTDecode) stream in a PDF (test_tiff2pdf_jpeg.c
 * find_jpeg_in_pdf). */
testing::AssertionResult findJpegInPdf(const std::string &pdf, size_t &start,
                                       size_t &length)
{
    size_t i = pdf.find("/DCTDecode");
    if (i == std::string::npos)
    {
        return testing::AssertionFailure() << "no /DCTDecode stream in PDF";
    }
    i = pdf.find("stream", i);
    if (i == std::string::npos)
    {
        return testing::AssertionFailure()
               << "no stream keyword after /DCTDecode";
    }
    i += 6;
    if (i < pdf.size() && pdf[i] == '\r')
    {
        i++;
    }
    if (i < pdf.size() && pdf[i] == '\n')
    {
        i++;
    }
    start = i;
    size_t end = pdf.find("endstream", i);
    if (end == std::string::npos)
    {
        return testing::AssertionFailure()
               << "no endstream keyword after stream";
    }
    while (end > start && (pdf[end - 1] == '\n' || pdf[end - 1] == '\r'))
    {
        end--;
    }
    if (end <= start)
    {
        return testing::AssertionFailure() << "empty JPEG stream in PDF";
    }
    length = end - start;
    return testing::AssertionSuccess();
}

/* Check the structure of a JPEG stream written by tiff2pdf for an image
 * with the given number of strips (test_tiff2pdf_jpeg.c
 * check_jpeg_structure). */
testing::AssertionResult checkJpegStructure(const unsigned char *d, size_t len,
                                            uint32_t strips, bool expectApp14)
{
    size_t i;
    unsigned int nsof = 0, ndri = 0, napp14 = 0, nrst = 0;
    bool haveEoi = false;

    if (len < 4 || d[0] != 0xff || d[1] != 0xd8)
    {
        return testing::AssertionFailure()
               << "JPEG stream does not start with SOI";
    }
    i = 2;
    /* marker segments up to the start of scan */
    while (!haveEoi)
    {
        if (i >= len || d[i] != 0xff)
        {
            return testing::AssertionFailure()
                   << "expected marker at offset " << i;
        }
        size_t j = i + 1;
        while (j < len && d[j] == 0xff)
        {
            j++;
        }
        if (j >= len)
        {
            return testing::AssertionFailure()
                   << "truncated marker at offset " << i;
        }
        const unsigned char marker = d[j];
        if (marker == 0xd8)
        {
            return testing::AssertionFailure()
                   << "duplicate SOI marker at offset " << i;
        }
        if (marker == 0xd9)
        {
            return testing::AssertionFailure()
                   << "EOI marker before start of scan";
        }
        if (marker >= 0xd0 && marker <= 0xd7)
        {
            return testing::AssertionFailure()
                   << "restart marker outside a scan";
        }
        if (j + 2 >= len)
        {
            return testing::AssertionFailure() << "truncated marker segment";
        }
        const size_t datalen = (static_cast<size_t>(d[j + 1]) << 8) | d[j + 2];
        if (datalen < 2 || j + 1 + datalen > len)
        {
            return testing::AssertionFailure() << "bad marker segment length";
        }
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 &&
            marker != 0xc8 && marker != 0xcc)
        {
            nsof++;
        }
        else if (marker == 0xdd)
        {
            if (datalen != 4)
            {
                return testing::AssertionFailure() << "bad DRI marker length";
            }
            const unsigned int interval =
                (static_cast<unsigned int>(d[j + 3]) << 8) | d[j + 4];
            if (strips > 1 && interval == 0)
            {
                return testing::AssertionFailure() << "zero restart interval";
            }
            ndri++;
        }
        else if (marker == 0xee)
        {
            napp14++;
        }
        i = j + 1 + datalen;
        if (marker == 0xda)
        {
            break; /* start of scan */
        }
    }
    /* entropy-coded data */
    while (i < len)
    {
        if (d[i] != 0xff)
        {
            i++;
            continue;
        }
        if (i + 1 >= len)
        {
            return testing::AssertionFailure() << "truncated marker in scan";
        }
        if (d[i + 1] == 0x00)
        {
            i += 2; /* stuffed 0xff data byte */
        }
        else if (d[i + 1] >= 0xd0 && d[i + 1] <= 0xd7)
        {
            if (static_cast<unsigned int>(d[i + 1] - 0xd0) != nrst % 8)
            {
                return testing::AssertionFailure()
                       << "restart marker out of sequence";
            }
            nrst++;
            i += 2;
        }
        else if (d[i + 1] == 0xd9)
        {
            haveEoi = true;
            i += 2;
            break;
        }
        else
        {
            return testing::AssertionFailure()
                   << "unexpected marker in scan: " << std::hex
                   << static_cast<int>(d[i + 1]);
        }
    }
    if (!haveEoi)
    {
        return testing::AssertionFailure() << "missing EOI marker";
    }
    if (i != len)
    {
        return testing::AssertionFailure() << "trailing data after EOI marker";
    }
    if (nsof != 1)
    {
        return testing::AssertionFailure()
               << nsof << " SOF markers instead of 1";
    }
    if (napp14 > 1 || (expectApp14 && napp14 != 1))
    {
        return testing::AssertionFailure() << napp14 << " APP14 markers";
    }
    if (strips > 1)
    {
        if (ndri != 1)
        {
            return testing::AssertionFailure()
                   << ndri << " DRI markers instead of 1";
        }
        if (nrst != strips - 1)
        {
            return testing::AssertionFailure()
                   << nrst << " restart markers instead of " << strips - 1;
        }
    }
    else if (nrst != 0)
    {
        return testing::AssertionFailure()
               << nrst << " restart markers in a single-strip image";
    }
    return testing::AssertionSuccess();
}

/* The layout of the tiffcp-produced input the checks depend on. */
struct StripLayout
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t bps = 0;
    uint16_t spp = 0;
    uint16_t photometric = 0;
    uint16_t planar = 0;
    uint32_t rowsPerStrip = 1;
    uint32_t strips = 0;
    uint16_t subsampling[2] = {1, 1};
};

bool readStripLayout(const std::string &path, StripLayout &layout)
{
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return false;
    }
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &layout.width);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &layout.height);
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &layout.bps);
    TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &layout.spp);
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &layout.photometric);
    TIFFGetField(tif, TIFFTAG_PLANARCONFIG, &layout.planar);
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &layout.rowsPerStrip);
    if (layout.rowsPerStrip == 0 || layout.rowsPerStrip > layout.height)
    {
        layout.rowsPerStrip = layout.height;
    }
    layout.strips = TIFFNumberOfStrips(tif);
    if (layout.photometric == PHOTOMETRIC_YCBCR)
    {
        TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING,
                              &layout.subsampling[0], &layout.subsampling[1]);
    }
    TIFFClose(tif);
    return true;
}

/* Wrap the extracted JPEG stream into a single-strip TIFF with the
 * input's layout (test_tiff2pdf_jpeg.c check(), middle part). */
bool wrapJpegStream(const std::string &path, const StripLayout &layout,
                    const unsigned char *jpeg, size_t jpeglen)
{
    TIFF *tmp = TIFFOpen(path.c_str(), "w");
    if (tmp == nullptr)
    {
        return false;
    }
    TIFFSetField(tmp, TIFFTAG_IMAGEWIDTH, layout.width);
    TIFFSetField(tmp, TIFFTAG_IMAGELENGTH, layout.height);
    TIFFSetField(tmp, TIFFTAG_BITSPERSAMPLE, layout.bps);
    TIFFSetField(tmp, TIFFTAG_SAMPLESPERPIXEL, layout.spp);
    TIFFSetField(tmp, TIFFTAG_PHOTOMETRIC, layout.photometric);
    TIFFSetField(tmp, TIFFTAG_PLANARCONFIG, layout.planar);
    TIFFSetField(tmp, TIFFTAG_ROWSPERSTRIP, layout.height);
    TIFFSetField(tmp, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
    if (layout.photometric == PHOTOMETRIC_YCBCR)
    {
        TIFFSetField(tmp, TIFFTAG_YCBCRSUBSAMPLING, layout.subsampling[0],
                     layout.subsampling[1]);
    }
    const bool written =
        TIFFWriteRawStrip(tmp, 0, const_cast<unsigned char *>(jpeg),
                          static_cast<tmsize_t>(jpeglen)) >= 0;
    TIFFClose(tmp);
    return written;
}

/* Compare the rewrapped stream's decode with the input's
 * (test_tiff2pdf_jpeg.c check(), final part): identical, except that
 * for a subsampled multi-strip image the decoder cannot interpolate
 * chroma across the strip boundaries it decoded separately, so within
 * two rows of a boundary up to 64 of difference is allowed. */
testing::AssertionResult decodesIdentically(const DecodedImage &expected,
                                            const DecodedImage &actual,
                                            const StripLayout &layout)
{
    if (expected.width != actual.width || expected.height != actual.height)
    {
        return testing::AssertionFailure() << "dimensions differ";
    }
    const bool boundaryTolerance =
        layout.photometric == PHOTOMETRIC_YCBCR && layout.strips > 1 &&
        (layout.subsampling[0] > 1 || layout.subsampling[1] > 1);
    const unsigned char *pe =
        reinterpret_cast<const unsigned char *>(expected.pixels.data());
    const unsigned char *pa =
        reinterpret_cast<const unsigned char *>(actual.pixels.data());
    const size_t bytes = expected.pixels.size() * 4;
    for (size_t off = 0; off < bytes; off++)
    {
        const int diff =
            std::abs(static_cast<int>(pe[off]) - static_cast<int>(pa[off]));
        if (diff == 0)
        {
            continue;
        }
        const uint32_t row = static_cast<uint32_t>(off / 4 / expected.width);
        const uint32_t dist = row % layout.rowsPerStrip;
        if (!boundaryTolerance || (dist >= 2 && dist < layout.rowsPerStrip - 2))
        {
            return testing::AssertionFailure()
                   << "JPEG stream decodes differently away from a strip "
                      "boundary (row "
                   << row << ")";
        }
        if (diff > 64)
        {
            return testing::AssertionFailure()
                   << "JPEG stream decodes too differently at a strip "
                      "boundary (row "
                   << row << ", difference " << diff << ")";
        }
    }
    return testing::AssertionSuccess();
}

/* One passthrough round trip: tiffcp re-encodes the image with the
 * given options, tiff2pdf wraps it, and the PDF's JPEG stream must be
 * structurally valid and decode to the input's pixels. */
void checkPassthrough(const char *name,
                      const std::vector<std::string> &tiffcpOptions,
                      const char *image)
{
    const std::string prefix = std::string("tool_tiff2pdf_") + name;
    const std::string tiffFile = prefix + ".tiff";
    const std::string pdfFile = prefix + ".pdf";
    const std::string wrappedFile = prefix + "-wrapped.tiff";

    std::vector<std::string> cpArgs = tiffcpOptions;
    cpArgs.push_back(imagePath(image));
    cpArgs.push_back(tiffFile);
    ToolResult cp = runTool("tiffcp", cpArgs);
    ASSERT_EQ(cp.exitCode, 0) << "tiffcp failed; stderr:\n" << cp.errors;

    ToolResult pdf = runTool("tiff2pdf", {"-o", pdfFile, tiffFile});
    ASSERT_EQ(pdf.exitCode, 0) << "tiff2pdf failed; stderr:\n" << pdf.errors;

    const std::string pdfBytes = slurpFile(pdfFile);
    size_t start = 0;
    size_t length = 0;
    ASSERT_TRUE(findJpegInPdf(pdfBytes, start, length));
    const unsigned char *jpeg =
        reinterpret_cast<const unsigned char *>(pdfBytes.data()) + start;

    StripLayout layout;
    ASSERT_TRUE(readStripLayout(tiffFile, layout));
    EXPECT_TRUE(checkJpegStructure(jpeg, length, layout.strips,
                                   layout.photometric == PHOTOMETRIC_RGB));

    ASSERT_TRUE(wrapJpegStream(wrappedFile, layout, jpeg, length));
    std::string error;
    std::optional<DecodedImage> expected = decodeRGBA(tiffFile, 0, &error);
    ASSERT_TRUE(expected.has_value()) << tiffFile << ": " << error;
    std::optional<DecodedImage> actual = decodeRGBA(wrappedFile, 0, &error);
    ASSERT_TRUE(actual.has_value()) << wrappedFile << ": " << error;
    EXPECT_TRUE(decodesIdentically(*expected, *actual, layout));

    (void)std::remove(tiffFile.c_str());
    (void)std::remove(pdfFile.c_str());
    (void)std::remove(wrappedFile.c_str());
}

/* ------------------------------ smoke ------------------------------- */

TEST(Tiff2PdfSmoke, StdoutIsAPdfDocument)
{
    /* The old tiff2pdf.sh ran the tool with stdout redirected to a file
     * and checked only the exit status; pin the PDF header and trailer
     * on the raw bytes (runToolRaw: no CRLF folding on Windows). */
    ToolResult result =
        runToolRaw("tiff2pdf", {imagePath("miniswhite-1c-1b.tiff")});
    ASSERT_EQ(result.exitCode, 0) << "tiff2pdf failed; stderr:\n"
                                  << result.errors;
    EXPECT_EQ(result.output.rfind("%PDF-", 0), 0u)
        << "stdout does not start with a PDF header";
    EXPECT_NE(result.output.find("%%EOF"), std::string::npos)
        << "stdout has no PDF trailer";
}

/* -------------------------- JPEG passthrough ------------------------- */

TEST(Tiff2PdfJpegPassthrough, YcbcrSingleStrip)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    checkPassthrough("ycbcr_single", {"-c", "jpeg", "-r", "256"},
                     "rgb-3c-8b.tiff");
}

TEST(Tiff2PdfJpegPassthrough, YcbcrMultiStrip)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    checkPassthrough("ycbcr_multi", {"-c", "jpeg", "-r", "16"},
                     "rgb-3c-8b.tiff");
}

TEST(Tiff2PdfJpegPassthrough, RgbMultiStrip)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    checkPassthrough("rgb_multi", {"-c", "jpeg:r", "-r", "16"},
                     "rgb-3c-8b.tiff");
}

TEST(Tiff2PdfJpegPassthrough, GreyMultiStrip)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");
    checkPassthrough("gray_multi", {"-c", "jpeg", "-r", "8"},
                     "minisblack-1c-8b.tiff");
}

TEST(Tiff2PdfJpegPassthrough, DegenerateStripDoesNotCrash)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_JPEG, "JPEG");

    /* A JPEG strip whose SOS segment is the last thing in the strip and
     * whose final two header bytes are 0xff 0xd9, so that a naive search
     * for a trailing EOI marker finds the end of the SOS header instead;
     * tiff2pdf used to compute a negative remainder from it (issue
     * #756). */
    static const unsigned char strip[] = {
        0xff, 0xd8,             /* SOI */
        0xff, 0xda, 0x00, 0x08, /* SOS, length 8 */
        0x01, 0x01, 0x00,       /* Ns=1, Cs=1, Td/Ta=0 */
        0x00, 0xff, 0xd9};      /* Ss=0, Se=0xff, Ah/Al=0xd9 */

    const std::string tiffFile = "tool_tiff2pdf_degenerate.tiff";
    const std::string pdfFile = "tool_tiff2pdf_degenerate.pdf";
    TIFF *t = TIFFOpen(tiffFile.c_str(), "w");
    ASSERT_NE(t, nullptr);
    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(t, TIFFTAG_IMAGELENGTH, 8);
    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 8);
    TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG);
    ASSERT_GE(TIFFWriteRawStrip(t, 0, const_cast<unsigned char *>(strip),
                                sizeof(strip)),
              0);
    TIFFClose(t);

    /* The script accepted exit status 0 or 1, but never a crash.  On
     * Windows a crash surfaces as a negative exit code (no signalled
     * flag), and -1 is the runner's could-not-run sentinel, so the code
     * must be exactly 0 or 1. */
    ToolResult result = runTool("tiff2pdf", {"-o", pdfFile, tiffFile});
    EXPECT_FALSE(result.signalled) << "tiff2pdf crashed; stderr:\n"
                                   << result.errors;
    EXPECT_GE(result.exitCode, 0) << "stderr:\n" << result.errors;
    EXPECT_LE(result.exitCode, 1) << "stderr:\n" << result.errors;

    (void)std::remove(tiffFile.c_str());
    (void)std::remove(pdfFile.c_str());
}

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiff2pdf. */

namespace
{
const char *const kCliUsage = "usage:  tiff2pdf [options] input.tiff";
} // namespace

TEST(Tiff2PdfCli, NoArgumentsShowsUsageAndFails)
{
    const ToolResult result = runTool("tiff2pdf", {});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "No input file specified"))
        << result.errors;
}

TEST(Tiff2PdfCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2pdf", {"-h"}), 0,
                                     tifftest::Stream::Out, kCliUsage));
}

TEST(Tiff2PdfCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2pdf", {"-Q", imagePath("minisblack-1c-8b.tiff")}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2PdfCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2pdf", {"-o"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2PdfCli, UnknownPaperSizeFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2pdf_cli_paper_out.pdf");
    const ToolResult result =
        runTool("tiff2pdf",
                {"-p", "bogus", "-o", out, imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(result.exitCode, 1) << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(tifftest::contains(result.errors, "Unknown paper size BOGUS"))
        << result.errors;
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(Tiff2PdfCli, SuccessfulRunIsQuiet)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2pdf_cli_quiet_out.pdf");
    const ToolResult result =
        runTool("tiff2pdf", {"-o", out, imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
}

namespace
{

/* Write @p pages 8-bit greyscale 32x32 pages to @p path, tiled 16x16
 * when @p tiled, else in one strip. */
void writeGreyPages(const std::string &path, int pages, bool tiled)
{
    constexpr uint32_t kSide = 32;
    constexpr uint32_t kTile = 16;
    TIFF *tif = TIFFOpen(path.c_str(), "w");
    ASSERT_NE(tif, nullptr) << path;
    for (int page = 0; page < pages; page++)
    {
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kSide);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kSide);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        std::vector<uint8_t> data(static_cast<size_t>(kSide) * kSide);
        for (size_t i = 0; i < data.size(); i++)
        {
            data[i] = static_cast<uint8_t>(i + static_cast<size_t>(page));
        }
        if (tiled)
        {
            TIFFSetField(tif, TIFFTAG_TILEWIDTH, kTile);
            TIFFSetField(tif, TIFFTAG_TILELENGTH, kTile);
            std::vector<uint8_t> tile(static_cast<size_t>(kTile) * kTile);
            for (uint32_t ty = 0; ty < kSide; ty += kTile)
            {
                for (uint32_t tx = 0; tx < kSide; tx += kTile)
                {
                    for (uint32_t y = 0; y < kTile; y++)
                    {
                        for (uint32_t x = 0; x < kTile; x++)
                        {
                            tile[static_cast<size_t>(y) * kTile + x] =
                                data[static_cast<size_t>(ty + y) * kSide + tx +
                                     x];
                        }
                    }
                    ASSERT_EQ(TIFFWriteTile(tif, tile.data(), tx, ty, 0, 0),
                              static_cast<tmsize_t>(tile.size()));
                }
            }
        }
        else
        {
            TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kSide);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, data.data(),
                                            static_cast<tmsize_t>(data.size())),
                      static_cast<tmsize_t>(data.size()));
        }
        ASSERT_EQ(TIFFWriteDirectory(tif), 1);
    }
    TIFFClose(tif);
}

} // namespace

TEST(Tiff2PdfConvert, MultiPageInputIsQuiet)
{
    tifftest::ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiff2pdf_multi_in.tif");
    const std::string out = scratch.add("tool_tiff2pdf_multi_out.pdf");
    writeGreyPages(in, 2, false);
    const ToolResult result = runTool("tiff2pdf", {"-o", out, in});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    EXPECT_TRUE(tifftest::contains(slurpFile(out), "/Count 2")) << out;
}

TEST(Tiff2PdfConvert, TiledInputIsQuiet)
{
    tifftest::ScratchFiles scratch;
    const std::string in = scratch.add("tool_tiff2pdf_tiled_in.tif");
    const std::string out = scratch.add("tool_tiff2pdf_tiled_out.pdf");
    writeGreyPages(in, 2, true);
    const ToolResult result = runTool("tiff2pdf", {"-o", out, in});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    const std::string pdf = slurpFile(out);
    EXPECT_TRUE(tifftest::contains(pdf, "/Count 2")) << out;
    /* One image XObject per tile: 2 pages of 4 tiles. */
    size_t images = 0;
    for (size_t at = pdf.find("/Subtype /Image"); at != std::string::npos;
         at = pdf.find("/Subtype /Image", at + 1))
    {
        images++;
    }
    EXPECT_EQ(images, 8u);
}

TEST(Tiff2PdfCli, TwoInputsShowUsageAndFail)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2pdf_cli_two_out.pdf");
    const ToolResult result =
        runTool("tiff2pdf", {"-o", out, imagePath("minisblack-1c-8b.tiff"),
                             imagePath("minisblack-1c-8b.tiff")});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(
        tifftest::contains(result.errors, "No support for multiple input"))
        << result.errors;
}

TEST(Tiff2PdfCli, MissingInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string out = scratch.add("tool_tiff2pdf_cli_missing_out.pdf");
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiff2pdf", {"-o", out, "tool_tiff2pdf_cli_no_such.tif"}), 1,
        "Can't open input file tool_tiff2pdf_cli_no_such.tif"));
}

TEST(Tiff2PdfCli, NonTiffInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiff2pdf_cli_junk.tif");
    const std::string out = scratch.add("tool_tiff2pdf_cli_junk_out.pdf");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(tifftest::failsWith(runTool("tiff2pdf", {"-o", out, junk}), 1,
                                    "Not a TIFF"));
}

TEST(Tiff2PdfCli, UnwritableOutputFails)
{
    EXPECT_TRUE(tifftest::failsWith(
        runTool("tiff2pdf", {"-o", "tool_tiff2pdf_cli_no_such_dir/out.pdf",
                             imagePath("minisblack-1c-8b.tiff")}),
        1, "Can't open output file"));
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Tiff2PdfCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-q", "abc"}, {"-q", "65536"}, {"-x", "300dpi"},
        {"-y", ""},    {"-w", "8.5x"},  {"-l", "11in"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("-o");
        argv.emplace_back("out.pdf");
        argv.emplace_back(imagePath("minisblack-1c-8b.tiff"));
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2pdf", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}
