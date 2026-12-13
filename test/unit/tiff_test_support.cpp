/*
 * Shared support code for the libtiff unit tests.
 */

#include "tiff_test_support.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tifftest
{

tmsize_t MemoryTiff::readProc(thandle_t h, void *buf, tmsize_t size)
{
    auto *m = static_cast<MemoryTiff *>(h);
    if (m->readCalls_++ >= m->readFailAt_)
    {
        if (m->readFailResult_ < 0)
        {
            return static_cast<tmsize_t>(-1);
        }
        if (m->readFailResult_ < size)
        {
            size = m->readFailResult_;
        }
    }
    if (size <= 0 || m->pos_ >= m->data_.size())
    {
        return 0;
    }
    uint64_t avail = m->data_.size() - m->pos_;
    uint64_t n = static_cast<uint64_t>(size) < avail
                     ? static_cast<uint64_t>(size)
                     : avail;
    std::memcpy(buf, m->data_.data() + m->pos_, static_cast<size_t>(n));
    m->pos_ += n;
    return static_cast<tmsize_t>(n);
}

tmsize_t MemoryTiff::writeProc(thandle_t h, void *buf, tmsize_t size)
{
    auto *m = static_cast<MemoryTiff *>(h);
    if (m->writeCalls_++ >= m->writeFailAt_)
    {
        return static_cast<tmsize_t>(-1);
    }
    if (size <= 0)
    {
        return 0;
    }
    uint64_t end = m->pos_ + static_cast<uint64_t>(size);
    if (end > m->data_.size())
    {
        m->data_.resize(static_cast<size_t>(end), 0); /* zero-fills any gap */
    }
    std::memcpy(m->data_.data() + m->pos_, buf, static_cast<size_t>(size));
    m->pos_ = end;
    return size;
}

toff_t MemoryTiff::seekProc(thandle_t h, toff_t off, int whence)
{
    auto *m = static_cast<MemoryTiff *>(h);
    const uint64_t call = m->seekCalls_++;
    if (call >= m->seekFailAt_ && call < m->seekFailEnd_)
    {
        return static_cast<toff_t>(-1);
    }
    switch (whence)
    {
        case SEEK_SET:
            m->pos_ = off;
            break;
        case SEEK_CUR:
            m->pos_ += off;
            break;
        case SEEK_END:
            m->pos_ = m->data_.size() + off;
            break;
        default:
            return static_cast<toff_t>(-1);
    }
    /* Seeking past the end is allowed; the gap is zero-filled on write. */
    return m->pos_;
}

int MemoryTiff::closeProc(thandle_t) { return 0; }

toff_t MemoryTiff::sizeProc(thandle_t h)
{
    auto *m = static_cast<MemoryTiff *>(h);
    return m->sizeFails_ ? 0 : m->data_.size();
}

int MemoryTiff::mapProc(thandle_t h, void **base, toff_t *size)
{
    auto *m = static_cast<MemoryTiff *>(h);
    m->mapCalls_++;
    *base = m->data_.data();
    *size = m->data_.size();
    return 1;
}

void MemoryTiff::unmapProc(thandle_t h, void *, toff_t)
{
    static_cast<MemoryTiff *>(h)->unmapCalls_++;
}

TIFF *MemoryTiff::open(const char *mode, TIFFOpenOptions *opts)
{
    pos_ = 0;
    if (mode[0] == 'w')
    {
        data_.clear();
    }
    return TIFFClientOpenExt("memory.tif", mode, this, readProc, writeProc,
                             seekProc, closeProc, sizeProc,
                             mapEnabled_ ? mapProc : nullptr,
                             mapEnabled_ ? unmapProc : nullptr, opts);
}

namespace
{

std::string formatMessage(const char *module, const char *fmt, va_list ap)
{
    char buf[1024];
    int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string msg;
    if (module != nullptr)
    {
        msg += module;
        msg += ": ";
    }
    if (n > 0)
    {
        msg += buf;
    }
    return msg;
}

int captureError(TIFF *, void *user_data, const char *module, const char *fmt,
                 va_list ap)
{
    auto *v = static_cast<std::vector<std::string> *>(user_data);
    v->push_back(formatMessage(module, fmt, ap));
    return 1; /* handled: suppress the global handler */
}

} // namespace

ErrorCapture::ErrorCapture() : opts_(TIFFOpenOptionsAlloc())
{
    TIFFOpenOptionsSetErrorHandlerExtR(opts_, captureError, &errors_);
    TIFFOpenOptionsSetWarningHandlerExtR(opts_, captureError, &warnings_);
}

ErrorCapture::~ErrorCapture() { TIFFOpenOptionsFree(opts_); }

bool ErrorCapture::errorsContain(const char *substr) const
{
    for (const auto &e : errors_)
    {
        if (e.find(substr) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

GlobalDiagnostics::GlobalDiagnostics()
    : error_(TIFFSetErrorHandler(onError)),
      errorExt_(TIFFSetErrorHandlerExt(nullptr)),
      warning_(TIFFSetWarningHandler(onWarning)),
      warningExt_(TIFFSetWarningHandlerExt(nullptr))
{
    errors().clear();
    warnings().clear();
}

GlobalDiagnostics::~GlobalDiagnostics()
{
    TIFFSetErrorHandler(error_);
    TIFFSetErrorHandlerExt(errorExt_);
    TIFFSetWarningHandler(warning_);
    TIFFSetWarningHandlerExt(warningExt_);
}

std::vector<std::string> &GlobalDiagnostics::errors()
{
    static std::vector<std::string> v;
    return v;
}

std::vector<std::string> &GlobalDiagnostics::warnings()
{
    static std::vector<std::string> v;
    return v;
}

bool GlobalDiagnostics::errorsContain(const char *substr)
{
    for (const auto &e : errors())
    {
        if (e.find(substr) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

void GlobalDiagnostics::onError(const char *module, const char *fmt, va_list ap)
{
    errors().push_back(formatMessage(module, fmt, ap));
}

void GlobalDiagnostics::onWarning(const char *module, const char *fmt,
                                  va_list ap)
{
    warnings().push_back(formatMessage(module, fmt, ap));
}

::testing::AssertionResult isDiag(const std::string &msg,
                                  const std::string &module,
                                  std::initializer_list<std::string> phrases)
{
    if (msg.compare(0, module.size() + 2, module + ": ") != 0)
    {
        return ::testing::AssertionFailure()
               << "\"" << msg << "\" is not reported by " << module;
    }
    for (const auto &p : phrases)
    {
        if (msg.find(p) == std::string::npos)
        {
            return ::testing::AssertionFailure()
                   << "\"" << msg << "\" does not contain \"" << p << "\"";
        }
    }
    return ::testing::AssertionSuccess();
}

FILE *openScratchFile()
{
#ifdef _WIN32
    return std::tmpfile();
#else
    /* mkstemp() with a private umask, then unlink the name at once: the
     * open stream is the only way to reach the file. */
    const char *dir = std::getenv("TMPDIR");
    if (dir == nullptr || *dir == '\0')
    {
        dir = "/tmp";
    }
    std::string path = std::string(dir) + "/libtiff-unit-XXXXXX";
    const mode_t mask = umask(077);
    const int fd = mkstemp(path.data());
    umask(mask);
    if (fd < 0)
    {
        return nullptr;
    }
    (void)unlink(path.c_str());
    FILE *fp = fdopen(fd, "w+b");
    if (fp == nullptr)
    {
        (void)close(fd);
    }
    return fp;
#endif
}

} // namespace tifftest
