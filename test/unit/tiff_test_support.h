/*
 * Shared support code for the libtiff unit tests.
 *
 * Provides an in-memory TIFF file (so that tests never touch the disk) and
 * a helper for capturing the diagnostics emitted by the library.
 */

#ifndef TIFF_TEST_SUPPORT_H
#define TIFF_TEST_SUPPORT_H

#include <cstdint>
#include <string>
#include <vector>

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

  private:
    std::vector<uint8_t> data_;
    uint64_t pos_ = 0;

    static tmsize_t readProc(thandle_t h, void *buf, tmsize_t size);
    static tmsize_t writeProc(thandle_t h, void *buf, tmsize_t size);
    static toff_t seekProc(thandle_t h, toff_t off, int whence);
    static int closeProc(thandle_t h);
    static toff_t sizeProc(thandle_t h);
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

} // namespace tifftest

#endif /* TIFF_TEST_SUPPORT_H */
