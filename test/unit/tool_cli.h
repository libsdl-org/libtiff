/*
 * Shared assertions for the command-line argument tests of the
 * unit_tool_* suites.  Header-only; include after tool_runner.h.
 *
 * Each tool suite checks the rows of the standard argument matrix that
 * apply to its tool: no arguments, a help option, an unknown option, an
 * option missing its value, an invalid option value, too few or too many
 * operands, a missing or non-TIFF input, and an output that cannot be
 * created.  The usual contract is usage text on stderr and a non-zero
 * exit status for a bad command line, and usage text on stdout with exit
 * status 0 for an explicit help request.  The tests characterise what
 * each tool does; where a tool departs from that contract the test pins
 * the current behaviour and says so in a comment.
 *
 * Every helper also requires that the tool exited normally rather than
 * being killed by a signal, so a crash on a bad command line always fails
 * the test.
 */

#ifndef TIFF_TEST_TOOL_CLI_H
#define TIFF_TEST_TOOL_CLI_H

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "tool_runner.h"

namespace tifftest
{

/* A captured output stream of a tool run. */
enum class Stream
{
    Out, /* standard output */
    Err  /* standard error */
};

inline bool contains(const std::string &text, const std::string &phrase)
{
    return text.find(phrase) != std::string::npos;
}

inline bool fileExists(const std::string &path)
{
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

/* @p errors carries a getopt diagnostic naming option @p letter.  The
 * wording is the C library's: BSD libc and libtiff's port/getopt.c write
 * "... -- X", glibc "... -- 'X'", and musl "...: X". */
inline bool getoptMentions(const std::string &errors, char letter)
{
    return contains(errors, std::string("-- ") + letter + "\n") ||
           contains(errors, std::string("-- '") + letter + "'") ||
           contains(errors, std::string(": ") + letter + "\n");
}

/* The tool could not be started at all: on Windows the loader reports
 * STATUS_DLL_NOT_FOUND (0xC0000135) as the exit status when a DLL the
 * executable needs is missing.  Never true elsewhere. */
inline bool failedToLoad(const ToolResult &r)
{
#ifdef _WIN32
    return !r.signalled && static_cast<unsigned>(r.exitCode) == 0xC0000135u;
#else
    (void)r;
    return false;
#endif
}

/* Create a FIFO (named pipe) at @p path, standing in for an output that is
 * not a regular file, such as /dev/null.  False where FIFOs are not
 * available (Windows) or on failure. */
inline bool makeFifo(const std::string &path)
{
#ifdef _WIN32
    (void)path;
    return false;
#else
    return ::mkfifo(path.c_str(), 0600) == 0;
#endif
}

/* @p path exists and is a FIFO. */
inline bool isFifo(const std::string &path)
{
    std::error_code ec;
    return std::filesystem::is_fifo(path, ec);
}

/* Write @p text to @p path (binary mode); false on failure. */
inline bool writeTextFile(const std::string &path, const std::string &text)
{
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
    {
        return false;
    }
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && ok;
}

namespace internal
{

inline std::string describeRun(const ToolResult &r)
{
    std::string text = "exit status " + std::to_string(r.exitCode);
    if (r.signalled)
    {
        text += " (killed by a signal)";
    }
    text += "\n--- stdout ---\n" + r.output;
    text += "\n--- stderr ---\n" + r.errors;
    return text;
}

} // namespace internal

/*
 * The tool printed its usage text (identified by @p marker) on @p where,
 * nothing on the other stream, and exited normally with @p exitCode.
 */
inline testing::AssertionResult showsUsage(const ToolResult &r, int exitCode,
                                           Stream where,
                                           const std::string &marker)
{
    const std::string &chosen = where == Stream::Out ? r.output : r.errors;
    const std::string &other = where == Stream::Out ? r.errors : r.output;
    const char *chosenName = where == Stream::Out ? "stdout" : "stderr";
    const char *otherName = where == Stream::Out ? "stderr" : "stdout";
    if (r.signalled)
    {
        return testing::AssertionFailure()
               << "the tool was killed by a signal\n"
               << internal::describeRun(r);
    }
    if (r.exitCode != exitCode)
    {
        return testing::AssertionFailure()
               << "expected exit status " << exitCode << "\n"
               << internal::describeRun(r);
    }
    if (!contains(chosen, marker))
    {
        return testing::AssertionFailure()
               << "\"" << marker << "\" not found on " << chosenName << "\n"
               << internal::describeRun(r);
    }
    if (!other.empty())
    {
        return testing::AssertionFailure()
               << "expected nothing on " << otherName << "\n"
               << internal::describeRun(r);
    }
    return testing::AssertionSuccess();
}

/*
 * The tool exited normally with @p exitCode and wrote @p stderrMarker on
 * stderr.  Standard output is not checked.
 */
inline testing::AssertionResult failsWith(const ToolResult &r, int exitCode,
                                          const std::string &stderrMarker)
{
    if (r.signalled)
    {
        return testing::AssertionFailure()
               << "the tool was killed by a signal\n"
               << internal::describeRun(r);
    }
    if (r.exitCode != exitCode)
    {
        return testing::AssertionFailure()
               << "expected exit status " << exitCode << "\n"
               << internal::describeRun(r);
    }
    if (!contains(r.errors, stderrMarker))
    {
        return testing::AssertionFailure()
               << "\"" << stderrMarker << "\" not found on stderr\n"
               << internal::describeRun(r);
    }
    return testing::AssertionSuccess();
}

/*
 * Scratch file names for one test.  add() removes any file left under the
 * name by an earlier run, so an "output not created" check cannot pass on
 * a stale file, and the destructor removes every registered file however
 * the test ends.
 */
class ScratchFiles
{
  public:
    ScratchFiles() = default;
    ScratchFiles(const ScratchFiles &) = delete;
    ScratchFiles &operator=(const ScratchFiles &) = delete;

    ~ScratchFiles()
    {
        /* The names are held as paths, so that removal cannot throw. */
        for (const std::filesystem::path &name : names_)
        {
            std::error_code ec;
            std::filesystem::remove(name, ec);
        }
    }

    /* Remove @p name if it exists, register it, and return it. */
    std::string add(const std::string &name)
    {
        std::error_code ec;
        std::filesystem::remove(name, ec);
        names_.push_back(name);
        return name;
    }

  private:
    std::vector<std::filesystem::path> names_;
};

} // namespace tifftest

#endif /* TIFF_TEST_TOOL_CLI_H */
