/*
 * Black-box test of the fax2tiff command-line tool (tools/fax2tiff.c),
 * run as a child process through tool_runner.h.
 *
 * Replaces fax2tiff.sh (Autotools-only; this suite also gives the CMake
 * harness its first fax2tiff coverage).  The script ran the conversion
 * and a tiffinfo walk; this test additionally pins the decoded page's
 * geometry and ink coverage, so a decoder regression that shifts or
 * drops rows fails loudly.
 */

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_runner.h"

using tifftest::DecodedImage;
using tifftest::decodeRGBA;
using tifftest::directoryCount;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::structurallySound;
using tifftest::ToolResult;

namespace
{

/* GTEST_SKIP() only returns from the function it appears in, so the
 * guard must be a macro used directly in the test body. */
#define SKIP_WITHOUT_CODEC(compression, name)                                  \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(compression))                               \
            GTEST_SKIP() << name << " support is not configured";              \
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

TEST(Fax2Tiff, G3RawDecodesToTheExpectedPage)
{
    SKIP_WITHOUT_CODEC(COMPRESSION_CCITTFAX3, "CCITT Group 3");

    const std::string source = imagePath("miniswhite-1c-1b.g3");
    const std::string out = "tool_fax2tiff_g3.tiff";

    /* The script's exact invocation: -M marks the raw input as
     * MSB-first bit order. */
    ToolResult result = runTool("fax2tiff", {"-M", "-o", out, source});
    ASSERT_EQ(result.exitCode, 0) << "fax2tiff failed; stderr:\n"
                                  << result.errors;

    EXPECT_TRUE(structurallySound(out));
    EXPECT_EQ(directoryCount(out), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_PHOTOMETRIC), PHOTOMETRIC_MINISWHITE);
    EXPECT_EQ(readTag16(out, TIFFTAG_BITSPERSAMPLE), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_SAMPLESPERPIXEL), 1);
    EXPECT_EQ(readTag16(out, TIFFTAG_COMPRESSION), COMPRESSION_CCITTFAX3);

    std::string error;
    std::optional<DecodedImage> page = decodeRGBA(out, 0, &error);
    ASSERT_TRUE(page.has_value()) << out << ": " << error;
    /* The raw G3 file is a full fax page, not the small
     * miniswhite-1c-1b.tiff raster its name suggests. */
    EXPECT_EQ(page->width, 1728u);
    EXPECT_EQ(page->height, 1734u);

    /* Ink coverage of the decoded page: a deterministic content pin
     * (every black pixel decodes to 0xff000000).  The page carries one
     * full-width black row; 1728 is the observed decode of the
     * distributed file. */
    size_t black = 0;
    for (uint32_t pixel : page->pixels)
    {
        if ((pixel & 0x00FFFFFFu) == 0)
        {
            black++;
        }
    }
    EXPECT_EQ(black, 1728u);

    std::remove(out.c_str());
}

} /* namespace */
