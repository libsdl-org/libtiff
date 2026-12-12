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
#include "tiffiop.h"
#include <cstring>

namespace
{

using tifftest::ErrorCapture;
using tifftest::GlobalDiagnostics;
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
    {
        if (s.find(substr) != std::string::npos)
        {
            return true;
        }
    }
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
    {
        ASSERT_EQ(TIFFSetField(tif.get(), tag, text.c_str()), 1);
    }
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
std::vector<uint32_t> stringTags()
{
    return {TIFFTAG_IMAGEDESCRIPTION, TIFFTAG_MAKE,   TIFFTAG_MODEL,
            TIFFTAG_SOFTWARE,         TIFFTAG_ARTIST, TIFFTAG_COPYRIGHT};
}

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
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, stringTags(), big));

    GlobalDiagnostics diag;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : stringTags())
    {
        EXPECT_TRUE(hasString(tif.get(), tag, big)) << "tag " << tag;
    }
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
std::string eightK() { return std::string(8 * 1024, 'c'); }

TEST(OpenOptionsMaxCumulatedMemAlloc, SameValueAsSingleLimitOpensCleanly)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, stringTags(), eightK()));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), kCumulatedLimit);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : stringTags())
    {
        EXPECT_TRUE(hasString(tif.get(), tag, eightK())) << "tag " << tag;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

TEST(OpenOptionsMaxCumulatedMemAlloc, LimitCountsAcrossAllocations)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, stringTags(), eightK()));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), kCumulatedLimit);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(capture.errors().empty());
    int present = 0;
    for (uint32_t tag : stringTags())
    {
        if (hasString(tif.get(), tag, eightK()))
        {
            ++present;
        }
    }
    EXPECT_LT(present, static_cast<int>(stringTags().size()));
}

TEST(OpenOptionsMaxCumulatedMemAlloc, GenerousLimitOpensCleanly)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, stringTags(), eightK()));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 16 * 1024 * 1024);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : stringTags())
    {
        EXPECT_TRUE(hasString(tif.get(), tag, eightK())) << "tag " << tag;
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

TEST(OpenOptionsMaxCumulatedMemAlloc, ZeroRemovesLimit)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithStrings(mem, stringTags(), eightK()));
    ErrorCapture capture;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 1);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(capture.options(), 0);
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t tag : stringTags())
    {
        EXPECT_TRUE(hasString(tif.get(), tag, eightK())) << "tag " << tag;
    }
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

/* ===================================================================== */
/* ported from test/test_open_options.c                                  */
/*                                                                       */
/* The scenarios the suite did not yet cover: the TIFFLIB_AT_LEAST()     */
/* macro, the write-side MaxSingleMemAlloc and MaxCumulatedMemAlloc      */
/* thresholds (the limits are sizeof(TIFF) + filename-length arithmetic, */
/* so the exact temp filenames are kept and the tests use real files),   */
/* the header byte-order harmonisation incl. TIFFUnlinkDirectory() on a  */
/* swapped BigTIFF, a failed field-table realloc keeping core fields,    */
/* and the memory limits stopping a 4096-IFD traversal without a         */
/* TIFFCleanup leak error.                                               */
/* ===================================================================== */

/* TIFFLIB_AT_LEAST() is a compile-time contract. */
static_assert(TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION, TIFFLIB_MINOR_VERSION,
                               TIFFLIB_MICRO_VERSION),
              "TIFFLIB_AT_LEAST broken");
static_assert(TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION, TIFFLIB_MINOR_VERSION, 0),
              "TIFFLIB_AT_LEAST broken");
static_assert(TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION, 0, 0),
              "TIFFLIB_AT_LEAST broken");
static_assert(TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION - 1, 0, 0),
              "TIFFLIB_AT_LEAST broken");
static_assert(!TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION + 1, 0, 0),
              "TIFFLIB_AT_LEAST broken");
static_assert(!TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION,
                                TIFFLIB_MINOR_VERSION + 1, 0),
              "TIFFLIB_AT_LEAST broken");
static_assert(!TIFFLIB_AT_LEAST(TIFFLIB_MAJOR_VERSION, TIFFLIB_MINOR_VERSION,
                                TIFFLIB_MICRO_VERSION + 1),
              "TIFFLIB_AT_LEAST broken");

namespace
{

/* Write one tiny IFD, as the retired program's write-side fixtures did. */
void ooWriteWideIfd(TIFF *tif)
{
    constexpr uint16_t kSamplesPerPixel = 10000;
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, kSamplesPerPixel);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
}

/* expectWriteDirFail < 0 means the open itself must fail. */
void ooCheckSingleLimit(tmsize_t limit, bool expectOpenFail,
                        bool expectWriteDirFail, bool bigTiff)
{
    GlobalDiagnostics diag;
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetMaxSingleMemAlloc(opts, limit);
    TIFF *tif =
        TIFFOpenExt("test_error_handler.tif", bigTiff ? "w8" : "w", opts);
    TIFFOpenOptionsFree(opts);
    if (expectOpenFail)
    {
        EXPECT_EQ(tif, nullptr)
            << "TIFFOpenExt() should fail due to the memory limitation";
        if (tif)
        {
            TIFFClose(tif);
        }
    }
    else
    {
        ASSERT_NE(tif, nullptr) << "TIFFOpenExt() should succeed";
        ooWriteWideIfd(tif);
        EXPECT_EQ(TIFFWriteDirectory(tif) == 0, expectWriteDirFail)
            << "limit " << limit;
        TIFFClose(tif);
    }
    (void)std::remove("test_error_handler.tif");
}

void ooCheckCumulatedLimit(tmsize_t limit, bool expectOpenFail,
                           bool expectWriteDirFail)
{
    GlobalDiagnostics diag;
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, limit);
    TIFF *tif = TIFFOpenExt("test_error_handler.tif", "w", opts);
    TIFFOpenOptionsFree(opts);
    if (expectOpenFail)
    {
        EXPECT_EQ(tif, nullptr)
            << "TIFFOpenExt() should fail due to the memory limitation";
        if (tif)
        {
            TIFFClose(tif);
        }
    }
    else
    {
        ASSERT_NE(tif, nullptr) << "TIFFOpenExt() should succeed";
        ooWriteWideIfd(tif);
        EXPECT_EQ(TIFFWriteDirectory(tif) == 0, expectWriteDirFail)
            << "limit " << limit;
        TIFFClose(tif);
    }
    (void)std::remove("test_error_handler.tif");
}

} // namespace

TEST(OpenOptionsMemLimits, WriteSideSingleAllocationThresholds)
{
    constexpr size_t kSpp = 10000;
    const tmsize_t handleSize =
        static_cast<tmsize_t>(sizeof(TIFF)) +
        static_cast<tmsize_t>(strlen("test_error_handler.tif")) + 1;
    for (const bool bigTiff : {false, true})
    {
        ASSERT_NO_FATAL_FAILURE(ooCheckSingleLimit(1, true, false, bigTiff))
            << bigTiff;
        /* Enough for the handle, not for the 10000-sample
         * BitsPerSample array the directory write needs. */
        ASSERT_NO_FATAL_FAILURE(
            ooCheckSingleLimit(handleSize, false, true, bigTiff))
            << bigTiff;
        ASSERT_NO_FATAL_FAILURE(ooCheckSingleLimit(
            (tmsize_t)(kSpp * sizeof(short)), false, false, bigTiff))
            << bigTiff;
    }
}

TEST(OpenOptionsMemLimits, WriteSideCumulatedAllocationThresholds)
{
    const tmsize_t handleSize =
        static_cast<tmsize_t>(sizeof(TIFF)) +
        static_cast<tmsize_t>(strlen("test_error_handler.tif")) + 1;
    ASSERT_NO_FATAL_FAILURE(ooCheckCumulatedLimit(1, true, false));
    ASSERT_NO_FATAL_FAILURE(ooCheckCumulatedLimit(handleSize, false, true));
    ASSERT_NO_FATAL_FAILURE(
        ooCheckCumulatedLimit(handleSize + 30000, false, false));
}

/* ===================================================================== */
/* Header byte-order harmonisation (test_TIFFheader_swapping)            */
/* ===================================================================== */

namespace
{

/* The internal tif_header parameters are always in host byte-order,
 * whatever mode the file was opened or created with. */
::testing::AssertionResult ooHeaderInHostOrder(TIFF *tif, const char *mode)
{
    if (tif->tif_header.common.tiff_magic != TIFF_BIGENDIAN &&
        tif->tif_header.common.tiff_magic != TIFF_LITTLEENDIAN)
    {
        return ::testing::AssertionFailure()
               << "bad magic number " << tif->tif_header.common.tiff_magic
               << " for '" << mode << "'";
    }
    if (tif->tif_header.common.tiff_version != TIFF_VERSION_CLASSIC &&
        tif->tif_header.common.tiff_version != TIFF_VERSION_BIG)
    {
        return ::testing::AssertionFailure()
               << "bad version number " << tif->tif_header.common.tiff_version
               << " for '" << mode << "'";
    }
    if (TIFFIsBigTIFF(tif) && tif->tif_header.big.tiff_offsetsize != 8)
    {
        return ::testing::AssertionFailure()
               << "bad BigTIFF offset-size "
               << tif->tif_header.big.tiff_offsetsize << " for '" << mode
               << "'";
    }
    return ::testing::AssertionSuccess();
}

/* Open (and optionally write one IFD to) the file; the header must be in
 * host byte-order before and after the write.  Returns the open handle
 * when close is false. */
void ooOpenAndWrite(const char *filename, const char *mode, bool writeIfd,
                    bool close, TIFF **tifOut)
{
    TIFF *tif = TIFFOpen(filename, mode);
    if (tifOut != nullptr)
    {
        *tifOut = tif;
    }
    ASSERT_NE(tif, nullptr) << mode;
    EXPECT_TRUE(ooHeaderInHostOrder(tif, mode));
    if (writeIfd)
    {
        unsigned char buf[3] = {253, 127, 255};
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFWriteScanline(tif, buf, 0, 0);
        ASSERT_EQ(TIFFWriteDirectory(tif), 1) << mode;
        EXPECT_TRUE(ooHeaderInHostOrder(tif, mode));
    }
    if (close)
    {
        TIFFClose(tif);
        if (tifOut != nullptr)
        {
            *tifOut = nullptr;
        }
    }
}

} // namespace

TEST(OpenOptionsHeader, ByteOrderIsHostOrderForEveryModeAndUnlink)
{
    /* Provoke swapping and non-swapping on any host; till 4.6.0 the
     * header fields were swapped or not depending on the open mode. */
    static const char *const kModes[2][5] = {{"wb", "ab", "w8b", "a8b", "r"},
                                             {"wl", "al", "w8l", "a8l", "r"}};
    const char *filename = "test_TIFFheader_swapping.tif";
    TIFF *tif = nullptr;
    (void)std::remove(filename);

    for (unsigned i = 0; i < 2; i++)
    {
        for (unsigned k = 0; k < 4; k += 2)
        {
            /* Create, reopen in append, reopen read-only. */
            ASSERT_NO_FATAL_FAILURE(
                ooOpenAndWrite(filename, kModes[i][k], false, true, &tif));
            ASSERT_NO_FATAL_FAILURE(
                ooOpenAndWrite(filename, kModes[i][k + 1], true, true, &tif));
            ASSERT_NO_FATAL_FAILURE(
                ooOpenAndWrite(filename, kModes[i][4], false, true, &tif));
            (void)std::remove(filename);
        }

        for (unsigned k = 1; k < 4; k += 2)
        {
            /* Two IFDs written in append mode on a non-existing file,
             * then TIFFUnlinkDirectory(1): before the fix,
             * TIFFSetDirectory() failed on a swapped BigTIFF because
             * TIFFUnlinkDirectory() stored tiff_diroff in the wrong
             * byte-order. */
            ASSERT_NO_FATAL_FAILURE(
                ooOpenAndWrite(filename, kModes[i][k], true, true, &tif));
            ASSERT_NO_FATAL_FAILURE(
                ooOpenAndWrite(filename, kModes[i][k], true, false, &tif));
            ASSERT_NE(tif, nullptr);
            EXPECT_EQ(TIFFUnlinkDirectory(tif, 1), 1) << kModes[i][k];
            EXPECT_TRUE(ooHeaderInHostOrder(tif, kModes[i][k]));
            EXPECT_EQ(TIFFSetDirectory(tif, 0), 1)
                << "TIFFSetDirectory(0) after TIFFUnlinkDirectory(1) in "
                << kModes[i][k];
            TIFFClose(tif);
            (void)std::remove(filename);
        }
    }
    (void)std::remove(filename);
}

/* ===================================================================== */
/* Field-table allocation failure (test_field_table_allocation_failure)  */
/* ===================================================================== */

TEST(OpenOptionsMemLimits, FailedFieldTableReallocKeepsCoreFields)
{
    const char *filename = "test_field_table_allocation_failure.tif";
    unsigned rejected = 0;
    TIFFFieldInfo fields[64];
    static char name[] = "budget field";
    for (unsigned i = 0; i < 64; ++i)
    {
        const TIFFFieldInfo field = {(ttag_t)(65000 + i), 1, 1, TIFF_LONG,
                                     FIELD_CUSTOM,        1, 0, name};
        fields[i] = field;
    }
    GlobalDiagnostics diag;
    for (tmsize_t limit = 1024; limit <= 16384; limit += 32)
    {
        TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
        ASSERT_NE(opts, nullptr);
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, limit);
        TIFF *tif = TIFFOpenExt(filename, "w", opts);
        TIFFOpenOptionsFree(opts);
        if (!tif)
        {
            continue;
        }
        if (TIFFMergeFieldInfo(tif, fields, 64) != 0)
        {
            ++rejected;
            EXPECT_NE(TIFFFieldWithTag(tif, TIFFTAG_IMAGEWIDTH), nullptr)
                << "a failed field-table realloc dropped the core fields "
                   "(limit "
                << limit << ")";
        }
        TIFFSetMode(tif, 0);
        TIFFClose(tif);
    }
    (void)std::remove(filename);
    EXPECT_GT(rejected, 0u)
        << "no limit in the scanned range made TIFFMergeFieldInfo() fail";
}

/* ===================================================================== */
/* Memory limits stop a long directory traversal                         */
/* (test_TIFFOpenOptionsMemoryLimitsDirectoryTraversal)                  */
/* ===================================================================== */

TEST(OpenOptionsMemLimits, LimitsStopDirectoryTraversalWithoutLeaks)
{
    static const char filename[] = "test_open_options_many_directories.tif";
    constexpr uint32_t kDirectoryCount = 4096;
    const tmsize_t limit = static_cast<tmsize_t>(sizeof(TIFF)) +
                           static_cast<tmsize_t>(strlen(filename)) + 1 + 30000;
    {
        TIFF *tif = TIFFOpen(filename, "w");
        ASSERT_NE(tif, nullptr);
        for (uint32_t i = 0; i < kDirectoryCount; ++i)
        {
            uint8_t pixel = (uint8_t)i;
            ASSERT_TRUE(
                TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1) &&
                TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1) &&
                TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) &&
                TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) &&
                TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1) &&
                TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
                TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                             PHOTOMETRIC_MINISBLACK) &&
                TIFFWriteScanline(tif, &pixel, 0, 0) >= 0 &&
                TIFFWriteDirectory(tif))
                << "cannot write directory " << i;
        }
        TIFFClose(tif);
    }

    struct Capture
    {
        static int handler(TIFF *, void *userData, const char *module,
                           const char *, va_list)
        {
            if (module != nullptr && strcmp(module, "TIFFCleanup") == 0)
            {
                *(bool *)userData = true;
            }
            return 1;
        }
    };

    for (const bool singleLimit : {false, true})
    {
        bool cleanupError = false;
        TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
        ASSERT_NE(opts, nullptr);
        if (singleLimit)
        {
            /* TIFFReadDirectory() exceeds the single limit when
             * TIFFHashSetRehash() grows the table.  Accounting stays on
             * so TIFFCleanup can detect leaks; the cumulative limit is
             * far above what this fixture can allocate. The single limit
             * also covers rehashing when the bucket pointers are 32-bit. */
            TIFFOpenOptionsSetMaxSingleMemAlloc(opts, 8192);
            TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, 16 * 1024 * 1024);
        }
        else
        {
            /* TIFFReadDirectory() triggers the cumulated limit when
             * allocating a new directory. */
            TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, limit);
        }
        TIFFOpenOptionsSetErrorHandlerExtR(opts, Capture::handler,
                                           &cleanupError);
        TIFF *tif = TIFFOpenExt(filename, "rm", opts);
        TIFFOpenOptionsFree(opts);
        ASSERT_NE(tif, nullptr) << "single " << singleLimit;
        uint32_t directoriesRead = 1;
        while (TIFFReadDirectory(tif))
        {
            ++directoriesRead;
        }
        EXPECT_LT(directoriesRead, kDirectoryCount)
            << (singleLimit ? "single-allocation" : "cumulative")
            << " memory limit did not stop the directory traversal";
        TIFFClose(tif);
        EXPECT_FALSE(cleanupError)
            << (singleLimit ? "single-allocation" : "cumulative")
            << " traversal leaked tracked memory";
    }
    (void)std::remove(filename);
}
