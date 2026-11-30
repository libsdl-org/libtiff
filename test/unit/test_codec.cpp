/*
 * Black-box tests for the codec registry (tif_compress.c, tif_codec.c):
 * TIFFFindCODEC, TIFFRegisterCODEC, TIFFUnRegisterCODEC,
 * TIFFIsCODECConfigured, TIFFGetConfiguredCODECs and
 * TIFFGetMaxCompressionRatio.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.  The
 * registry functions themselves have no handle and report through the
 * global handlers (TIFFErrorExt with a null client handle), so tests that
 * might provoke such a diagnostic install a GlobalErrorCapture.
 *
 * The codec registry is process-global, and every test in this executable
 * runs in one process: a codec left registered would be seen by every later
 * test.  Codecs are therefore only ever registered through
 * CodecRegistration, which unregisters on destruction even when an
 * assertion fails, and the guard is always constructed before any handle
 * that uses the codec (so that the handle is closed first).
 *
 * A registered codec here has a trivial TIFFInitMethod.  A real codec's init
 * installs encode and decode methods in the TIFF structure, which is
 * internal (tiffiop.h) and outside the scope of black-box tests; so the
 * registered codecs are exercised only as far as TIFFSetField(COMPRESSION)
 * invoking their init.
 *
 * Not tested, because neither tiffio.h nor the manual pages document the
 * behaviour: a NULL name or init passed to TIFFRegisterCODEC(), and
 * unregistering the same codec twice (the first call frees the entry).
 */

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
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

/*
 * Compression scheme ids that libtiff has no builtin codec for.  Neither is
 * an assigned TIFF compression value; UnusedSchemesAreUnknown asserts that
 * the registry does not know them.
 */
constexpr uint16_t kCustomScheme = 65000;
constexpr uint16_t kUnknownScheme = 60000;

/* Every builtin scheme id listed in tiff.h that has a builtin codec. */
const uint16_t kBuiltinSchemes[] = {
    COMPRESSION_NONE,        COMPRESSION_LZW,           COMPRESSION_PACKBITS,
    COMPRESSION_THUNDERSCAN, COMPRESSION_NEXT,          COMPRESSION_JPEG,
    COMPRESSION_OJPEG,       COMPRESSION_CCITTRLE,      COMPRESSION_CCITTRLEW,
    COMPRESSION_CCITTFAX3,   COMPRESSION_CCITTFAX4,     COMPRESSION_JBIG,
    COMPRESSION_DEFLATE,     COMPRESSION_ADOBE_DEFLATE, COMPRESSION_PIXARLOG,
    COMPRESSION_SGILOG,      COMPRESSION_SGILOG24,      COMPRESSION_LZMA,
    COMPRESSION_ZSTD,        COMPRESSION_WEBP,          COMPRESSION_LERC,
};

/*
 * Init methods.  They are plain functions, so their state is file-scope and
 * is reset by the CodecTest fixture.
 */
int g_initCalls = 0;
int g_initScheme = -1;
TIFF *g_initHandle = nullptr;

int countingInit(TIFF *tif, int scheme)
{
    ++g_initCalls;
    g_initScheme = scheme;
    g_initHandle = tif;
    return 1;
}

int g_otherInitCalls = 0;

int otherInit(TIFF *, int)
{
    ++g_otherInitCalls;
    return 1;
}

int g_failingInitCalls = 0;

int failingInit(TIFF *, int)
{
    ++g_failingInitCalls;
    return 0;
}

/* Registers a codec for its lifetime and unregisters it on destruction. */
class CodecRegistration
{
  public:
    CodecRegistration(uint16_t scheme, const char *name, TIFFInitMethod init)
        : codec_(TIFFRegisterCODEC(scheme, name, init))
    {
    }

    ~CodecRegistration() { reset(); }

    CodecRegistration(const CodecRegistration &) = delete;
    CodecRegistration &operator=(const CodecRegistration &) = delete;

    TIFFCodec *get() const { return codec_; }

    /* Unregister now (idempotent: the guard then does nothing). */
    void reset()
    {
        if (codec_)
            TIFFUnRegisterCODEC(codec_);
        codec_ = nullptr;
    }

  private:
    TIFFCodec *codec_;
};

/*
 * Captures messages sent to the global error and warning handlers, which
 * the registry functions use, and restores the previous handlers on
 * destruction.  The Ext handlers are cleared so that each message is
 * recorded once and nothing reaches stderr.
 */
class GlobalErrorCapture
{
  public:
    GlobalErrorCapture()
        : error_(TIFFSetErrorHandler(onMessage)),
          errorExt_(TIFFSetErrorHandlerExt(nullptr)),
          warning_(TIFFSetWarningHandler(onMessage)),
          warningExt_(TIFFSetWarningHandlerExt(nullptr))
    {
        messages().clear();
    }

    ~GlobalErrorCapture()
    {
        TIFFSetErrorHandler(error_);
        TIFFSetErrorHandlerExt(errorExt_);
        TIFFSetWarningHandler(warning_);
        TIFFSetWarningHandlerExt(warningExt_);
        messages().clear();
    }

    GlobalErrorCapture(const GlobalErrorCapture &) = delete;
    GlobalErrorCapture &operator=(const GlobalErrorCapture &) = delete;

    /* Each message as "module: text". */
    static std::vector<std::string> &messages()
    {
        static std::vector<std::string> m;
        return m;
    }

  private:
    static void onMessage(const char *module, const char *fmt, va_list ap)
    {
        char buf[512];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        messages().push_back(std::string(module ? module : "") + ": " + buf);
    }

    TIFFErrorHandler error_;
    TIFFErrorHandlerExt errorExt_;
    TIFFErrorHandler warning_;
    TIFFErrorHandlerExt warningExt_;
};

/* Set the tags for a 16x16 8-bit greyscale image in one strip. */
void setImage(TIFF *tif)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t{16}), 1);
}

/* The compression currently set on a handle. */
uint16_t compressionOf(TIFF *tif)
{
    uint16_t v = 0xffff;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &v), 1);
    return v;
}

/* Count the entries of a TIFFGetConfiguredCODECs() array before the
 * terminator, which is recognised by its NULL name. */
size_t countCodecs(const TIFFCodec *codecs)
{
    size_t n = 0;
    while (codecs[n].name != nullptr)
        ++n;
    return n;
}

/*
 * Whether `msg` is a diagnostic reported by `module` that contains each of
 * `phrases`.  Only the reporting module and discriminating phrases are
 * checked: the full wording of a diagnostic is not part of the API.
 */
::testing::AssertionResult isDiag(const std::string &msg,
                                  const std::string &module,
                                  std::initializer_list<std::string> phrases)
{
    if (msg.compare(0, module.size() + 2, module + ": ") != 0)
        return ::testing::AssertionFailure()
               << "\"" << msg << "\" is not reported by " << module;
    for (const auto &p : phrases)
        if (msg.find(p) == std::string::npos)
            return ::testing::AssertionFailure()
                   << "\"" << msg << "\" does not contain \"" << p << "\"";
    return ::testing::AssertionSuccess();
}

/* Owns a TIFFGetConfiguredCODECs() array, which is freed with _TIFFfree. */
using CodecList = std::unique_ptr<TIFFCodec, decltype(&_TIFFfree)>;

CodecList configuredCodecs()
{
    return CodecList(TIFFGetConfiguredCODECs(), &_TIFFfree);
}

/* Resets the init method counters before each test. */
class CodecTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        g_initCalls = 0;
        g_initScheme = -1;
        g_initHandle = nullptr;
        g_otherInitCalls = 0;
        g_failingInitCalls = 0;
    }
};

/* ------------------------------------------------------------------ */
/* TIFFFindCODEC                                                       */
/* ------------------------------------------------------------------ */

TEST_F(CodecTest, FindNoneIsBuiltin)
{
    const TIFFCodec *c = TIFFFindCODEC(COMPRESSION_NONE);
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->scheme, COMPRESSION_NONE);
    EXPECT_STREQ(c->name, "None");
    EXPECT_NE(c->init, nullptr);

    /* Repeated lookups return the same (static) entry. */
    EXPECT_EQ(TIFFFindCODEC(COMPRESSION_NONE), c);
}

TEST_F(CodecTest, FindReturnsEntryForEveryBuiltinScheme)
{
    /*
     * Builtin codecs are findable whether or not support for them was
     * configured: an unconfigured codec has an entry whose init reports
     * the missing support.  Configuration is reported by
     * TIFFIsCODECConfigured() instead.
     */
    for (uint16_t scheme : kBuiltinSchemes)
    {
        SCOPED_TRACE(scheme);
        const TIFFCodec *c = TIFFFindCODEC(scheme);
        ASSERT_NE(c, nullptr);
        EXPECT_EQ(c->scheme, scheme);
        ASSERT_NE(c->name, nullptr);
        EXPECT_NE(c->name[0], '\0');
        EXPECT_NE(c->init, nullptr);
    }
}

TEST_F(CodecTest, FindBuiltinNames)
{
    /* Current names in the builtin table. */
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_LZW)->name, "LZW");
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_PACKBITS)->name, "PackBits");
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_DEFLATE)->name, "Deflate");
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_ADOBE_DEFLATE)->name,
                 "AdobeDeflate");
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_JPEG)->name, "JPEG");
}

TEST_F(CodecTest, UnusedSchemesAreUnknown)
{
    /* A lookup failure is silent: NULL, with no diagnostic. */
    GlobalErrorCapture global;
    EXPECT_EQ(TIFFFindCODEC(kUnknownScheme), nullptr);
    EXPECT_EQ(TIFFFindCODEC(kCustomScheme), nullptr);
    EXPECT_TRUE(GlobalErrorCapture::messages().empty());
}

/* ------------------------------------------------------------------ */
/* TIFFIsCODECConfigured                                               */
/* ------------------------------------------------------------------ */

TEST_F(CodecTest, NoneIsConfigured)
{
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_NONE), 1);
}

TEST_F(CodecTest, UnknownSchemeIsNotConfigured)
{
    GlobalErrorCapture global;
    EXPECT_EQ(TIFFIsCODECConfigured(kUnknownScheme), 0);
    EXPECT_TRUE(GlobalErrorCapture::messages().empty());
}

TEST_F(CodecTest, ConfiguredMatchesBuildMacros)
{
    /* The *_SUPPORT macros come from the public tiffconf.h. */
#ifdef ZIP_SUPPORT
    const int zip = 1;
#else
    const int zip = 0;
#endif
#ifdef JPEG_SUPPORT
    const int jpeg = 1;
#else
    const int jpeg = 0;
#endif
#ifdef LZW_SUPPORT
    const int lzw = 1;
#else
    const int lzw = 0;
#endif
#ifdef PACKBITS_SUPPORT
    const int packbits = 1;
#else
    const int packbits = 0;
#endif
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_DEFLATE), zip);
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE), zip);
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_JPEG), jpeg);
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_LZW), lzw);
    EXPECT_EQ(TIFFIsCODECConfigured(COMPRESSION_PACKBITS), packbits);
}

/*
 * Write one 16x16 strip with the given compression, returning whether
 * TIFFWriteEncodedStrip() succeeded.  Diagnostics are left in cap.
 */
void writeWith(uint16_t scheme, ErrorCapture &cap, bool &written)
{
    MemoryTiff mem;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
    /*
     * Setting the tag succeeds even for an unconfigured codec: its init
     * succeeds and defers the error until the codec is used.
     */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, scheme), 1);
    std::vector<uint8_t> buf(16 * 16, 0);
    written = TIFFWriteEncodedStrip(tif.get(), 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())) ==
              static_cast<tmsize_t>(buf.size());
}

TEST_F(CodecTest, ConfiguredAgreesWithEncoding)
{
    for (uint16_t scheme :
         {uint16_t{COMPRESSION_ADOBE_DEFLATE}, uint16_t{COMPRESSION_JPEG}})
    {
        SCOPED_TRACE(scheme);
        ErrorCapture cap;
        bool written = false;
        ASSERT_NO_FATAL_FAILURE(writeWith(scheme, cap, written));
        if (TIFFIsCODECConfigured(scheme))
        {
            EXPECT_TRUE(written);
            EXPECT_TRUE(cap.errors().empty());
        }
        else
        {
            EXPECT_FALSE(written);
            EXPECT_TRUE(cap.errorsContain("support is not configured"));
        }
        EXPECT_TRUE(cap.warnings().empty());
    }
}

/* ------------------------------------------------------------------ */
/* TIFFGetConfiguredCODECs                                             */
/* ------------------------------------------------------------------ */

TEST_F(CodecTest, ConfiguredListIsTerminatedByZeroEntry)
{
    CodecList list = configuredCodecs();
    ASSERT_NE(list, nullptr);
    const size_t n = countCodecs(list.get());
    ASSERT_GT(n, 0u);
    /* The terminator is zero-filled, not just a NULL name. */
    EXPECT_EQ(list.get()[n].name, nullptr);
    EXPECT_EQ(list.get()[n].scheme, 0);
    EXPECT_EQ(list.get()[n].init, nullptr);
}

TEST_F(CodecTest, ConfiguredListContainsExactlyTheConfiguredBuiltins)
{
    CodecList list = configuredCodecs();
    ASSERT_NE(list, nullptr);
    const size_t n = countCodecs(list.get());

    bool sawNone = false;
    for (size_t i = 0; i < n; ++i)
    {
        const TIFFCodec &c = list.get()[i];
        SCOPED_TRACE(c.name);
        EXPECT_EQ(TIFFIsCODECConfigured(c.scheme), 1);
        /* The entries are copies of the registry's entries. */
        const TIFFCodec *found = TIFFFindCODEC(c.scheme);
        ASSERT_NE(found, nullptr);
        EXPECT_STREQ(c.name, found->name);
        EXPECT_EQ(c.init, found->init);
        if (c.scheme == COMPRESSION_NONE)
            sawNone = true;
    }
    EXPECT_TRUE(sawNone);

    /* Conversely, every configured builtin is listed. */
    for (uint16_t scheme : kBuiltinSchemes)
    {
        if (!TIFFIsCODECConfigured(scheme))
            continue;
        SCOPED_TRACE(scheme);
        size_t matches = 0;
        for (size_t i = 0; i < n; ++i)
            if (list.get()[i].scheme == scheme)
                ++matches;
        EXPECT_EQ(matches, 1u);
    }
}

TEST_F(CodecTest, ConfiguredListReturnsFreshArray)
{
    CodecList a = configuredCodecs();
    CodecList b = configuredCodecs();
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_NE(a.get(), b.get());
    EXPECT_EQ(countCodecs(a.get()), countCodecs(b.get()));
}

TEST_F(CodecTest, ConfiguredListIncludesRegisteredCodecFirst)
{
    size_t before = 0;
    {
        CodecList list = configuredCodecs();
        ASSERT_NE(list, nullptr);
        before = countCodecs(list.get());
    }
    {
        CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
        ASSERT_NE(reg.get(), nullptr);
        CodecList list = configuredCodecs();
        ASSERT_NE(list, nullptr);
        ASSERT_EQ(countCodecs(list.get()), before + 1);
        /* Registered codecs precede the builtins. */
        EXPECT_EQ(list.get()[0].scheme, kCustomScheme);
        EXPECT_STREQ(list.get()[0].name, "UnitTestCodec");
        EXPECT_EQ(list.get()[0].init, &countingInit);
    }
    CodecList list = configuredCodecs();
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(countCodecs(list.get()), before);
    for (size_t i = 0; i < before; ++i)
        EXPECT_NE(list.get()[i].scheme, kCustomScheme);
}

TEST_F(CodecTest, ConfiguredListShowsOverriddenBuiltinTwice)
{
    /*
     * Surprising: with COMPRESSION_NONE overridden, the list holds both
     * the registered override and the builtin entry it shadows, although
     * TIFFFindCODEC() can only return the override.
     */
    CodecRegistration reg(COMPRESSION_NONE, "UnitTestNone", countingInit);
    ASSERT_NE(reg.get(), nullptr);
    CodecList list = configuredCodecs();
    ASSERT_NE(list, nullptr);
    const size_t n = countCodecs(list.get());
    std::vector<std::string> names;
    for (size_t i = 0; i < n; ++i)
        if (list.get()[i].scheme == COMPRESSION_NONE)
            names.push_back(list.get()[i].name);
    ASSERT_EQ(names.size(), 2u);
    EXPECT_EQ(names[0], "UnitTestNone");
    EXPECT_EQ(names[1], "None");
}

/* ------------------------------------------------------------------ */
/* TIFFRegisterCODEC / TIFFUnRegisterCODEC                             */
/* ------------------------------------------------------------------ */

TEST_F(CodecTest, RegisterMakesSchemeFindable)
{
    GlobalErrorCapture global;
    {
        CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
        TIFFCodec *c = reg.get();
        ASSERT_NE(c, nullptr);
        EXPECT_EQ(c->scheme, kCustomScheme);
        EXPECT_STREQ(c->name, "UnitTestCodec");
        EXPECT_EQ(c->init, &countingInit);

        /* The lookup returns the very entry that registration returned. */
        EXPECT_EQ(TIFFFindCODEC(kCustomScheme), c);
        /* Any registered codec with an init method counts as configured. */
        EXPECT_EQ(TIFFIsCODECConfigured(kCustomScheme), 1);
        /* Registration does not call the init method. */
        EXPECT_EQ(g_initCalls, 0);
    }
    EXPECT_TRUE(GlobalErrorCapture::messages().empty());
}

TEST_F(CodecTest, RegisterCopiesName)
{
    std::string name = "UnitTestCodec";
    CodecRegistration reg(kCustomScheme, name.c_str(), countingInit);
    ASSERT_NE(reg.get(), nullptr);
    EXPECT_NE(reg.get()->name, name.c_str());
    name.assign("Overwritten!!");
    EXPECT_STREQ(TIFFFindCODEC(kCustomScheme)->name, "UnitTestCodec");
}

TEST_F(CodecTest, UnRegisterRemovesScheme)
{
    GlobalErrorCapture global;
    {
        CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
        ASSERT_NE(reg.get(), nullptr);
        ASSERT_NE(TIFFFindCODEC(kCustomScheme), nullptr);
        reg.reset();
        EXPECT_EQ(TIFFFindCODEC(kCustomScheme), nullptr);
        EXPECT_EQ(TIFFIsCODECConfigured(kCustomScheme), 0);
    }
    EXPECT_TRUE(GlobalErrorCapture::messages().empty());
}

TEST_F(CodecTest, UnRegisterUnknownCodecReportsError)
{
    /* Documented diagnostic, sent to the global error handler. */
    GlobalErrorCapture global;
    TIFFCodec notRegistered = {"UnitTestStray", kCustomScheme, countingInit};
    TIFFUnRegisterCODEC(&notRegistered);
    const std::vector<std::string> &msgs = GlobalErrorCapture::messages();
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_TRUE(isDiag(msgs[0], "TIFFUnRegisterCODEC",
                       {"UnitTestStray", "not registered"}));

    /* A builtin entry is not "registered" either. */
    GlobalErrorCapture::messages().clear();
    TIFFUnRegisterCODEC(
        const_cast<TIFFCodec *>(TIFFFindCODEC(COMPRESSION_NONE)));
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_TRUE(
        isDiag(msgs[0], "TIFFUnRegisterCODEC", {"None", "not registered"}));
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_NONE)->name, "None");
}

TEST_F(CodecTest, LatestRegistrationOfSchemeWins)
{
    CodecRegistration first(kCustomScheme, "UnitTestFirst", countingInit);
    ASSERT_NE(first.get(), nullptr);
    {
        CodecRegistration second(kCustomScheme, "UnitTestSecond", otherInit);
        ASSERT_NE(second.get(), nullptr);
        EXPECT_EQ(TIFFFindCODEC(kCustomScheme), second.get());
    }
    /* Unregistering the newer entry uncovers the older one. */
    EXPECT_EQ(TIFFFindCODEC(kCustomScheme), first.get());
}

TEST_F(CodecTest, UnRegisterOlderShadowedEntryKeepsNewer)
{
    CodecRegistration first(kCustomScheme, "UnitTestFirst", countingInit);
    CodecRegistration second(kCustomScheme, "UnitTestSecond", otherInit);
    ASSERT_NE(first.get(), nullptr);
    ASSERT_NE(second.get(), nullptr);
    first.reset();
    EXPECT_EQ(TIFFFindCODEC(kCustomScheme), second.get());
    second.reset();
    EXPECT_EQ(TIFFFindCODEC(kCustomScheme), nullptr);
}

TEST_F(CodecTest, SetFieldCompressionInvokesRegisteredInit)
{
    CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
    ASSERT_NE(reg.get(), nullptr);
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(g_initCalls, 0);

        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, kCustomScheme),
                  1);
        EXPECT_EQ(g_initCalls, 1);
        EXPECT_EQ(g_initScheme, kCustomScheme);
        EXPECT_EQ(g_initHandle, tif.get());
        EXPECT_EQ(compressionOf(tif.get()), kCustomScheme);

        /* Setting the scheme already in effect does not re-run init. */
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, kCustomScheme),
                  1);
        EXPECT_EQ(g_initCalls, 1);

        /* Switching away from it does not call it either. */
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_NONE)),
                  1);
        EXPECT_EQ(g_initCalls, 1);
        EXPECT_EQ(compressionOf(tif.get()), COMPRESSION_NONE);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST_F(CodecTest, SetFieldCompressionFailsWhenInitFails)
{
    CodecRegistration reg(kCustomScheme, "UnitTestFailing", failingInit);
    ASSERT_NE(reg.get(), nullptr);
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, kCustomScheme),
                  0);
        EXPECT_EQ(g_failingInitCalls, 1);
        /* The previous compression value is kept. */
        EXPECT_EQ(compressionOf(tif.get()), COMPRESSION_NONE);
    }
    /* The library itself adds no diagnostic for the failed init. */
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST_F(CodecTest, OverrideShadowsBuiltinAndUnRegisterRestoresIt)
{
    const TIFFCodec *builtin = TIFFFindCODEC(COMPRESSION_NONE);
    ASSERT_NE(builtin, nullptr);
    {
        CodecRegistration reg(COMPRESSION_NONE, "UnitTestNone", countingInit);
        ASSERT_NE(reg.get(), nullptr);
        EXPECT_EQ(TIFFFindCODEC(COMPRESSION_NONE), reg.get());
        EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_NONE)->name, "UnitTestNone");

        MemoryTiff mem;
        ErrorCapture cap;
        {
            /*
             * Opening for write sets the default compression, NONE, which
             * now goes through the override's init.
             */
            TiffPtr tif = adopt(mem.open("w", cap.options()));
            ASSERT_NE(tif, nullptr);
            EXPECT_EQ(g_initCalls, 1);
            EXPECT_EQ(g_initScheme, COMPRESSION_NONE);
            EXPECT_EQ(compressionOf(tif.get()), COMPRESSION_NONE);
            /*
             * The ratio for NONE is set before the init is called, and
             * this init does not change it.
             */
            EXPECT_EQ(TIFFGetMaxCompressionRatio(tif.get()), 1u);
        }
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    /* The builtin entry is visible again. */
    EXPECT_EQ(TIFFFindCODEC(COMPRESSION_NONE), builtin);
    EXPECT_STREQ(TIFFFindCODEC(COMPRESSION_NONE)->name, "None");

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
    }
    EXPECT_EQ(g_initCalls, 1);
    EXPECT_TRUE(cap.errors().empty());
}

/* ------------------------------------------------------------------ */
/* TIFFGetMaxCompressionRatio                                          */
/* ------------------------------------------------------------------ */

/*
 * The ratio after setting the given compression on a fresh write handle.
 * The handle is closed (writing its directory) without diagnostics, apart
 * from one warning containing expectedWarning, if given.
 */
void ratioFor(uint16_t scheme, uint64_t &ratio,
              const char *expectedWarning = nullptr)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, scheme), 1);
        ratio = TIFFGetMaxCompressionRatio(tif.get());
    }
    EXPECT_TRUE(cap.errors().empty());
    if (expectedWarning)
    {
        ASSERT_EQ(cap.warnings().size(), 1u);
        EXPECT_NE(cap.warnings()[0].find(expectedWarning), std::string::npos)
            << cap.warnings()[0];
    }
    else
    {
        EXPECT_TRUE(cap.warnings().empty());
    }
}

TEST_F(CodecTest, MaxCompressionRatioForNoneIsOne)
{
    /* As documented: 1 when there is no compression. */
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        /* The default compression of a new file is NONE. */
        EXPECT_EQ(TIFFGetMaxCompressionRatio(tif.get()), 1u);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    uint64_t ratio = 0;
    ASSERT_NO_FATAL_FAILURE(ratioFor(COMPRESSION_NONE, ratio));
    EXPECT_EQ(ratio, 1u);
}

TEST_F(CodecTest, MaxCompressionRatioForDeflate)
{
    for (uint16_t scheme :
         {uint16_t{COMPRESSION_ADOBE_DEFLATE}, uint16_t{COMPRESSION_DEFLATE}})
    {
        SCOPED_TRACE(scheme);
        uint64_t ratio = 99;
        /*
         * Writing a directory with the legacy Deflate id draws a warning
         * recommending COMPRESSION_ADOBE_DEFLATE.
         */
        ASSERT_NO_FATAL_FAILURE(ratioFor(scheme, ratio,
                                         scheme == COMPRESSION_DEFLATE
                                             ? "legacy Deflate codec identifier"
                                             : nullptr));
        if (TIFFIsCODECConfigured(scheme))
            /* Current implementation value (zlib's worst-case bound). */
            EXPECT_EQ(ratio, 1032u);
        else
            /* An unconfigured codec leaves the ratio unknown. */
            EXPECT_EQ(ratio, 0u);
    }
}

TEST_F(CodecTest, MaxCompressionRatioForLZWAndPackBits)
{
    if (TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        uint64_t ratio = 99;
        ASSERT_NO_FATAL_FAILURE(ratioFor(COMPRESSION_LZW, ratio));
        /* Current implementation value (an empirical bound). */
        EXPECT_EQ(ratio, 1400u);
    }
    if (TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        uint64_t ratio = 99;
        ASSERT_NO_FATAL_FAILURE(ratioFor(COMPRESSION_PACKBITS, ratio));
        /* Current implementation value. */
        EXPECT_EQ(ratio, 64u);
    }
}

TEST_F(CodecTest, MaxCompressionRatioForRegisteredCodecIsUnknown)
{
    /* A codec whose init sets no ratio method reports 0 (unknown). */
    CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
    ASSERT_NE(reg.get(), nullptr);
    uint64_t ratio = 99;
    ASSERT_NO_FATAL_FAILURE(ratioFor(kCustomScheme, ratio));
    EXPECT_EQ(ratio, 0u);
    EXPECT_EQ(g_initCalls, 1);
}

} // namespace
