/*
 * Black-box tests of the tiff2ps command-line tool (tools/tiff2ps.c),
 * run as a child process through tool_runner.h.
 *
 * These tests replace the tiff2ps shell scripts and their CMake twins:
 *  - tiff2ps-PS1.sh / add_stdout_test(tiff2ps ps-1)  -> Tiff2PsGolden/ps1
 *  - tiff2ps-PS2.sh / ps-2                           -> Tiff2PsGolden/ps2
 *  - tiff2ps-PS3.sh / ps-3                           -> Tiff2PsGolden/ps3
 *  - tiff2ps-EPS1.sh / eps-1                         -> Tiff2PsGolden/eps1
 *
 * Each case captures the tool's stdout and compares it to the reference
 * PostScript in test/refs, with the same allowances the scripts' diff
 * made: the %%CreationDate: and %%Title: lines are ignored, and runs of
 * blanks compare equal to a single blank (diff -b).
 */

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::imagePath;
using tifftest::refPath;
using tifftest::runTool;
using tifftest::ToolResult;

namespace
{

/* Split into lines, dropping the generated header lines the reference
 * cannot pin and collapsing every run of blanks to one space with
 * trailing blanks removed (the scripts' "diff -b"). */
std::vector<std::string> canonicalPsLines(const std::string &text)
{
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line))
    {
        if (line.rfind("%%CreationDate:", 0) == 0 ||
            line.rfind("%%Title:", 0) == 0)
        {
            continue;
        }
        std::string folded;
        bool blank = false;
        for (char c : line)
        {
            /* '\r' counts as a blank so a reference checked out with
             * CRLF line endings (git text=auto on Windows) compares
             * equal to the LF-normalised tool output. */
            if (c == ' ' || c == '\t' || c == '\r')
            {
                blank = true;
                continue;
            }
            if (blank && !folded.empty())
            {
                folded.push_back(' ');
            }
            blank = false;
            folded.push_back(c);
        }
        lines.push_back(std::move(folded));
    }
    return lines;
}

std::string slurpFile(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

struct PsCase
{
    const char *name;  /* test case name */
    const char *flags; /* space-separated tiff2ps options */
    const char *ref;   /* reference file under test/refs */
};

class Tiff2PsGolden : public testing::TestWithParam<PsCase>
{
};

TEST_P(Tiff2PsGolden, StdoutMatchesTheReference)
{
    const PsCase &param = GetParam();

    std::vector<std::string> args;
    std::istringstream flags(param.flags);
    std::string flag;
    while (flags >> flag)
    {
        args.push_back(flag);
    }
    args.push_back(imagePath("miniswhite-1c-1b.tiff"));

    ToolResult result = runTool("tiff2ps", args);
    ASSERT_EQ(result.exitCode, 0) << "tiff2ps failed; stderr:\n"
                                  << result.errors;

    const std::vector<std::string> expected =
        canonicalPsLines(slurpFile(refPath(param.ref)));
    const std::vector<std::string> actual = canonicalPsLines(result.output);
    ASSERT_FALSE(expected.empty()) << "reference missing: " << param.ref;

    const size_t common = std::min(expected.size(), actual.size());
    for (size_t i = 0; i < common; i++)
    {
        ASSERT_EQ(actual[i], expected[i])
            << "first difference at canonical line " << i + 1 << " of "
            << param.ref;
    }
    EXPECT_EQ(actual.size(), expected.size());
}

std::string psCaseName(const testing::TestParamInfo<PsCase> &info)
{
    return info.param.name;
}

INSTANTIATE_TEST_SUITE_P(
    Levels, Tiff2PsGolden,
    testing::Values(PsCase{"ps1", "-a -p -1", "o-tiff2ps-PS1.ps"},
                    PsCase{"ps2", "-a -p -2", "o-tiff2ps-PS2.ps"},
                    PsCase{"ps3", "-a -p -3", "o-tiff2ps-PS3.ps"},
                    PsCase{"eps1", "-e -1", "o-tiff2ps-EPS1.ps"}),
    psCaseName);

} /* namespace */

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiff2ps. */

namespace
{
const char *const kCliUsage = "usage: tiff2ps [options] input.tif ...";
} // namespace

TEST(Tiff2PsCli, NoOperandsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2ps", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2PsCli, HIsPageHeightNotHelp)
{
    const ToolResult bare = runTool("tiff2ps", {"-h"});
    EXPECT_TRUE(
        tifftest::showsUsage(bare, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::getoptMentions(bare.errors, 'h')) << bare.errors;
    const ToolResult height =
        runTool("tiff2ps", {"-h", "5", imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(height.exitCode, 0) << height.errors;
    EXPECT_TRUE(tifftest::contains(height.output, "%!PS-Adobe-3.0"))
        << height.output.substr(0, 80);
}

TEST(Tiff2PsCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiff2ps", {"-Q", imagePath("minisblack-1c-8b.tiff")}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2PsCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2ps", {"-d"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(Tiff2PsCli, MissingInputShowsUsageAndFails)
{
    /* No page was converted, so tiff2ps falls through to usage(). */
    const ToolResult result =
        runTool("tiff2ps", {"tool_tiff2ps_cli_no_such.tif"});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(
        tifftest::contains(result.errors, "tool_tiff2ps_cli_no_such.tif"))
        << result.errors;
}

TEST(Tiff2PsCli, NonTiffInputShowsUsageAndFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiff2ps_cli_junk.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    const ToolResult result = runTool("tiff2ps", {junk});
    EXPECT_TRUE(
        tifftest::showsUsage(result, 1, tifftest::Stream::Err, kCliUsage));
    EXPECT_TRUE(tifftest::contains(result.errors, "Not a TIFF"))
        << result.errors;
}

/* A numeric option argument that is not a number, has trailing
 * characters, or does not fit its type, is rejected rather than taken as
 * a different value. */
TEST(Tiff2PsCli, InvalidNumbersShowUsageAndFail)
{
    const std::vector<std::vector<std::string>> cases = {
        {"-b", "abc"}, {"-d", "1x"}, {"-i", "yes"}, {"-h", "11in"}, {"-H", "x"},
        {"-W", "x"},   {"-L", "x"},  {"-l", "x"},   {"-w", "x"}};
    for (const auto &args : cases)
    {
        std::vector<std::string> argv = args;
        argv.emplace_back("in.tif");
        argv.emplace_back("out.tif");
        EXPECT_TRUE(tifftest::showsUsage(runTool("tiff2ps", argv), 1,
                                         tifftest::Stream::Err, kCliUsage))
            << args[0] << " " << args[1];
    }
}

TEST(Tiff2PsCli, NonNumericRotationFails)
{
    EXPECT_TRUE(tifftest::failsWith(runTool("tiff2ps", {"-r", "90x", "in.tif"}),
                                    1, "Rotation angle must be"));
}
