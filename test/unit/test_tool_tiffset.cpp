/*
 * Black-box tests of the tiffset command-line tool (tools/tiffset.c), run
 * as a child process through tool_runner.h.
 *
 * tiffset modifies its file in place, so every test works on a scratch
 * copy of a distributed image, made by the TiffSet fixture; nothing in
 * test/images is ever passed to the tool as the file to modify.
 *
 * tiffset parses its own command line rather than using getopt, and
 * opens the last argument for update before it processes the options in
 * order.  Every error exits 1 without writing any of the changes.
 */

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>
#include <vector>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::failsWith;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: tiffset [options] filename";
const char *const kSource = "minisblack-1c-8b.tiff";

std::string readFile(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

/* The ImageDescription of directory @p dir, or "<none>". */
std::string description(const std::string &path, tdir_t dir = 0)
{
    std::string value = "<none>";
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return "<cannot open>";
    }
    const char *text = nullptr;
    if (TIFFSetDirectory(tif, dir) &&
        TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &text) && text != nullptr)
    {
        value = text;
    }
    TIFFClose(tif);
    return value;
}

/* The uint16_t value of @p tag in the first directory, or -1. */
int shortField(const std::string &path, ttag_t tag)
{
    int value = -1;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif == nullptr)
    {
        return value;
    }
    uint16_t v = 0;
    if (TIFFGetField(tif, tag, &v) == 1)
    {
        value = v;
    }
    TIFFClose(tif);
    return value;
}

class TiffSet : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        const std::string name =
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
        copy_ = scratch_.add("tool_tiffset_" + name + ".tif");
        std::error_code ec;
        ASSERT_TRUE(std::filesystem::copy_file(imagePath(kSource), copy_, ec))
            << ec.message();
        /* copy_file() keeps the source's permissions, and the distributed
         * images are read-only in some trees (make distcheck), but tiffset
         * opens the file for update. */
        std::filesystem::permissions(copy_,
                                     std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::add, ec);
        ASSERT_FALSE(ec) << ec.message();
    }

    ScratchFiles scratch_;
    std::string copy_;
};

} // namespace

/* ------------------------------ tiffset CLI ------------------------------ */

TEST_F(TiffSet, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffset", {}), 1, Stream::Err, kUsage));
}

TEST_F(TiffSet, HelpBeforeFilePrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffset", {"-h", copy_}), 0, Stream::Out, kUsage));
    EXPECT_TRUE(showsUsage(runTool("tiffset", {"--help", copy_}), 0,
                           Stream::Out, kUsage));
}

TEST_F(TiffSet, HelpAloneShowsUsage)
{
    EXPECT_TRUE(showsUsage(runTool("tiffset", {"-h"}), 0, Stream::Out, kUsage));
    EXPECT_TRUE(
        showsUsage(runTool("tiffset", {"--help"}), 0, Stream::Out, kUsage));
}

TEST_F(TiffSet, UnknownOptionAloneShowsUsage)
{
    EXPECT_TRUE(showsUsage(runTool("tiffset", {"-Q"}), 1, Stream::Err, kUsage));
}

TEST_F(TiffSet, OptionWithoutFileShowsUsage)
{
    EXPECT_TRUE(showsUsage(runTool("tiffset", {"-m"}), 1, Stream::Err, kUsage));
}

TEST_F(TiffSet, UnknownOptionBeforeFileShowsUsageAndFails)
{
    const ToolResult result = runTool("tiffset", {"-Q", copy_});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "Unrecognised option: -Q"));
}

TEST_F(TiffSet, SetWithTooFewValuesShowsUsageAndFails)
{
    const ToolResult result = runTool("tiffset", {"-s", "270", copy_});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "Unrecognised option: -s"));
}

TEST_F(TiffSet, SetUnknownTagNameFails)
{
    EXPECT_TRUE(failsWith(runTool("tiffset", {"-s", "NoSuchTag", "x", copy_}),
                          1, "Field name \"NoSuchTag\" is not recognised."));
}

TEST_F(TiffSet, UnsetUnknownTagNameFails)
{
    EXPECT_TRUE(failsWith(runTool("tiffset", {"-u", "NoSuchTag", copy_}), 1,
                          "Field name \"NoSuchTag\" is not recognised."));
}

TEST_F(TiffSet, BadDirectoryFails)
{
    EXPECT_TRUE(
        failsWith(runTool("tiffset", {"-d", "9", "-s", "270", "x", copy_}), 1,
                  "Failed to set directory=9"));
    EXPECT_EQ(description(copy_), "<none>");
}

TEST_F(TiffSet, BadSubDirectoryFails)
{
    EXPECT_TRUE(failsWith(runTool("tiffset", {"-sd", "0", copy_}), 1,
                          "Failed to set sub directory=0"));
}

TEST_F(TiffSet, BadMemoryLimitShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffset", {"-m", "junk", copy_}), 1,
                           Stream::Err, kUsage));
}

TEST_F(TiffSet, MissingFileFails)
{
    EXPECT_TRUE(failsWith(
        runTool("tiffset", {"-s", "270", "x", "tool_tiffset_no_such.tif"}), 1,
        "tool_tiffset_no_such.tif"));
}

TEST_F(TiffSet, SetFromUnreadableFileFails)
{
    EXPECT_TRUE(failsWith(
        runTool("tiffset", {"-sf", "270", "tool_tiffset_no_such.txt", copy_}),
        1, "tool_tiffset_no_such.txt"));
    EXPECT_EQ(description(copy_), "<none>");
}

TEST_F(TiffSet, FailedOptionLeavesFileUnchanged)
{
    /* The -s before the failing -sf is not written either. */
    const std::string before = readFile(copy_);
    EXPECT_TRUE(failsWith(
        runTool("tiffset", {"-s", "ImageDescription", "ok", "-sf", "Artist",
                            "tool_tiffset_no_such.txt", copy_}),
        1, "tool_tiffset_no_such.txt"));
    EXPECT_EQ(readFile(copy_), before);
}

TEST_F(TiffSet, SetFromFileRejectsNonAsciiTag)
{
    ScratchFiles scratch;
    const std::string text = scratch.add("tool_tiffset_nonascii.txt");
    {
        std::ofstream out(text);
        out << "8";
    }
    EXPECT_TRUE(
        failsWith(runTool("tiffset", {"-sf", "ImageWidth", text, copy_}), 1,
                  "Only ASCII tags can be set from file."));
}

TEST_F(TiffSet, DistributedImageIsUntouched)
{
    const std::string before = readFile(imagePath(kSource));
    ASSERT_FALSE(before.empty());
    const ToolResult result =
        runTool("tiffset", {"-s", "ImageDescription", "changed", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "changed");
    EXPECT_EQ(readFile(imagePath(kSource)), before);
}

/* ------------------------------ tiffset set ------------------------------ */

TEST_F(TiffSet, SetAsciiTagByNumber)
{
    const ToolResult result = runTool("tiffset", {"-s", "270", "hello", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "hello");
}

TEST_F(TiffSet, SetTagByName)
{
    const ToolResult result =
        runTool("tiffset", {"-s", "ImageDescription", "by name", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "by name");
}

TEST_F(TiffSet, SetTwoValueTag)
{
    const ToolResult result =
        runTool("tiffset", {"-s", "PageNumber", "3", "7", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    TIFF *tif = TIFFOpen(copy_.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    uint16_t page = 0;
    uint16_t total = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &total), 1);
    EXPECT_EQ(page, 3);
    EXPECT_EQ(total, 7);
    TIFFClose(tif);
}

TEST_F(TiffSet, SetFromFile)
{
    ScratchFiles scratch;
    const std::string text = scratch.add("tool_tiffset_text.txt");
    {
        std::ofstream out(text, std::ios::binary);
        out << "from a file";
    }
    const ToolResult result = runTool("tiffset", {"-sf", "270", text, copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "from a file");
}

TEST_F(TiffSet, UnsetTag)
{
    ASSERT_EQ(runTool("tiffset", {"-s", "270", "doomed", copy_}).exitCode, 0);
    ASSERT_EQ(description(copy_), "doomed");
    const ToolResult result = runTool("tiffset", {"-u", "270", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "<none>");
}

TEST_F(TiffSet, SetInSecondDirectory)
{
    ScratchFiles scratch;
    const std::string two = scratch.add("tool_tiffset_two_dirs.tif");
    {
        TIFF *tif = TIFFOpen(two.c_str(), "w");
        ASSERT_NE(tif, nullptr);
        uint8_t pixel = 0x55;
        for (int page = 0; page < 2; page++)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
            ASSERT_EQ(
                TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                1);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, &pixel, 1), 1);
            ASSERT_EQ(TIFFWriteDirectory(tif), 1);
        }
        TIFFClose(tif);
    }
    const ToolResult result =
        runTool("tiffset", {"-d", "1", "-s", "270", "second", two});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(two, 0), "<none>");
    EXPECT_EQ(description(two, 1), "second");
}

/* SampleFormat, MinSampleValue and MaxSampleValue have a variable count in
 * the file, but libtiff stores one value for all samples (#1076). */
TEST_F(TiffSet, SetSampleFormat)
{
    ASSERT_EQ(shortField(copy_, TIFFTAG_SAMPLEFORMAT), SAMPLEFORMAT_UINT);
    const ToolResult result =
        runTool("tiffset", {"-s", "SampleFormat", "1", "2", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(result.errors, "");
    EXPECT_EQ(shortField(copy_, TIFFTAG_SAMPLEFORMAT), SAMPLEFORMAT_INT);
}

TEST_F(TiffSet, SetSampleFormatByNumberWithAValuePerSample)
{
    const ToolResult result =
        runTool("tiffset", {"-s", "339", "2", "2", "2", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(result.errors, "");
    EXPECT_EQ(shortField(copy_, TIFFTAG_SAMPLEFORMAT), SAMPLEFORMAT_INT);
}

TEST_F(TiffSet, SetSampleFormatRejectsDifferentValuesPerSample)
{
    const ToolResult result =
        runTool("tiffset", {"-s", "SampleFormat", "2", "1", "2", copy_});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_NE(result.errors.find("Failed to set SampleFormat"),
              std::string::npos)
        << result.errors;
    EXPECT_EQ(shortField(copy_, TIFFTAG_SAMPLEFORMAT), SAMPLEFORMAT_UINT);
}

TEST_F(TiffSet, SetMinAndMaxSampleValue)
{
    ToolResult result =
        runTool("tiffset", {"-s", "MinSampleValue", "1", "5", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(result.errors, "");
    result = runTool("tiffset", {"-s", "MaxSampleValue", "1", "200", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(result.errors, "");
    EXPECT_EQ(shortField(copy_, TIFFTAG_MINSAMPLEVALUE), 5);
    EXPECT_EQ(shortField(copy_, TIFFTAG_MAXSAMPLEVALUE), 200);
}

/* The options can be repeated: each -s consumes exactly its own values. */
TEST_F(TiffSet, SetSingleValueTagThenAnother)
{
    const ToolResult result = runTool(
        "tiffset", {"-s", "Orientation", "3", "-s", "270", "after", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(shortField(copy_, TIFFTAG_ORIENTATION), ORIENTATION_BOTRIGHT);
    EXPECT_EQ(description(copy_), "after");
}

TEST_F(TiffSet, SetTwoValueTagThenAnother)
{
    const ToolResult result = runTool(
        "tiffset", {"-s", "PageNumber", "3", "7", "-s", "270", "after", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(description(copy_), "after");
    TIFF *tif = TIFFOpen(copy_.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    uint16_t page = 0;
    uint16_t total = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &total), 1);
    EXPECT_EQ(page, 3);
    EXPECT_EQ(total, 7);
    TIFFClose(tif);
}

TEST_F(TiffSet, SetVariableCountTagThenAnother)
{
    const ToolResult result =
        runTool("tiffset",
                {"-s", "SampleFormat", "1", "2", "-s", "270", "after", copy_});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_EQ(shortField(copy_, TIFFTAG_SAMPLEFORMAT), SAMPLEFORMAT_INT);
    EXPECT_EQ(description(copy_), "after");
}

/* Tag values must be numbers within the range of the tag's type; atoi()
 * took "abc" as 0 and wrapped values that did not fit. */
TEST_F(TiffSet, InvalidTagValuesFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-s", "ImageDescription", "x"}, /* ASCII: not parsed */
        {"-s", "274", "abc"},            /* SHORT */
        {"-s", "274", "65536"},          /* SHORT */
        {"-s", "274", "-1"},             /* SHORT */
        {"-s", "282", "72dpi"},          /* RATIONAL */
        {"-s", "BitsPerSample", "8x"},   /* SHORT */
    };
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.push_back(copy_);
        const ToolResult result = runTool("tiffset", argv);
        if (args[1] == "ImageDescription")
        {
            EXPECT_EQ(result.exitCode, 0) << result.errors;
            continue;
        }
        EXPECT_TRUE(failsWith(result, 1, "Invalid value"))
            << args[1] << " " << args.back();
    }
}

TEST_F(TiffSet, InvalidDirectoryNumbersFail)
{
    EXPECT_TRUE(
        failsWith(runTool("tiffset", {"-d", "0x", "-s", "274", "1", copy_}), 1,
                  "Failed to set directory=0x"));
    EXPECT_TRUE(
        failsWith(runTool("tiffset", {"-sd", "-8", "-s", "274", "1", copy_}), 1,
                  "Failed to set sub directory=-8"));
}

TEST_F(TiffSet, InvalidCountFails)
{
    /* SampleFormat takes a count, then that many values. */
    EXPECT_TRUE(
        failsWith(runTool("tiffset", {"-s", "SampleFormat", "1x", "1", copy_}),
                  1, "Invalid count"));
}
