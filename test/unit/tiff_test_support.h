/*
 * Shared support code for the libtiff unit tests.
 *
 * Provides an in-memory TIFF file (so that tests never touch the disk),
 * helpers for capturing the diagnostics emitted by the library, and a
 * check for diagnostic messages.
 */

#ifndef TIFF_TEST_SUPPORT_H
#define TIFF_TEST_SUPPORT_H

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiffio.h"

namespace tifftest
{

/**
 * A TIFF file held in memory, accessed through TIFFClientOpenExt().
 *
 * The backing store grows as the file is written.  Only one TIFF handle
 * should be open on a MemoryTiff at a time.  The MemoryTiff (and any
 * ErrorCapture passed to open()) must outlive the TIFF handle: call
 * TIFFClose() before either is destroyed.
 */
class MemoryTiff
{
  public:
    MemoryTiff() = default;
    MemoryTiff(const MemoryTiff &) = delete;
    MemoryTiff &operator=(const MemoryTiff &) = delete;

    /** The file contents; may be filled directly to create test input. */
    std::vector<uint8_t> &data() { return data_; }

    /**
     * Open the in-memory file with the given TIFFOpen() mode string.
     * Opening for write ("w") discards existing contents.  The caller
     * closes the returned handle with TIFFClose().
     *
     * @param mode  mode string, e.g. "r", "w", "wb" (big-endian), "r+"
     * @param opts  optional open options (e.g. ErrorCapture::options())
     * @return the open handle, or nullptr on failure
     */
    TIFF *open(const char *mode, TIFFOpenOptions *opts = nullptr);

    /**
     * Fault injection: let the next n calls of the given kind succeed,
     * then fail every subsequent call until resetFaults().  A failing
     * read or write returns -1 and a failing seek returns (toff_t)-1,
     * as the POSIX I/O functions do.  Faults persist across open(), so
     * they can also target the reads and seeks of the open itself.
     */
    void failReadsAfter(uint64_t n) { failReadsAfter(n, -1); }

    /**
     * As failReadsAfter(n), but a failing read returns `result` instead of
     * -1: zero, as some backends do on an error, or a short count, in which
     * case it transfers at most that many bytes and advances the position
     * by them.
     */
    void failReadsAfter(uint64_t n, tmsize_t result)
    {
        readFailAt_ = readCalls_ + n;
        readFailResult_ = result;
    }
    void failWritesAfter(uint64_t n) { writeFailAt_ = writeCalls_ + n; }
    void failSeeksAfter(uint64_t n)
    {
        seekFailAt_ = seekCalls_ + n;
        seekFailEnd_ = kNoFault;
    }

    /**
     * Fault injection: let the next n seeks succeed, fail the one after
     * them, and let every later seek succeed again.
     */
    void failOneSeekAfter(uint64_t n)
    {
        seekFailAt_ = seekCalls_ + n;
        seekFailEnd_ = seekFailAt_ + 1;
    }

    /**
     * Fault injection: make the size procedure return zero, as the native
     * backends do when the query fails, until resetFaults().
     */
    void failSizeQueries() { sizeFails_ = true; }

    /** Clear every injected fault; all calls succeed again. */
    void resetFaults()
    {
        readFailAt_ = kNoFault;
        writeFailAt_ = kNoFault;
        seekFailAt_ = kNoFault;
        seekFailEnd_ = kNoFault;
        sizeFails_ = false;
    }

    /** Procedure calls (failed ones included) since construction. */
    uint64_t readCalls() const { return readCalls_; }
    uint64_t writeCalls() const { return writeCalls_; }
    uint64_t seekCalls() const { return seekCalls_; }

    /**
     * Provide a working memory-map procedure to subsequent open()
     * calls, so that "rM" opens read through the mapping.  While a
     * mapped handle is open the backing store must not grow or be
     * reassigned: write through the handle only to an unmapped file.
     */
    void enableMap(bool enable) { mapEnabled_ = enable; }

    /** Map and unmap procedure calls since construction. */
    uint64_t mapCalls() const { return mapCalls_; }
    uint64_t unmapCalls() const { return unmapCalls_; }

  private:
    static constexpr uint64_t kNoFault = UINT64_MAX;

    std::vector<uint8_t> data_;
    uint64_t pos_ = 0;
    uint64_t readCalls_ = 0;
    uint64_t writeCalls_ = 0;
    uint64_t seekCalls_ = 0;
    uint64_t readFailAt_ = kNoFault;
    /* Result of a failing read: -1, or at most this many bytes. */
    tmsize_t readFailResult_ = -1;
    uint64_t writeFailAt_ = kNoFault;
    uint64_t seekFailAt_ = kNoFault;
    /* First seek call past a one-shot fault; kNoFault for a lasting one. */
    uint64_t seekFailEnd_ = kNoFault;
    bool sizeFails_ = false;
    bool mapEnabled_ = false;
    uint64_t mapCalls_ = 0;
    uint64_t unmapCalls_ = 0;

    static tmsize_t readProc(thandle_t h, void *buf, tmsize_t size);
    static tmsize_t writeProc(thandle_t h, void *buf, tmsize_t size);
    static toff_t seekProc(thandle_t h, toff_t off, int whence);
    static int closeProc(thandle_t h);
    static toff_t sizeProc(thandle_t h);
    static int mapProc(thandle_t h, void **base, toff_t *size);
    static void unmapProc(thandle_t h, void *base, toff_t size);
};

/**
 * Captures library error and warning messages instead of printing them.
 *
 * Pass options() when opening a file; messages for that handle are
 * recorded and not passed on to the global handlers.
 */
class ErrorCapture
{
  public:
    ErrorCapture();
    ~ErrorCapture();
    ErrorCapture(const ErrorCapture &) = delete;
    ErrorCapture &operator=(const ErrorCapture &) = delete;

    /** Open options with the capturing handlers installed. */
    TIFFOpenOptions *options() { return opts_; }

    const std::vector<std::string> &errors() { return errors_; }

    const std::vector<std::string> &warnings() { return warnings_; }

    /** True if any captured error message contains substr. */
    bool errorsContain(const char *substr) const;

  private:
    TIFFOpenOptions *opts_;
    std::vector<std::string> errors_;
    std::vector<std::string> warnings_;
};

/**
 * Captures diagnostics sent to the global handlers, for calls that have no
 * TIFF handle or whose handle carries no per-handle handlers.  Restores
 * all four previous handlers on destruction.
 *
 * The plain error and warning handlers record into errors() and
 * warnings(); the Ext handlers are cleared so that each message is
 * recorded once and nothing reaches stderr.  The recorded messages are
 * process-global state: create at most one GlobalDiagnostics at a time.
 */
class GlobalDiagnostics
{
  public:
    GlobalDiagnostics();
    ~GlobalDiagnostics();
    GlobalDiagnostics(const GlobalDiagnostics &) = delete;
    GlobalDiagnostics &operator=(const GlobalDiagnostics &) = delete;

    /** The errors recorded since the last guard was created. */
    static std::vector<std::string> &errors();

    /** The warnings recorded since the last guard was created. */
    static std::vector<std::string> &warnings();

    /** True if any recorded error message contains substr. */
    static bool errorsContain(const char *substr);

  private:
    static void onError(const char *module, const char *fmt, va_list ap);
    static void onWarning(const char *module, const char *fmt, va_list ap);

    TIFFErrorHandler error_;
    TIFFErrorHandlerExt errorExt_;
    TIFFErrorHandler warning_;
    TIFFErrorHandlerExt warningExt_;
};

/**
 * Whether `msg` is a diagnostic reported by `module` that contains each of
 * `phrases`.  Only the reporting module and discriminating phrases are
 * checked: the full wording of a diagnostic is not part of the API.
 */
::testing::AssertionResult isDiag(const std::string &msg,
                                  const std::string &module,
                                  std::initializer_list<std::string> phrases);

/**
 * Open an anonymous temporary file for reading and writing, for use as a
 * scratch stream such as the sink of TIFFPrintDirectory().  The file has
 * no name visible to other processes and is deleted when it is closed.
 * Returns nullptr if no temporary file could be created.
 */
FILE *openScratchFile();

} // namespace tifftest

#endif /* TIFF_TEST_SUPPORT_H */
