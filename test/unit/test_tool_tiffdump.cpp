/*
 * Black-box tests of the tiffdump command-line tool (tools/tiffdump.c),
 * run as a child process through tool_runner.h.
 *
 * Replaces tiffdump.sh and the CMake add_reader_test(tiffdump ...): where
 * the script checked only the exit status, these tests pin the
 * discriminating lines of the dump (header magic and version, directory
 * banner, and representative tag entries with their type, count and
 * values).
 */

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tool_runner.h"

using tifftest::imagePath;
using tifftest::runTool;
using tifftest::ToolResult;

namespace
{

bool contains(const std::string &text, const std::string &phrase)
{
    return text.find(phrase) != std::string::npos;
}

TEST(TiffdumpListing, BilevelFileDumpsHeaderAndTagEntries)
{
    ToolResult result =
        runTool("tiffdump", {imagePath("miniswhite-1c-1b.tiff")});
    ASSERT_EQ(result.exitCode, 0) << result.errors;

    /* Header: byte order and TIFF version. */
    EXPECT_TRUE(contains(result.output, "Magic: 0x4d4d <big-endian>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "Version: 0x2a <ClassicTIFF>"))
        << result.output;
    /* Directory banner with offsets. */
    EXPECT_TRUE(contains(result.output, "Directory 0: offset 3028 (0xbd4)"))
        << result.output;
    /* Tag entries: name, tag number, wire type, count and values. */
    EXPECT_TRUE(contains(result.output, "ImageWidth (256) SHORT (3) 1<157>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "ImageLength (257) SHORT (3) 1<151>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "Compression (259) SHORT (3) 1<1>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "StripOffsets (273) LONG (4) 1<8>"))
        << result.output;
    EXPECT_TRUE(
        contains(result.output, "StripByteCounts (279) LONG (4) 1<3020>"))
        << result.output;
    /* A multi-value entry keeps its values space-separated. */
    EXPECT_TRUE(contains(result.output, "PageNumber (297) SHORT (3) 2<0 1>"))
        << result.output;
}

TEST(TiffdumpListing, MissingFileFailsWithDiagnostic)
{
    ToolResult result = runTool("tiffdump", {"tool_tiffdump_no_such.tiff"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_TRUE(contains(result.errors, "No such file")) << result.errors;
}

} // namespace
