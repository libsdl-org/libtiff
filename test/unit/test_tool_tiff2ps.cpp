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
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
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
        lines.push_back(folded);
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
