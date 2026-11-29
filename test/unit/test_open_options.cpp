/*
 * Black-box tests for TIFFOpenOptions (tif_open.c): allocation, the
 * per-handle memory limits, the per-handle error and warning handlers and
 * the unknown-tag warning switch.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture.  Diagnostic
 * handlers are tested directly with handlers local to this file rather than
 * through ErrorCapture, which is itself built on them.
 *
 * TIFFOpenOptionsFree(NULL) is not tested: neither the manual page
 * (doc/functions/TIFFOpenOptions.rst) nor tiffio.h documents it as safe.
 */

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* Owns a TIFFOpenOptions so that a failed ASSERT cannot leak it. */
using OptionsPtr =
    std::unique_ptr<TIFFOpenOptions, decltype(&TIFFOpenOptionsFree)>;

OptionsPtr allocOptions()
{
    return OptionsPtr(TIFFOpenOptionsAlloc(), &TIFFOpenOptionsFree);
}

std::string formatMessage(const char *module, const char *fmt, va_list ap)
{
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string msg = module ? std::string(module) + ": " : std::string();
    return msg + buf;
}

/*
 * Installs recording global error and warning handlers for its lifetime,
 * restoring the previous ones on destruction, so that tests can observe
 * whether messages reach the global handlers and nothing leaks to stderr.
 */
class GlobalDiagnostics
{
  public:
    GlobalDiagnostics()
        : prevError_(TIFFSetErrorHandler(&GlobalDiagnostics::onError)),
          prevWarning_(TIFFSetWarningHandler(&GlobalDiagnostics::onWarning))
    {
        errors().clear();
        warnings().clear();
    }

    ~GlobalDiagnostics()
    {
        TIFFSetErrorHandler(prevError_);
        TIFFSetWarningHandler(prevWarning_);
    }

    GlobalDiagnostics(const GlobalDiagnostics &) = delete;
    GlobalDiagnostics &operator=(const GlobalDiagnostics &) = delete;

    static std::vector<std::string> &errors()
    {
        static std::vector<std::string> v;
        return v;
    }

    static std::vector<std::string> &warnings()
    {
        static std::vector<std::string> v;
        return v;
    }

  private:
    static void onError(const char *module, const char *fmt, va_list ap)
    {
        errors().push_back(formatMessage(module, fmt, ap));
    }

    static void onWarning(const char *module, const char *fmt, va_list ap)
    {
        warnings().push_back(formatMessage(module, fmt, ap));
    }

    TIFFErrorHandler prevError_;
    TIFFErrorHandler prevWarning_;
};

/* What a per-handle handler saw on each call. */
struct HandlerCall
{
    TIFF *tif;
    void *userData;
    std::string message;
};

/* User data for the local handlers: records calls, returns `result`. */
struct HandlerLog
{
    int result = 1;
    std::vector<HandlerCall> calls;
};

int recordingHandler(TIFF *tif, void *user_data, const char *module,
                     const char *fmt, va_list ap)
{
    auto *log = static_cast<HandlerLog *>(user_data);
    log->calls.push_back({tif, user_data, formatMessage(module, fmt, ap)});
    return log->result;
}

/* Handler for the NULL-user-data case: records into a static log. */
std::vector<HandlerCall> &nullDataCalls()
{
    static std::vector<HandlerCall> v;
    return v;
}

int nullDataHandler(TIFF *tif, void *user_data, const char *module,
                    const char *fmt, va_list ap)
{
    nullDataCalls().push_back({tif, user_data, formatMessage(module, fmt, ap)});
    return 1;
}

bool anyContains(const std::vector<std::string> &v, const char *substr)
{
    for (const auto &s : v)
        if (s.find(substr) != std::string::npos)
            return true;
    return false;
}

constexpr uint32_t kWidth = 4;

/*
 * Write a single-row 8-bit greyscale image carrying the given ASCII tags,
 * each set to `text`.
 */
void writeImageWithStrings(MemoryTiff &mem, const std::vector<uint32_t> &tags,
                           const std::string &text)
{
    TiffPtr tif = adopt(mem.open("w"));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    for (uint32_t tag : tags)
        ASSERT_EQ(TIFFSetField(tif.get(), tag, text.c_str()), 1);
    std::vector<uint8_t> row(kWidth, 0);
    ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), 1);
}

/* True if the current directory has `tag` set to exactly `expected`. */
bool hasString(TIFF *tif, uint32_t tag, const std::string &expected)
{
    const char *value = nullptr;
    return TIFFGetField(tif, tag, &value) == 1 && value != nullptr &&
           expected == value;
}

/* The six ASCII tags used to build a directory with many large entries. */
const std::vector<uint32_t> kStringTags = {
    TIFFTAG_IMAGEDESCRIPTION, TIFFTAG_MAKE,   TIFFTAG_MODEL,
    TIFFTAG_SOFTWARE,         TIFFTAG_ARTIST, TIFFTAG_COPYRIGHT};

/*
 * Read/write a 16-bit value in the classic-TIFF byte buffer, honouring the
 * byte order given in its header ("II" little-endian, "MM" big-endian).
 */
bool bigEndian(const std::vector<uint8_t> &d) { return d[0] == 'M'; }

uint32_t get16(const std::vector<uint8_t> &d, size_t off)
{
    return bigEndian(d) ? (uint32_t{d[off]} << 8) | d[off + 1]
                        : (uint32_t{d[off + 1]} << 8) | d[off];
}

uint32_t get32(const std::vector<uint8_t> &d, size_t off)
{
    return bigEndian(d) ? (get16(d, off) << 16) | get16(d, off + 2)
                        : (get16(d, off + 2) << 16) | get16(d, off);
}

void put16(std::vector<uint8_t> &d, size_t off, uint32_t v)
{
    uint8_t hi = static_cast<uint8_t>(v >> 8);
    uint8_t lo = static_cast<uint8_t>(v & 0xff);
    d[off] = bigEndian(d) ? hi : lo;
    d[off + 1] = bigEndian(d) ? lo : hi;
}

/*
 * An unassigned tag id that sorts between PhotometricInterpretation (262)
 * and StripOffsets (273), so replacing ImageDescription (270) with it keeps
 * the directory in ascending tag order and provokes no unrelated
 * "tags are not sorted" warning.  Tags 267 and 268 are not defined by TIFF
 * 6.0 or by libtiff.
 */
constexpr uint32_t kUnknownTag = 268;

/*
 * Write a file with an ImageDescription, then patch that entry's tag id in
 * the first (classic TIFF) IFD to kUnknownTag.
 */
void writeImageWithUnknownTag(MemoryTiff &mem)
{
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(
        mem, {TIFFTAG_IMAGEDESCRIPTION}, "unknown tag payload"));
    std::vector<uint8_t> &d = mem.data();
    ASSERT_GE(d.size(), 8u);
    ASSERT_TRUE(d[0] == d[1] && (d[0] == 'I' || d[0] == 'M'));
    ASSERT_EQ(get16(d, 2), 42u); /* classic TIFF, not BigTIFF */
    size_t ifd = get32(d, 4);
    ASSERT_LE(ifd + 2, d.size());
    uint32_t count = get16(d, ifd);
    ASSERT_LE(ifd + 2 + size_t{count} * 12, d.size());
    for (uint32_t i = 0; i < count; ++i)
    {
        size_t entry = ifd + 2 + size_t{i} * 12;
        if (get16(d, entry) == TIFFTAG_IMAGEDESCRIPTION)
        {
            put16(d, entry, kUnknownTag);
            return;
        }
    }
    FAIL() << "ImageDescription entry not found in the first IFD";
}

/* ===================================================================
 * TIFFOpenOptionsAlloc / TIFFOpenOptionsFree
 * =================================================================== */

TEST(OpenOptionsAlloc, ReturnsNonNull)
{
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    EXPECT_NE(opts, nullptr);
    TIFFOpenOptionsFree(opts);
}

TEST(OpenOptionsAlloc, ReturnsDistinctObjects)
{
    OptionsPtr a = allocOptions();
    OptionsPtr b = allocOptions();
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_NE(a.get(), b.get());
}

/*
 * Repeated alloc/free cycles, including after setters have been used.  Any
 * leak here is reported when the suite runs under a leak checker (e.g.
 * AddressSanitizer); without one this checks that the round trip is
 * well-formed.
 */
TEST(OpenOptionsAlloc, AllocFreeRoundTripIsRepeatable)
{
    HandlerLog log;
    for (int i = 0; i < 1000; ++i)
    {
        TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
        ASSERT_NE(opts, nullptr);
        TIFFOpenOptionsSetMaxSingleMemAlloc(opts, 1 << 20);
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, 1 << 24);
        TIFFOpenOptionsSetErrorHandlerExtR(opts, recordingHandler, &log);
        TIFFOpenOptionsSetWarningHandlerExtR(opts, recordingHandler, &log);
        TIFFOpenOptionsSetWarnAboutUnknownTags(opts, 1);
        TIFFOpenOptionsFree(opts);
    }
    EXPECT_TRUE(log.calls.empty());
}

/*
 * Freshly allocated options impose no limits and install no handlers:
 * opening with them behaves as opening with no options at all.
 */
TEST(OpenOptionsAlloc, DefaultsBehaveLikeNoOptions)
{
    MemoryTiff mem;
    const std::string big(64 * 1024, 'd');
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, kStringTags, big));

    GlobalDiagnostics diag;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : kStringTags)
        EXPECT_TRUE(hasString(tif.get(), tag, big)) << "tag " << tag;
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/*
 * Documented: the options may be freed straight after a successful open.
 * The handle keeps the handlers (and their user data) it was opened with.
 */
TEST(OpenOptionsFree, OptionsMayBeFreedAfterOpen)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));

    HandlerLog errors;
    HandlerLog warnings;
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts, recordingHandler, &errors);
    TIFFOpenOptionsSetWarningHandlerExtR(opts, recordingHandler, &warnings);
    TIFF *raw = mem.open("r", opts);
    TIFFOpenOptionsFree(opts);
    TiffPtr tif = adopt(raw);
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Mod", "error %d", 1);
    TIFFWarningExtR(tif.get(), "Mod", "warning %d", 2);
    ASSERT_EQ(errors.calls.size(), 1u);
    EXPECT_EQ(errors.calls[0].message, "Mod: error 1");
    ASSERT_EQ(warnings.calls.size(), 1u);
    EXPECT_EQ(warnings.calls[0].message, "Mod: warning 2");
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ===================================================================
 * TIFFOpenOptionsSetErrorHandlerExtR / TIFFOpenOptionsSetWarningHandlerExtR
 * =================================================================== */

TEST(OpenOptionsErrorHandler, ReceivesHandleUserDataAndMessage)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(log.calls.empty());

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "value=%d text=%s", 42, "abc");
    ASSERT_EQ(log.calls.size(), 1u);
    EXPECT_EQ(log.calls[0].tif, tif.get());
    EXPECT_EQ(log.calls[0].userData, &log);
    EXPECT_EQ(log.calls[0].message, "Module: value=42 text=abc");
}

TEST(OpenOptionsErrorHandler, ReturningOneSuppressesGlobalHandler)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    log.result = 1;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "suppressed");
    EXPECT_EQ(log.calls.size(), 1u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(OpenOptionsErrorHandler, ReturningZeroAlsoCallsGlobalHandler)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    log.result = 0;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "passed on");
    EXPECT_EQ(log.calls.size(), 1u);
    ASSERT_EQ(GlobalDiagnostics::errors().size(), 1u);
    EXPECT_EQ(GlobalDiagnostics::errors()[0], "Module: passed on");
}

TEST(OpenOptionsErrorHandler, IsNotCalledForWarnings)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    /* No warning handler was set, so the warning goes to the global one. */
    GlobalDiagnostics diag;
    TIFFWarningExtR(tif.get(), "Module", "a warning");
    EXPECT_TRUE(log.calls.empty());
    ASSERT_EQ(GlobalDiagnostics::warnings().size(), 1u);
    EXPECT_EQ(GlobalDiagnostics::warnings()[0], "Module: a warning");
}

/*
 * Errors raised during TIFFClientOpenExt() before the handle exists reach
 * the handler with a NULL TIFF pointer but with the user data.
 */
TEST(OpenOptionsErrorHandler, EarlyOpenFailureGetsNullHandleAndUserData)
{
    MemoryTiff mem;
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);

    GlobalDiagnostics diag;
    TiffPtr tif = adopt(mem.open("q", opts.get())); /* bad mode */
    EXPECT_EQ(tif, nullptr);
    ASSERT_EQ(log.calls.size(), 1u);
    EXPECT_EQ(log.calls[0].tif, nullptr);
    EXPECT_EQ(log.calls[0].userData, &log);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

/* Documented: the user data pointer may be NULL. */
TEST(OpenOptionsErrorHandler, NullUserDataIsPassedThrough)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), nullDataHandler, nullptr);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    nullDataCalls().clear();
    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "no user data");
    ASSERT_EQ(nullDataCalls().size(), 1u);
    EXPECT_EQ(nullDataCalls()[0].tif, tif.get());
    EXPECT_EQ(nullDataCalls()[0].userData, nullptr);
    EXPECT_EQ(nullDataCalls()[0].message, "Module: no user data");
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

/* The handler set last on the options is the one the handle uses. */
TEST(OpenOptionsErrorHandler, LaterSetReplacesEarlierHandler)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog first;
    HandlerLog second;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &first);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &second);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "which");
    EXPECT_TRUE(first.calls.empty());
    ASSERT_EQ(second.calls.size(), 1u);
    EXPECT_EQ(second.calls[0].userData, &second);
}

/* Library-generated errors (not just direct TIFFErrorExtR calls). */
TEST(OpenOptionsErrorHandler, ReceivesLibraryErrors)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    /* Writing a scanline to a read-only handle is an error. */
    std::vector<uint8_t> row(kWidth, 0);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), -1);
    ASSERT_FALSE(log.calls.empty());
    EXPECT_EQ(log.calls[0].tif, tif.get());
    EXPECT_EQ(log.calls[0].userData, &log);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
}

TEST(OpenOptionsWarningHandler, ReceivesHandleUserDataAndMessage)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(log.calls.empty());

    GlobalDiagnostics diag;
    TIFFWarningExtR(tif.get(), "Module", "value=%d", 7);
    ASSERT_EQ(log.calls.size(), 1u);
    EXPECT_EQ(log.calls[0].tif, tif.get());
    EXPECT_EQ(log.calls[0].userData, &log);
    EXPECT_EQ(log.calls[0].message, "Module: value=7");
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

TEST(OpenOptionsWarningHandler, ReturningZeroAlsoCallsGlobalHandler)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    log.result = 0;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFWarningExtR(tif.get(), "Module", "passed on");
    EXPECT_EQ(log.calls.size(), 1u);
    ASSERT_EQ(GlobalDiagnostics::warnings().size(), 1u);
    EXPECT_EQ(GlobalDiagnostics::warnings()[0], "Module: passed on");
}

TEST(OpenOptionsWarningHandler, IsNotCalledForErrors)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog log;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(opts.get(), recordingHandler, &log);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "Module", "an error");
    EXPECT_TRUE(log.calls.empty());
    ASSERT_EQ(GlobalDiagnostics::errors().size(), 1u);
    EXPECT_EQ(GlobalDiagnostics::errors()[0], "Module: an error");
}

/* Separate error and warning handlers each get their own user data. */
TEST(OpenOptionsWarningHandler, ErrorAndWarningUserDataAreIndependent)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    HandlerLog errors;
    HandlerLog warnings;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), recordingHandler, &errors);
    TIFFOpenOptionsSetWarningHandlerExtR(opts.get(), recordingHandler,
                                         &warnings);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);

    GlobalDiagnostics diag;
    TIFFErrorExtR(tif.get(), "E", "e");
    TIFFWarningExtR(tif.get(), "W", "w");
    ASSERT_EQ(errors.calls.size(), 1u);
    EXPECT_EQ(errors.calls[0].userData, &errors);
    EXPECT_EQ(errors.calls[0].message, "E: e");
    ASSERT_EQ(warnings.calls.size(), 1u);
    EXPECT_EQ(warnings.calls[0].userData, &warnings);
    EXPECT_EQ(warnings.calls[0].message, "W: w");
}

/* ===================================================================
 * TIFFOpenOptionsSetMaxSingleMemAlloc
 * =================================================================== */

/*
 * The limit applies to the allocation of the TIFF structure itself, so a
 * limit smaller than that makes the open fail outright.
 */
TEST(OpenOptionsMaxSingleMemAlloc, TinyLimitFailsOpen)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    EXPECT_EQ(tif, nullptr);
    EXPECT_FALSE(capture.errors().empty());
}

/*
 * A directory entry needing a single allocation above the limit is
 * diagnosed.  Surprisingly the open still succeeds: the over-limit tag is
 * dropped ("tag ignored" warning) rather than failing TIFFReadDirectory.
 * 4 KiB comfortably exceeds the TIFF structure, which must fit (see
 * TinyLimitFailsOpen).
 */
TEST(OpenOptionsMaxSingleMemAlloc, OverLimitTagIsDroppedWithDiagnostic)
{
    MemoryTiff mem;
    const std::string big(16 * 1024, 'd');
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, big));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 4 * 1024);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(capture.errors().empty());
    EXPECT_FALSE(capture.warnings().empty());
    const char *value = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &value), 0);
    /* The image itself is still readable. */
    uint32_t width = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &width), 1);
    EXPECT_EQ(width, kWidth);
}

TEST(OpenOptionsMaxSingleMemAlloc, GenerousLimitOpensCleanly)
{
    MemoryTiff mem;
    const std::string big(16 * 1024, 'd');
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, big));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 1024 * 1024);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(hasString(tif.get(), TIFFTAG_IMAGEDESCRIPTION, big));
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/* Documented: 0 (the default) means no limit; a later set replaces. */
TEST(OpenOptionsMaxSingleMemAlloc, ZeroRemovesLimit)
{
    MemoryTiff mem;
    const std::string big(16 * 1024, 'd');
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, big));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 1);
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 0);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(hasString(tif.get(), TIFFTAG_IMAGEDESCRIPTION, big));
    EXPECT_TRUE(capture.errors().empty());
}

/* ===================================================================
 * TIFFOpenOptionsSetMaxCumulatedMemAlloc
 * =================================================================== */

TEST(OpenOptionsMaxCumulatedMemAlloc, TinyLimitFailsOpen)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    EXPECT_EQ(tif, nullptr);
    EXPECT_FALSE(capture.errors().empty());
}

/*
 * Six 8 KiB strings: each allocation alone is well under 32 KiB, so a
 * 32 KiB *single* limit opens cleanly, but together (with the directory's
 * other allocations) they exceed a 32 KiB *cumulated* limit.  As with the
 * single limit, the open still succeeds and the tags that no longer fit are
 * dropped with a diagnostic.
 */
constexpr tmsize_t kCumulatedLimit = 32 * 1024;
const std::string kEightK(8 * 1024, 'c');

TEST(OpenOptionsMaxCumulatedMemAlloc, SameValueAsSingleLimitOpensCleanly)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, kStringTags, kEightK));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), kCumulatedLimit);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : kStringTags)
        EXPECT_TRUE(hasString(tif.get(), tag, kEightK)) << "tag " << tag;
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

TEST(OpenOptionsMaxCumulatedMemAlloc, LimitCountsAcrossAllocations)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, kStringTags, kEightK));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), kCumulatedLimit);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(capture.errors().empty());
    int present = 0;
    for (uint32_t tag : kStringTags)
        if (hasString(tif.get(), tag, kEightK))
            ++present;
    EXPECT_LT(present, static_cast<int>(kStringTags.size()));
}

TEST(OpenOptionsMaxCumulatedMemAlloc, GenerousLimitOpensCleanly)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, kStringTags, kEightK));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 16 * 1024 * 1024);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : kStringTags)
        EXPECT_TRUE(hasString(tif.get(), tag, kEightK)) << "tag " << tag;
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

TEST(OpenOptionsMaxCumulatedMemAlloc, ZeroRemovesLimit)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, kStringTags, kEightK));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 1);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 0);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : kStringTags)
        EXPECT_TRUE(hasString(tif.get(), tag, kEightK)) << "tag " << tag;
    EXPECT_TRUE(capture.errors().empty());
}

/* ===================================================================
 * TIFFOpenOptionsSetWarnAboutUnknownTags
 * =================================================================== */

/* Documented: the default (since 4.7.1) is not to warn. */
TEST(OpenOptionsWarnAboutUnknownTags, DefaultDoesNotWarn)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithUnknownTag(mem));
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(capture.warnings().empty());
    EXPECT_TRUE(capture.errors().empty());
    /* The patch took effect: the description is no longer known. */
    const char *value = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &value), 0);
}

TEST(OpenOptionsWarnAboutUnknownTags, DisabledDoesNotWarn)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithUnknownTag(mem));
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 0);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(capture.warnings().empty());
    EXPECT_TRUE(capture.errors().empty());
}

TEST(OpenOptionsWarnAboutUnknownTags, EnabledWarnsWhenDirectoryIsRead)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithUnknownTag(mem));
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(anyContains(capture.warnings(), "268"));
    EXPECT_TRUE(capture.errors().empty());
}

/* The file without the patch produces no warning even when enabled. */
TEST(OpenOptionsWarnAboutUnknownTags, EnabledIsSilentForKnownTags)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "known"));
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(capture.warnings().empty());
    EXPECT_TRUE(hasString(tif.get(), TIFFTAG_IMAGEDESCRIPTION, "known"));
}

/* The switch also governs TIFFFieldWithTag()'s lookup-failure warning. */
TEST(OpenOptionsWarnAboutUnknownTags, GovernsFieldWithTagWarning)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeImageWithStrings(mem, {TIFFTAG_IMAGEDESCRIPTION}, "x"));
    {
        ErrorCapture capture;
        TiffPtr tif = adopt(mem.open("r", capture.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFFieldWithTag(tif.get(), 267), nullptr);
        EXPECT_TRUE(capture.warnings().empty());
    }
    {
        ErrorCapture capture;
        TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
        TiffPtr tif = adopt(mem.open("r", capture.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFFieldWithTag(tif.get(), 267), nullptr);
        EXPECT_TRUE(anyContains(capture.warnings(), "0x10b"));
    }
}

} // namespace
