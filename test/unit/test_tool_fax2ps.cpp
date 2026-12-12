/*
 * Black-box tests of the fax2ps command-line tool (tools/fax2ps.c), run as
 * a child process through tool_runner.h.
 *
 * fax2ps writes PostScript for every bilevel page of its inputs to
 * standard output; with no operands it reads a TIFF from standard input
 * (the null device under tool_runner.h).
 *
 * All of the pages of all of the inputs form one PostScript document.
 * An input that cannot be opened, a page that is not a CCITT fax image
 * and a -p page that does not exist are reported and make the exit
 * status 1; the pages that could be converted are still written.  When
 * no page is written, there is no output at all.
 *
 * The facsimile tests use test/images/testfax4.tiff and are skipped when
 * the CCITT Group 4 codec is not configured.
 */

#include <cstddef>
#include <string>

#include <gtest/gtest.h>
#include <vector>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::contains;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: fax2ps [options] [input.tif ...]";
const char *const kFax = "testfax4.tiff";

#define SKIP_WITHOUT_FAX4()                                                    \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))                     \
            GTEST_SKIP() << "CCITT Group 4 support is not configured";         \
    } while (0)

size_t countOccurrences(const std::string &text, const std::string &phrase)
{
    size_t count = 0;
    for (size_t at = text.find(phrase); at != std::string::npos;
         at = text.find(phrase, at + phrase.size()))
    {
        count++;
    }
    return count;
}

/* The run produced a complete PostScript trailer for @p pages pages. */
void expectTrailer(const ToolResult &result, int pages)
{
    EXPECT_TRUE(contains(result.output, "%%Trailer\n")) << result.output;
    EXPECT_TRUE(
        contains(result.output, "%%Pages: " + std::to_string(pages) + "\n"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "%%EOF\n")) << result.output;
}

} // namespace

/* ------------------------------ fax2ps CLI ------------------------------ */

TEST(Fax2PsCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-h"}), 0, Stream::Out, kUsage));
}

TEST(Fax2PsCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-Q", "in.tif"}), 1, Stream::Err,
                           kUsage));
}

TEST(Fax2PsCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-p"}), 1, Stream::Err, kUsage));
}

TEST(Fax2PsCli, NoOperandsWithEmptyStdinFails)
{
    const ToolResult result = runTool("fax2ps", {});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "Can not open, or not a TIFF file."))
        << result.errors;
    EXPECT_TRUE(result.output.empty()) << result.output;
}

TEST(Fax2PsCli, MissingInputFails)
{
    const ToolResult result = runTool("fax2ps", {"tool_fax2ps_no_such.tif"});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "tool_fax2ps_no_such.tif: Can not "
                                        "open, or not a TIFF file."))
        << result.errors;
    EXPECT_TRUE(result.output.empty()) << result.output;
}

TEST(Fax2PsCli, NonFaxInputIsReported)
{
    const ToolResult result =
        runTool("fax2ps", {imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "not a CCITT fax image"))
        << result.errors;
    EXPECT_TRUE(result.output.empty()) << result.output;
}

TEST(Fax2PsCli, MissingPageFails)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {"-p", "9", imagePath(kFax)});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "No page number 9")) << result.errors;
    EXPECT_TRUE(result.output.empty()) << result.output;
}

TEST(Fax2PsCli, GoodAndMissingInputFails)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result =
        runTool("fax2ps", {imagePath(kFax), "tool_fax2ps_no_such.tif"});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "tool_fax2ps_no_such.tif"))
        << result.errors;
    EXPECT_EQ(countOccurrences(result.output, "%!PS-Adobe-3.0"), 1u);
    EXPECT_TRUE(contains(result.output, "%%Page: 1 1\n")) << result.output;
    expectTrailer(result, 1);
}

/* ---------------------------- fax2ps convert ---------------------------- */

TEST(Fax2PsConvert, ProducesPostScript)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    EXPECT_EQ(result.output.rfind("%!PS-Adobe-3.0\n", 0), 0u)
        << result.output.substr(0, 80);
    EXPECT_TRUE(contains(result.output, "%%Creator: fax2ps\n"));
    EXPECT_TRUE(contains(result.output, "%%EndProlog\n"));
    EXPECT_TRUE(contains(result.output, "showpage"));
    expectTrailer(result, 1);
}

TEST(Fax2PsConvert, PageSelection)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {"-p", "1", imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    expectTrailer(result, 1);
}

TEST(Fax2PsConvert, MultipleInputsMakeOneDocument)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result =
        runTool("fax2ps", {imagePath(kFax), imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    expectTrailer(result, 2);
    EXPECT_EQ(countOccurrences(result.output, "%!PS-Adobe-3.0"), 1u);
    EXPECT_EQ(countOccurrences(result.output, "%%BeginProlog"), 1u);
    EXPECT_EQ(countOccurrences(result.output, "%%EndProlog"), 1u);
    EXPECT_TRUE(contains(result.output, "%%Page: 1 1\n")) << result.output;
    EXPECT_TRUE(contains(result.output, "%%Page: 2 2\n")) << result.output;
    EXPECT_EQ(countOccurrences(result.output, "%%Trailer"), 1u);
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Fax2PsCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-H", "abc"}, {"-W", "8.5in"}, {"-p", "65536"},
        {"-x", "x"},   {"-y", ""},      {"-l", "12x"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("fax2ps", argv), 1,
                                         tifftest::Stream::Err, kUsage))
            << args[0] << " " << args[1];
    }
}
