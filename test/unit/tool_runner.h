/*
 * Run a libtiff command-line tool as a child process, capturing its
 * standard output, standard error and exit status.  Header-only; used by
 * the unit_tool_* test programs.
 *
 * The output streams are redirected to temporary files rather than pipes,
 * so a tool may write any amount of output on either stream without
 * deadlocking the test.  Standard input is the null device.  The capture
 * files are created in the current working directory (the test program's
 * build directory under CTest), which is writable wherever the tests can
 * run at all, and are removed as soon as they are read.
 *
 * TIFFTEST_TOOLS_DIR must be defined by the build as the directory
 * holding the tool executables; toolPath() composes the full path (with
 * the .exe suffix on Windows).  Under Autotools the entries may be
 * libtool wrapper scripts, which execute like any other program.
 */
#ifndef TIFF_TEST_TOOL_RUNNER_H
#define TIFF_TEST_TOOL_RUNNER_H

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
/* Keep windows.h from defining the min/max macros, which break
 * std::min/std::max in the suites that include this header. */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tifftest
{

struct ToolResult
{
    /* The tool's exit status; -1 when it did not run or did not exit
     * normally (see signalled). */
    int exitCode = -1;
    /* True when the child was terminated by a signal (POSIX only). */
    bool signalled = false;
    std::string output; /* captured standard output */
    std::string errors; /* captured standard error */
};

/* The full path of the tool executable `name`. */
inline std::string toolPath(const char *name)
{
    std::string path = TIFFTEST_TOOLS_DIR;
    path += '/';
    path += name;
#ifdef _WIN32
    path += ".exe";
#endif
    return path;
}

namespace internal
{

/* With raw false, the capture is treated as text: the tools write text
 * to stdout and stderr, which the Windows C runtime expands to CRLF
 * line endings, and the tests assert on the POSIX text, so CRLF is
 * folded back to LF.  Raw capture (runToolRaw) returns the bytes
 * exactly as written, for tools that emit binary output on stdout. */
inline std::string slurpAndRemove(const std::string &path, bool raw = false)
{
    std::ostringstream text;
    {
        std::ifstream in(path, std::ios::binary);
        text << in.rdbuf();
    }
    (void)std::remove(path.c_str());
    std::string captured = text.str();
    if (!raw)
    {
        std::string::size_type at = 0;
        while ((at = captured.find("\r\n", at)) != std::string::npos)
        {
            captured.erase(at, 1);
        }
    }
    return captured;
}

/* A fresh name for a capture file in the current working directory. */
inline std::string captureName(const char *channel)
{
    static int counter = 0;
    std::ostringstream name;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const long pid = static_cast<long>(getpid());
#endif
    name << "tool-" << channel << "-" << pid << "-" << ++counter << ".txt";
    return name.str();
}

} // namespace internal

#ifdef _WIN32

/* Quote one argument for a Windows command line (MSVCRT argv rules). */
inline std::string quoteArgument(const std::string &arg)
{
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos)
    {
        return arg;
    }
    std::string quoted = "\"";
    size_t backslashes = 0;
    for (char c : arg)
    {
        if (c == '\\')
        {
            backslashes++;
            continue;
        }
        if (c == '"')
        {
            quoted.append(2 * backslashes + 1, '\\');
            backslashes = 0;
            quoted += '"';
            continue;
        }
        quoted.append(backslashes, '\\');
        backslashes = 0;
        quoted += c;
    }
    quoted.append(2 * backslashes, '\\');
    quoted += '"';
    return quoted;
}

inline ToolResult runTool(const std::string &exe,
                          const std::vector<std::string> &args,
                          bool rawStdout = false)
{
    ToolResult result;
    const std::string outPath = internal::captureName("out");
    const std::string errPath = internal::captureName("err");

    std::string commandLine = quoteArgument(exe);
    for (const std::string &arg : args)
    {
        commandLine += ' ';
        commandLine += quoteArgument(arg);
    }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;
    HANDLE hOut =
        CreateFileA(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE hErr =
        CreateFileA(errPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE hIn = CreateFileA("NUL", GENERIC_READ, 0, &sa, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE || hErr == INVALID_HANDLE_VALUE ||
        hIn == INVALID_HANDLE_VALUE)
    {
        return result;
    }

    /* The child inherits only its three standard handles, not every
     * inheritable handle of the test process (such as the pipes ctest
     * reads the test's output from).  It is also detached from the
     * console: its standard handles are files, so it never needs one.
     * In the Windows containers used by CI the console is carried over
     * named pipes, and tools occasionally failed at startup with
     * STATUS_ILLEGAL_FUNCTION (0xC00000AF), a named pipe error. */
    HANDLE inherited[] = {hIn, hOut, hErr};
    SIZE_T attributeSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
    std::vector<char> attributeStorage(attributeSize);
    LPPROC_THREAD_ATTRIBUTE_LIST attributes =
        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
    const bool listInitialised =
        attributeSize > 0 &&
        InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize);
    const bool haveAttributes =
        listInitialised && UpdateProcThreadAttribute(
                               attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                               inherited, sizeof(inherited), nullptr, nullptr);

    STARTUPINFOEXA si;
    ZeroMemory(&si, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = hIn;
    si.StartupInfo.hStdOutput = hOut;
    si.StartupInfo.hStdError = hErr;
    si.lpAttributeList = haveAttributes ? attributes : nullptr;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    std::vector<char> mutableCommandLine(commandLine.begin(),
                                         commandLine.end());
    mutableCommandLine.push_back('\0');
    const BOOL created = CreateProcessA(
        exe.c_str(), mutableCommandLine.data(), nullptr, nullptr, TRUE,
        DETACHED_PROCESS |
            (haveAttributes ? EXTENDED_STARTUPINFO_PRESENT : DWORD{0}),
        nullptr, nullptr, &si.StartupInfo, &pi);
    if (listInitialised)
    {
        DeleteProcThreadAttributeList(attributes);
    }
    CloseHandle(hIn);
    CloseHandle(hOut);
    CloseHandle(hErr);
    if (created)
    {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code))
        {
            result.exitCode = static_cast<int>(code);
        }
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    result.output = internal::slurpAndRemove(outPath, rawStdout);
    result.errors = internal::slurpAndRemove(errPath);
    return result;
}

#else /* POSIX */

inline ToolResult runTool(const std::string &exe,
                          const std::vector<std::string> &args,
                          bool rawStdout = false)
{
    ToolResult result;
    const std::string outPath = internal::captureName("out");
    const std::string errPath = internal::captureName("err");
    const int outFd = open(outPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    const int errFd = open(errPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (outFd < 0 || errFd < 0)
    {
        if (outFd >= 0)
        {
            close(outFd);
        }
        if (errFd >= 0)
        {
            close(errFd);
        }
        return result;
    }

    const pid_t pid = fork();
    if (pid == 0)
    {
        const int nullFd = open("/dev/null", O_RDONLY);
        if (nullFd >= 0)
        {
            dup2(nullFd, 0);
        }
        dup2(outFd, 1);
        dup2(errFd, 2);
        std::vector<char *> argv;
        argv.push_back(const_cast<char *>(exe.c_str()));
        for (const std::string &arg : args)
        {
            argv.push_back(const_cast<char *>(arg.c_str()));
        }
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127); /* exec failed */
    }
    close(outFd);
    close(errFd);
    if (pid > 0)
    {
        int status = 0;
        if (waitpid(pid, &status, 0) == pid)
        {
            if (WIFEXITED(status))
            {
                result.exitCode = WEXITSTATUS(status);
            }
            else if (WIFSIGNALED(status))
            {
                result.signalled = true;
            }
        }
    }
    result.output = internal::slurpAndRemove(outPath, rawStdout);
    result.errors = internal::slurpAndRemove(errPath);
    return result;
}

#endif

/* Run the tool called `name` from the build's tool directory. */
inline ToolResult runTool(const char *name,
                          const std::vector<std::string> &args)
{
    return runTool(toolPath(name), args);
}

/* As runTool, but the captured stdout keeps its bytes exactly as the
 * tool wrote them (no CRLF folding), for binary output such as PDF. */
inline ToolResult runToolRaw(const char *name,
                             const std::vector<std::string> &args)
{
    return runTool(toolPath(name), args, true);
}

} // namespace tifftest

#endif /* TIFF_TEST_TOOL_RUNNER_H */
