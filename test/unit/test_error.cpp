/*
 * Black-box tests for the library-wide error and warning machinery
 * (tif_error.c, tif_warning.c): TIFFError, TIFFErrorExt, TIFFErrorExtR,
 * TIFFWarning, TIFFWarningExt, TIFFWarningExtR and the four global handler
 * setters.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * The documented dispatch (doc/functions/TIFFError.rst, TIFFWarning.rst) is
 * not a "first match wins" chain between the two global handlers:
 *
 *   - TIFFError/TIFFWarning and the Ext variants call BOTH global handlers
 *     when set: first the plain handler, then the Ext handler.  The plain
 *     variants pass a 0 file handle to the Ext handler.
 *   - The ExtR variants first call the per-handle handler (installed with
 *     TIFFOpenOptionsSet{Error,Warning}HandlerExtR); if there is none, or
 *     it returns 0, they then call the plain and then the Ext global
 *     handler.  A non-zero return stops dispatch.
 *   - A NULL handler is documented to suppress messages.
 *
 * Every test mutates process-global handler state, so each one runs under
 * a GlobalHandlers guard that saves all four global handlers, installs
 * recording handlers (so nothing reaches stderr) and restores the saved
 * handlers on destruction, even if the test fails.
 *
 * TIFFErrorExtR/TIFFWarningExtR with a NULL TIFF pointer are not tested:
 * the manual pages do not document a NULL handle as valid.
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

/* Which handler saw a message. */
enum class Source
{
    Error,         /* global TIFFErrorHandler */
    ErrorExt,      /* global TIFFErrorHandlerExt */
    Warning,       /* global warning TIFFErrorHandler */
    WarningExt,    /* global warning TIFFErrorHandlerExt */
    PerHandle,     /* per-handle TIFFErrorHandlerExtR */
    AltError,      /* alternative global error handler */
    AltWarning,    /* alternative global warning handler */
    AltErrorExt,   /* alternative global error Ext handler */
    AltWarningExt, /* alternative global warning Ext handler */
};

/* One delivered message. */
struct Event
{
    Source source;
    thandle_t fd;   /* Ext handlers only */
    TIFF *tif;      /* per-handle handler only */
    void *userData; /* per-handle handler only */
    bool hasModule; /* false if module was NULL */
    std::string module;
    std::string message; /* fmt formatted with the arguments */
};

/* All messages delivered to any handler in this file, in order. */
std::vector<Event> &events()
{
    static std::vector<Event> v;
    return v;
}

std::string format(const char *fmt, va_list ap)
{
    char buf[1024];
    int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    return n > 0 ? std::string(buf) : std::string();
}

void record(Source source, thandle_t fd, TIFF *tif, void *userData,
            const char *module, const char *fmt, va_list ap)
{
    events().push_back({source, fd, tif, userData, module != nullptr,
                        module ? module : "", format(fmt, ap)});
}

void onError(const char *module, const char *fmt, va_list ap)
{
    record(Source::Error, nullptr, nullptr, nullptr, module, fmt, ap);
}

void onErrorExt(thandle_t fd, const char *module, const char *fmt, va_list ap)
{
    record(Source::ErrorExt, fd, nullptr, nullptr, module, fmt, ap);
}

void onWarning(const char *module, const char *fmt, va_list ap)
{
    record(Source::Warning, nullptr, nullptr, nullptr, module, fmt, ap);
}

void onWarningExt(thandle_t fd, const char *module, const char *fmt, va_list ap)
{
    record(Source::WarningExt, fd, nullptr, nullptr, module, fmt, ap);
}

void onAltError(const char *module, const char *fmt, va_list ap)
{
    record(Source::AltError, nullptr, nullptr, nullptr, module, fmt, ap);
}

void onAltWarning(const char *module, const char *fmt, va_list ap)
{
    record(Source::AltWarning, nullptr, nullptr, nullptr, module, fmt, ap);
}

void onAltErrorExt(thandle_t fd, const char *module, const char *fmt,
                   va_list ap)
{
    record(Source::AltErrorExt, fd, nullptr, nullptr, module, fmt, ap);
}

void onAltWarningExt(thandle_t fd, const char *module, const char *fmt,
                     va_list ap)
{
    record(Source::AltWarningExt, fd, nullptr, nullptr, module, fmt, ap);
}

/* Per-handle handler; the user data is the int it returns. */
int onPerHandle(TIFF *tif, void *user_data, const char *module, const char *fmt,
                va_list ap)
{
    record(Source::PerHandle, nullptr, tif, user_data, module, fmt, ap);
    return *static_cast<int *>(user_data);
}

/* The sources of the recorded events, in order. */
std::vector<Source> sources()
{
    std::vector<Source> v;
    for (const auto &e : events())
    {
        v.push_back(e.source);
    }
    return v;
}

/*
 * Saves all four global handlers, installs the recording handlers above
 * and clears the event log; restores the saved handlers on destruction.
 * Tests may replace individual global handlers freely while it is alive.
 */
class GlobalHandlers
{
  public:
    GlobalHandlers()
        : error_(TIFFSetErrorHandler(onError)),
          errorExt_(TIFFSetErrorHandlerExt(onErrorExt)),
          warning_(TIFFSetWarningHandler(onWarning)),
          warningExt_(TIFFSetWarningHandlerExt(onWarningExt))
    {
        events().clear();
    }

    ~GlobalHandlers()
    {
        TIFFSetErrorHandler(error_);
        TIFFSetErrorHandlerExt(errorExt_);
        TIFFSetWarningHandler(warning_);
        TIFFSetWarningHandlerExt(warningExt_);
    }

    GlobalHandlers(const GlobalHandlers &) = delete;
    GlobalHandlers &operator=(const GlobalHandlers &) = delete;

    /* The handlers that were installed when the guard was created. */
    TIFFErrorHandler savedError() const { return error_; }
    TIFFErrorHandlerExt savedErrorExt() const { return errorExt_; }
    TIFFErrorHandler savedWarning() const { return warning_; }
    TIFFErrorHandlerExt savedWarningExt() const { return warningExt_; }

  private:
    TIFFErrorHandler error_;
    TIFFErrorHandlerExt errorExt_;
    TIFFErrorHandler warning_;
    TIFFErrorHandlerExt warningExt_;
};

/* An arbitrary, recognisable client data value for the Ext variants. */
int clientToken;
thandle_t const kFd = &clientToken;

constexpr uint32_t kWidth = 4;

/* Write a single-row 8-bit greyscale image into `mem`. */
void writeImage(MemoryTiff &mem)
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
    std::vector<uint8_t> row(kWidth, 0);
    ASSERT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), 1);
}

/*
 * Open `mem` for reading with a per-handle error and warning handler that
 * return *result (or with no per-handle handlers if result is NULL).
 */
TiffPtr openWithHandlers(MemoryTiff &mem, int *result)
{
    OptionsPtr opts = allocOptions();
    if (!opts)
    {
        return adopt(nullptr);
    }
    if (result)
    {
        TIFFOpenOptionsSetErrorHandlerExtR(opts.get(), onPerHandle, result);
        TIFFOpenOptionsSetWarningHandlerExtR(opts.get(), onPerHandle, result);
    }
    return adopt(mem.open("r", opts.get()));
}

/* ===================================================================
 * Default global handlers
 * =================================================================== */

/*
 * The manual pages say TIFFError/TIFFWarning "(normally)" write to stderr,
 * so a default plain handler is installed.  Observed (not documented): no
 * default Ext handler is installed.  Every test restores the handlers, so
 * the defaults are what the guard saved here.
 */
TEST(ErrorDefaults, PlainHandlersInstalledExtHandlersNot)
{
    GlobalHandlers guard;
    EXPECT_NE(guard.savedError(), nullptr);
    EXPECT_NE(guard.savedWarning(), nullptr);
    EXPECT_EQ(guard.savedErrorExt(), nullptr);
    EXPECT_EQ(guard.savedWarningExt(), nullptr);
}

/* ===================================================================
 * TIFFSetErrorHandler / TIFFSetWarningHandler
 * =================================================================== */

TEST(SetErrorHandler, ReturnsPreviousHandler)
{
    GlobalHandlers guard;
    EXPECT_EQ(TIFFSetErrorHandler(onAltError), &onError);
    EXPECT_EQ(TIFFSetErrorHandler(nullptr), &onAltError);
    EXPECT_EQ(TIFFSetErrorHandler(onError), nullptr);
    /* The warning handler is separate state. */
    EXPECT_EQ(TIFFSetWarningHandler(onWarning), &onWarning);
}

TEST(SetErrorHandler, InstalledHandlerReceivesMessages)
{
    GlobalHandlers guard;
    TIFFSetErrorHandler(onAltError);
    TIFFError("Mod", "msg");
    EXPECT_EQ(sources(),
              (std::vector<Source>{Source::AltError, Source::ErrorExt}));
}

TEST(SetErrorHandler, RestoringSavedHandlerReinstatesIt)
{
    GlobalHandlers guard;
    TIFFSetErrorHandlerExt(nullptr);
    TIFFErrorHandler saved = TIFFSetErrorHandler(onAltError);
    TIFFError("Mod", "first");
    EXPECT_EQ(TIFFSetErrorHandler(saved), &onAltError);
    TIFFError("Mod", "second");
    ASSERT_EQ(events().size(), 2u);
    EXPECT_EQ(events()[0].source, Source::AltError);
    EXPECT_EQ(events()[0].message, "first");
    EXPECT_EQ(events()[1].source, Source::Error);
    EXPECT_EQ(events()[1].message, "second");
}

/* Documented: a NULL handler suppresses; the Ext handler still fires. */
TEST(SetErrorHandler, NullSuppressesPlainHandlerOnly)
{
    GlobalHandlers guard;
    TIFFSetErrorHandler(nullptr);
    TIFFError("Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::ErrorExt});
}

TEST(SetWarningHandler, ReturnsPreviousHandler)
{
    GlobalHandlers guard;
    EXPECT_EQ(TIFFSetWarningHandler(onAltWarning), &onWarning);
    EXPECT_EQ(TIFFSetWarningHandler(nullptr), &onAltWarning);
    EXPECT_EQ(TIFFSetWarningHandler(onWarning), nullptr);
    EXPECT_EQ(TIFFSetErrorHandler(onError), &onError);
}

TEST(SetWarningHandler, InstalledHandlerReceivesMessages)
{
    GlobalHandlers guard;
    TIFFSetWarningHandler(onAltWarning);
    TIFFWarning("Mod", "msg");
    EXPECT_EQ(sources(),
              (std::vector<Source>{Source::AltWarning, Source::WarningExt}));
}

TEST(SetWarningHandler, RestoringSavedHandlerReinstatesIt)
{
    GlobalHandlers guard;
    TIFFSetWarningHandlerExt(nullptr);
    TIFFErrorHandler saved = TIFFSetWarningHandler(onAltWarning);
    TIFFWarning("Mod", "first");
    EXPECT_EQ(TIFFSetWarningHandler(saved), &onAltWarning);
    TIFFWarning("Mod", "second");
    ASSERT_EQ(events().size(), 2u);
    EXPECT_EQ(events()[0].source, Source::AltWarning);
    EXPECT_EQ(events()[0].message, "first");
    EXPECT_EQ(events()[1].source, Source::Warning);
    EXPECT_EQ(events()[1].message, "second");
}

TEST(SetWarningHandler, NullSuppressesPlainHandlerOnly)
{
    GlobalHandlers guard;
    TIFFSetWarningHandler(nullptr);
    TIFFWarning("Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::WarningExt});
}

/* ===================================================================
 * TIFFSetErrorHandlerExt / TIFFSetWarningHandlerExt
 * =================================================================== */

TEST(SetErrorHandlerExt, ReturnsPreviousHandler)
{
    GlobalHandlers guard;
    EXPECT_EQ(TIFFSetErrorHandlerExt(onAltErrorExt), &onErrorExt);
    EXPECT_EQ(TIFFSetErrorHandlerExt(nullptr), &onAltErrorExt);
    EXPECT_EQ(TIFFSetErrorHandlerExt(onErrorExt), nullptr);
    EXPECT_EQ(TIFFSetWarningHandlerExt(onWarningExt), &onWarningExt);
}

TEST(SetErrorHandlerExt, RestoringSavedHandlerReinstatesIt)
{
    GlobalHandlers guard;
    TIFFSetErrorHandler(nullptr);
    TIFFErrorHandlerExt saved = TIFFSetErrorHandlerExt(onAltErrorExt);
    TIFFErrorExt(kFd, "Mod", "first");
    EXPECT_EQ(TIFFSetErrorHandlerExt(saved), &onAltErrorExt);
    TIFFErrorExt(kFd, "Mod", "second");
    EXPECT_EQ(sources(),
              (std::vector<Source>{Source::AltErrorExt, Source::ErrorExt}));
}

/* A NULL Ext handler suppresses it; the plain handler still fires. */
TEST(SetErrorHandlerExt, NullSuppressesExtHandlerOnly)
{
    GlobalHandlers guard;
    TIFFSetErrorHandlerExt(nullptr);
    TIFFErrorExt(kFd, "Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::Error});
}

TEST(SetWarningHandlerExt, ReturnsPreviousHandler)
{
    GlobalHandlers guard;
    EXPECT_EQ(TIFFSetWarningHandlerExt(onAltWarningExt), &onWarningExt);
    EXPECT_EQ(TIFFSetWarningHandlerExt(nullptr), &onAltWarningExt);
    EXPECT_EQ(TIFFSetWarningHandlerExt(onWarningExt), nullptr);
    EXPECT_EQ(TIFFSetErrorHandlerExt(onErrorExt), &onErrorExt);
}

TEST(SetWarningHandlerExt, RestoringSavedHandlerReinstatesIt)
{
    GlobalHandlers guard;
    TIFFSetWarningHandler(nullptr);
    TIFFErrorHandlerExt saved = TIFFSetWarningHandlerExt(onAltWarningExt);
    TIFFWarningExt(kFd, "Mod", "first");
    EXPECT_EQ(TIFFSetWarningHandlerExt(saved), &onAltWarningExt);
    TIFFWarningExt(kFd, "Mod", "second");
    EXPECT_EQ(sources(),
              (std::vector<Source>{Source::AltWarningExt, Source::WarningExt}));
}

TEST(SetWarningHandlerExt, NullSuppressesExtHandlerOnly)
{
    GlobalHandlers guard;
    TIFFSetWarningHandlerExt(nullptr);
    TIFFWarningExt(kFd, "Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::Warning});
}

/* ===================================================================
 * TIFFError / TIFFWarning
 * =================================================================== */

TEST(Error, PassesModuleAndFormattedMessage)
{
    GlobalHandlers guard;
    TIFFSetErrorHandlerExt(nullptr);
    TIFFError("MyModule", "int=%d str=%s hex=%#x pct=%%", -7, "abc", 255u);
    ASSERT_EQ(events().size(), 1u);
    EXPECT_EQ(events()[0].source, Source::Error);
    EXPECT_TRUE(events()[0].hasModule);
    EXPECT_EQ(events()[0].module, "MyModule");
    EXPECT_EQ(events()[0].message, "int=-7 str=abc hex=0xff pct=%");
}

/* Documented: the module is printed only "if non-zero", so NULL is valid. */
TEST(Error, NullModuleIsPassedThrough)
{
    GlobalHandlers guard;
    TIFFError(nullptr, "no module %d", 1);
    ASSERT_EQ(events().size(), 2u);
    for (const auto &e : events())
    {
        EXPECT_FALSE(e.hasModule);
        EXPECT_EQ(e.message, "no module 1");
    }
}

/* Documented: plain handler first, then Ext with a 0 file handle. */
TEST(Error, CallsPlainThenExtHandlerWithNullHandle)
{
    GlobalHandlers guard;
    TIFFError("Mod", "v=%d", 3);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Error, Source::ErrorExt}));
    EXPECT_EQ(events()[1].fd, nullptr);
    EXPECT_EQ(events()[1].module, "Mod");
    /* Each handler gets its own fresh va_list. */
    EXPECT_EQ(events()[0].message, "v=3");
    EXPECT_EQ(events()[1].message, "v=3");
}

TEST(Error, DoesNotReachWarningHandlers)
{
    GlobalHandlers guard;
    TIFFError("Mod", "msg");
    for (const auto &e : events())
    {
        EXPECT_TRUE(e.source == Source::Error || e.source == Source::ErrorExt);
    }
}

/* Documented: with NULL handlers the message is silently dropped. */
TEST(Error, NoHandlersIsSilent)
{
    GlobalHandlers guard;
    TIFFSetErrorHandler(nullptr);
    TIFFSetErrorHandlerExt(nullptr);
    TIFFError("Mod", "dropped %d", 1);
    TIFFErrorExt(kFd, "Mod", "dropped %d", 2);
    EXPECT_TRUE(events().empty());
}

TEST(Warning, PassesModuleAndFormattedMessage)
{
    GlobalHandlers guard;
    TIFFSetWarningHandlerExt(nullptr);
    TIFFWarning("MyModule", "int=%d str=%s hex=%#x pct=%%", -7, "abc", 255u);
    ASSERT_EQ(events().size(), 1u);
    EXPECT_EQ(events()[0].source, Source::Warning);
    EXPECT_TRUE(events()[0].hasModule);
    EXPECT_EQ(events()[0].module, "MyModule");
    EXPECT_EQ(events()[0].message, "int=-7 str=abc hex=0xff pct=%");
}

TEST(Warning, NullModuleIsPassedThrough)
{
    GlobalHandlers guard;
    TIFFWarning(nullptr, "no module %d", 1);
    ASSERT_EQ(events().size(), 2u);
    for (const auto &e : events())
    {
        EXPECT_FALSE(e.hasModule);
        EXPECT_EQ(e.message, "no module 1");
    }
}

TEST(Warning, CallsPlainThenExtHandlerWithNullHandle)
{
    GlobalHandlers guard;
    TIFFWarning("Mod", "v=%d", 3);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Warning, Source::WarningExt}));
    EXPECT_EQ(events()[1].fd, nullptr);
    EXPECT_EQ(events()[1].module, "Mod");
    EXPECT_EQ(events()[0].message, "v=3");
    EXPECT_EQ(events()[1].message, "v=3");
}

TEST(Warning, DoesNotReachErrorHandlers)
{
    GlobalHandlers guard;
    TIFFWarning("Mod", "msg");
    for (const auto &e : events())
    {
        EXPECT_TRUE(e.source == Source::Warning ||
                    e.source == Source::WarningExt);
    }
}

TEST(Warning, NoHandlersIsSilent)
{
    GlobalHandlers guard;
    TIFFSetWarningHandler(nullptr);
    TIFFSetWarningHandlerExt(nullptr);
    TIFFWarning("Mod", "dropped %d", 1);
    TIFFWarningExt(kFd, "Mod", "dropped %d", 2);
    EXPECT_TRUE(events().empty());
}

/* ===================================================================
 * TIFFErrorExt / TIFFWarningExt
 * =================================================================== */

TEST(ErrorExt, PassesHandleToExtAndCallsPlainFirst)
{
    GlobalHandlers guard;
    TIFFErrorExt(kFd, "Mod", "a=%s b=%u", "x", 9u);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Error, Source::ErrorExt}));
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "a=x b=9");
    EXPECT_EQ(events()[1].fd, kFd);
    EXPECT_EQ(events()[1].module, "Mod");
    EXPECT_EQ(events()[1].message, "a=x b=9");
}

/* A NULL file handle is passed through to the Ext handler unchanged. */
TEST(ErrorExt, NullHandleIsPassedThrough)
{
    GlobalHandlers guard;
    TIFFErrorExt(nullptr, "Mod", "msg");
    ASSERT_EQ(events().size(), 2u);
    EXPECT_EQ(events()[1].source, Source::ErrorExt);
    EXPECT_EQ(events()[1].fd, nullptr);
}

TEST(WarningExt, PassesHandleToExtAndCallsPlainFirst)
{
    GlobalHandlers guard;
    TIFFWarningExt(kFd, "Mod", "a=%s b=%u", "x", 9u);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Warning, Source::WarningExt}));
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "a=x b=9");
    EXPECT_EQ(events()[1].fd, kFd);
    EXPECT_EQ(events()[1].module, "Mod");
    EXPECT_EQ(events()[1].message, "a=x b=9");
}

TEST(WarningExt, NullHandleIsPassedThrough)
{
    GlobalHandlers guard;
    TIFFWarningExt(nullptr, "Mod", "msg");
    ASSERT_EQ(events().size(), 2u);
    EXPECT_EQ(events()[1].source, Source::WarningExt);
    EXPECT_EQ(events()[1].fd, nullptr);
}

/* ===================================================================
 * TIFFErrorExtR / TIFFWarningExtR
 * =================================================================== */

/*
 * Without a per-handle handler both global handlers are called, plain
 * first; the Ext handler receives the handle's client data (here the
 * MemoryTiff, which MemoryTiff::open passes to TIFFClientOpenExt).
 */
TEST(ErrorExtR, WithoutPerHandleHandlerCallsBothGlobals)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    TiffPtr tif = openWithHandlers(mem, nullptr);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFErrorExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Error, Source::ErrorExt}));
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "n=5");
    EXPECT_EQ(events()[1].fd, TIFFClientdata(tif.get()));
    EXPECT_EQ(events()[1].fd, static_cast<thandle_t>(&mem));
    EXPECT_EQ(events()[1].message, "n=5");
}

TEST(ErrorExtR, PerHandleReturningNonZeroStopsDispatch)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 1;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFErrorExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(), std::vector<Source>{Source::PerHandle});
    EXPECT_EQ(events()[0].tif, tif.get());
    EXPECT_EQ(events()[0].userData, &result);
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "n=5");
}

/* Documented: "non-zero" stops, not just 1. */
TEST(ErrorExtR, PerHandleReturningOtherNonZeroAlsoStops)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = -1;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFErrorExtR(tif.get(), "Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::PerHandle});
}

/* The full chain: per-handle, then plain global, then Ext global. */
TEST(ErrorExtR, PerHandleReturningZeroFallsThroughToBothGlobals)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 0;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFErrorExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(), (std::vector<Source>{Source::PerHandle, Source::Error,
                                              Source::ErrorExt}));
    for (const auto &e : events())
    {
        EXPECT_EQ(e.module, "Mod");
        EXPECT_EQ(e.message, "n=5");
    }
    EXPECT_EQ(events()[2].fd, static_cast<thandle_t>(&mem));
}

/* Falling through with NULL global handlers is silent. */
TEST(ErrorExtR, FallThroughWithNullGlobalsIsSilent)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 0;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    TIFFSetErrorHandler(nullptr);
    TIFFSetErrorHandlerExt(nullptr);
    events().clear();

    TIFFErrorExtR(tif.get(), "Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::PerHandle});
}

/*
 * Errors raised by the library itself go through TIFFErrorExtR: here
 * writing to a read-only handle, with no per-handle handler.
 */
TEST(ErrorExtR, LibraryErrorsReachGlobalsWithClientData)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    TiffPtr tif = openWithHandlers(mem, nullptr);
    ASSERT_NE(tif, nullptr);
    events().clear();

    std::vector<uint8_t> row(kWidth, 0);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), row.data(), 0, 0), -1);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Error, Source::ErrorExt}));
    EXPECT_EQ(events()[1].fd, static_cast<thandle_t>(&mem));
    EXPECT_EQ(events()[0].message, events()[1].message);
    EXPECT_FALSE(events()[0].message.empty());
}

/*
 * An open that fails before the handle exists still reports through the
 * global handlers, with the client data passed to TIFFClientOpenExt.
 */
TEST(ErrorExtR, EarlyOpenFailureReachesGlobalsWithClientData)
{
    MemoryTiff mem;
    GlobalHandlers guard;
    TiffPtr tif = adopt(mem.open("q")); /* bad mode */
    EXPECT_EQ(tif, nullptr);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Error, Source::ErrorExt}));
    EXPECT_EQ(events()[1].fd, static_cast<thandle_t>(&mem));
}

/* Per-handle handlers are per handle: another handle uses the globals. */
TEST(ErrorExtR, PerHandleHandlerDoesNotAffectOtherHandles)
{
    MemoryTiff memA;
    MemoryTiff memB;
    ASSERT_NO_FATAL_FAILURE(writeImage(memA));
    ASSERT_NO_FATAL_FAILURE(writeImage(memB));
    GlobalHandlers guard;
    int result = 1;
    TiffPtr a = openWithHandlers(memA, &result);
    TiffPtr b = openWithHandlers(memB, nullptr);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    events().clear();

    TIFFErrorExtR(a.get(), "A", "a");
    TIFFErrorExtR(b.get(), "B", "b");
    ASSERT_EQ(sources(), (std::vector<Source>{Source::PerHandle, Source::Error,
                                              Source::ErrorExt}));
    EXPECT_EQ(events()[0].module, "A");
    EXPECT_EQ(events()[1].module, "B");
    EXPECT_EQ(events()[2].fd, static_cast<thandle_t>(&memB));
}

TEST(WarningExtR, WithoutPerHandleHandlerCallsBothGlobals)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    TiffPtr tif = openWithHandlers(mem, nullptr);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFWarningExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Warning, Source::WarningExt}));
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "n=5");
    EXPECT_EQ(events()[1].fd, TIFFClientdata(tif.get()));
    EXPECT_EQ(events()[1].fd, static_cast<thandle_t>(&mem));
    EXPECT_EQ(events()[1].message, "n=5");
}

TEST(WarningExtR, PerHandleReturningNonZeroStopsDispatch)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 1;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFWarningExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(), std::vector<Source>{Source::PerHandle});
    EXPECT_EQ(events()[0].tif, tif.get());
    EXPECT_EQ(events()[0].userData, &result);
    EXPECT_EQ(events()[0].module, "Mod");
    EXPECT_EQ(events()[0].message, "n=5");
}

TEST(WarningExtR, PerHandleReturningZeroFallsThroughToBothGlobals)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 0;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    events().clear();

    TIFFWarningExtR(tif.get(), "Mod", "n=%d", 5);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::PerHandle, Source::Warning,
                                   Source::WarningExt}));
    for (const auto &e : events())
    {
        EXPECT_EQ(e.module, "Mod");
        EXPECT_EQ(e.message, "n=5");
    }
    EXPECT_EQ(events()[2].fd, static_cast<thandle_t>(&mem));
}

TEST(WarningExtR, FallThroughWithNullGlobalsIsSilent)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    int result = 0;
    TiffPtr tif = openWithHandlers(mem, &result);
    ASSERT_NE(tif, nullptr);
    TIFFSetWarningHandler(nullptr);
    TIFFSetWarningHandlerExt(nullptr);
    events().clear();

    TIFFWarningExtR(tif.get(), "Mod", "msg");
    EXPECT_EQ(sources(), std::vector<Source>{Source::PerHandle});
}

/*
 * Warnings raised by the library itself go through TIFFWarningExtR: here
 * the unknown-tag lookup warning of TIFFFieldWithTag(), enabled through the
 * open options but with no per-handle handler.
 */
TEST(WarningExtR, LibraryWarningsReachGlobalsWithClientData)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    GlobalHandlers guard;
    OptionsPtr opts = allocOptions();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetWarnAboutUnknownTags(opts.get(), 1);
    TiffPtr tif = adopt(mem.open("r", opts.get()));
    ASSERT_NE(tif, nullptr);
    events().clear();

    EXPECT_EQ(TIFFFieldWithTag(tif.get(), 267), nullptr);
    ASSERT_EQ(sources(),
              (std::vector<Source>{Source::Warning, Source::WarningExt}));
    EXPECT_EQ(events()[1].fd, static_cast<thandle_t>(&mem));
    EXPECT_NE(events()[0].message.find("0x10b"), std::string::npos);
}

} // namespace
