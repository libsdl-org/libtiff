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
 * might provoke such a diagnostic install a tifftest::GlobalDiagnostics.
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

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::GlobalDiagnostics;
using tifftest::isDiag;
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

int otherInit(TIFF *, int) { return 1; }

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
        {
            TIFFUnRegisterCODEC(codec_);
        }
        codec_ = nullptr;
    }

  private:
    TIFFCodec *codec_;
};

/* No diagnostic reached the global handlers (tifftest::GlobalDiagnostics). */
bool noGlobalDiags()
{
    return GlobalDiagnostics::errors().empty() &&
           GlobalDiagnostics::warnings().empty();
}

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
    {
        ++n;
    }
    return n;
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
    GlobalDiagnostics global;
    EXPECT_EQ(TIFFFindCODEC(kUnknownScheme), nullptr);
    EXPECT_EQ(TIFFFindCODEC(kCustomScheme), nullptr);
    EXPECT_TRUE(noGlobalDiags());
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
    GlobalDiagnostics global;
    EXPECT_EQ(TIFFIsCODECConfigured(kUnknownScheme), 0);
    EXPECT_TRUE(noGlobalDiags());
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
        {
            sawNone = true;
        }
    }
    EXPECT_TRUE(sawNone);

    /* Conversely, every configured builtin is listed. */
    for (uint16_t scheme : kBuiltinSchemes)
    {
        if (!TIFFIsCODECConfigured(scheme))
        {
            continue;
        }
        SCOPED_TRACE(scheme);
        size_t matches = 0;
        for (size_t i = 0; i < n; ++i)
        {
            if (list.get()[i].scheme == scheme)
            {
                ++matches;
            }
        }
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
    {
        EXPECT_NE(list.get()[i].scheme, kCustomScheme);
    }
}

TEST_F(CodecTest, ConfiguredListHoldsSeveralRegisteredCodecsNewestFirst)
{
    /* The list is sized in one pass and filled in a second (issue #957);
     * several registrations must all fit, newest first, before the
     * builtins and the zero terminator. */
    size_t before = 0;
    {
        CodecList list = configuredCodecs();
        ASSERT_NE(list, nullptr);
        before = countCodecs(list.get());
    }
    CodecRegistration a(kCustomScheme, "UnitTestCodecA", countingInit);
    CodecRegistration b(static_cast<uint16_t>(kCustomScheme + 1),
                        "UnitTestCodecB", countingInit);
    CodecRegistration c(static_cast<uint16_t>(kCustomScheme + 2),
                        "UnitTestCodecC", countingInit);
    ASSERT_NE(a.get(), nullptr);
    ASSERT_NE(b.get(), nullptr);
    ASSERT_NE(c.get(), nullptr);
    CodecList list = configuredCodecs();
    ASSERT_NE(list, nullptr);
    const size_t n = countCodecs(list.get());
    ASSERT_EQ(n, before + 3);
    EXPECT_STREQ(list.get()[0].name, "UnitTestCodecC");
    EXPECT_STREQ(list.get()[1].name, "UnitTestCodecB");
    EXPECT_STREQ(list.get()[2].name, "UnitTestCodecA");
    EXPECT_EQ(list.get()[n].name, nullptr);
    EXPECT_EQ(list.get()[n].scheme, 0);
    EXPECT_EQ(list.get()[n].init, nullptr);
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
    {
        if (list.get()[i].scheme == COMPRESSION_NONE)
        {
            names.push_back(list.get()[i].name);
        }
    }
    ASSERT_EQ(names.size(), 2u);
    EXPECT_EQ(names[0], "UnitTestNone");
    EXPECT_EQ(names[1], "None");
}

/* ------------------------------------------------------------------ */
/* TIFFRegisterCODEC / TIFFUnRegisterCODEC                             */
/* ------------------------------------------------------------------ */

TEST_F(CodecTest, RegisterMakesSchemeFindable)
{
    GlobalDiagnostics global;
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
    EXPECT_TRUE(noGlobalDiags());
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
    GlobalDiagnostics global;
    {
        CodecRegistration reg(kCustomScheme, "UnitTestCodec", countingInit);
        ASSERT_NE(reg.get(), nullptr);
        ASSERT_NE(TIFFFindCODEC(kCustomScheme), nullptr);
        reg.reset();
        EXPECT_EQ(TIFFFindCODEC(kCustomScheme), nullptr);
        EXPECT_EQ(TIFFIsCODECConfigured(kCustomScheme), 0);
    }
    EXPECT_TRUE(noGlobalDiags());
}

TEST_F(CodecTest, UnRegisterUnknownCodecReportsError)
{
    /* Documented diagnostic, sent to the global error handler. */
    GlobalDiagnostics global;
    TIFFCodec notRegistered = {"UnitTestStray", kCustomScheme, countingInit};
    TIFFUnRegisterCODEC(&notRegistered);
    const std::vector<std::string> &msgs = GlobalDiagnostics::errors();
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_TRUE(isDiag(msgs[0], "TIFFUnRegisterCODEC",
                       {"UnitTestStray", "not registered"}));
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());

    /* A builtin entry is not "registered" either. */
    GlobalDiagnostics::errors().clear();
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
        {
            /* Current implementation value (zlib's worst-case bound). */
            EXPECT_EQ(ratio, 1032u);
        }
        else
        {
            /* An unconfigured codec leaves the ratio unknown. */
            EXPECT_EQ(ratio, 0u);
        }
    }
}

TEST_F(CodecTest, MaxCompressionRatioForLZWAndPackBits)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW) &&
        !TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "neither LZW nor PackBits is configured";
    }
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

/* ===================================================================== */
/* ported from test/test_codec_change_write.c                            */
/*                                                                       */
/* Writing a directory after its compression scheme was changed: the     */
/* private tags of the previous codec must not be written.  JPEGTables   */
/* and Predictor share a codec field bit, so the stale tag of one codec  */
/* looks set once the other's tag is set.                                */
/* ===================================================================== */

namespace
{

uint32_t ccwGet16(const uint8_t *p, bool big)
{
    return big ? ((uint32_t)p[0] << 8) | p[1] : ((uint32_t)p[1] << 8) | p[0];
}

uint32_t ccwGet32(const uint8_t *p, bool big)
{
    return big ? (ccwGet16(p, true) << 16) | ccwGet16(p + 2, true)
               : (ccwGet16(p + 2, false) << 16) | ccwGet16(p, false);
}

/* Whether the first IFD of the classic file has an entry for `tag`.  The
 * bytes are parsed directly because libtiff does not report every entry
 * of the file through its API. */
::testing::AssertionResult fileHasTag(const std::vector<uint8_t> &data,
                                      uint32_t tag)
{
    if (data.size() < 8)
    {
        return ::testing::AssertionFailure() << "short header";
    }
    const bool big = data[0] == 'M';
    const uint32_t off = ccwGet32(&data[4], big);
    if ((size_t)off + 2 > data.size())
    {
        return ::testing::AssertionFailure() << "IFD offset out of range";
    }
    const uint32_t n = ccwGet16(&data[off], big);
    if (n > (data.size() - off - 2) / 12)
    {
        return ::testing::AssertionFailure() << "truncated IFD";
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const size_t entry = off + 2 + (size_t)i * 12;
        if (entry + 12 > data.size())
        {
            return ::testing::AssertionFailure() << "truncated IFD";
        }
        if (ccwGet16(&data[entry], big) == tag)
        {
            return ::testing::AssertionSuccess();
        }
    }
    return ::testing::AssertionFailure() << "tag " << tag << " not present";
}

/* Set the compression to `first`, then to `second`, each followed by a
 * horizontal predictor if requested, and write one row. */
void writeCodecChangeFile(MemoryTiff &mem, ErrorCapture &cap, uint16_t first,
                          bool firstPredictor, uint16_t second,
                          bool secondPredictor)
{
    constexpr int kW = 16;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, first), 1);
    if (firstPredictor)
    {
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 1);
    }
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, second), 1);
    if (secondPredictor)
    {
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 1);
    }
    unsigned char row[kW];
    memset(row, 0x42, sizeof(row));
    ASSERT_GE(TIFFWriteScanline(t, row, 0, 0), 0);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);
}

/* The compression and predictor read back, and the file has no entry for
 * `strayTag`, a private tag of the previous codec. */
void checkCodecChangeFile(MemoryTiff &mem, ErrorCapture &cap,
                          uint16_t compression, uint16_t predictor,
                          uint32_t strayTag)
{
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t v = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, compression);
    if (predictor)
    {
        v = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PREDICTOR, &v), 1);
        EXPECT_EQ(v, predictor);
    }
    EXPECT_FALSE(fileHasTag(mem.data(), strayTag))
        << "stray tag " << strayTag << " of the previous codec was written";
}

} // namespace

TEST(CodecChangeWrite, PreviousCodecTagsAreNotWritten)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG) ||
        !TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "JPEG and LZW codecs both needed";
    }
    {
        /* JPEG then LZW + predictor: no stale JPEGTables. */
        MemoryTiff mem;
        ErrorCapture cap;
        ASSERT_NO_FATAL_FAILURE(writeCodecChangeFile(
            mem, cap, COMPRESSION_JPEG, false, COMPRESSION_LZW, true));
        ASSERT_NO_FATAL_FAILURE(checkCodecChangeFile(mem, cap, COMPRESSION_LZW,
                                                     PREDICTOR_HORIZONTAL,
                                                     TIFFTAG_JPEGTABLES));
    }
    /* The other way round: no stale Predictor with JPEG. */
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeCodecChangeFile(
        mem, cap, COMPRESSION_LZW, true, COMPRESSION_JPEG, false));
    ASSERT_NO_FATAL_FAILURE(
        checkCodecChangeFile(mem, cap, COMPRESSION_JPEG, 0, TIFFTAG_PREDICTOR));
}

/* ===================================================================== */
/* Changing the compression forgets the codec field bits (#992)          */
/*                                                                       */
/* Codecs reuse the field bits from FIELD_CODEC on for different tags,   */
/* so a bit left set by the previous codec used to make the writer fetch */
/* and write a tag of the new codec that was never set (Group3Options in */
/* a Fax4 file, BadFaxLines in a Fax3 file), or report "not supported by */
/* codec" errors for a write that succeeded.                             */
/* ===================================================================== */

namespace
{

/* The tags of the first IFD of a classic file, in file order. */
std::vector<uint32_t> fileTags(const std::vector<uint8_t> &data)
{
    std::vector<uint32_t> tags;
    if (data.size() < 8)
    {
        ADD_FAILURE() << "short header";
        return tags;
    }
    const bool big = data[0] == 'M';
    const uint32_t off = ccwGet32(&data[4], big);
    if ((size_t)off + 2 > data.size())
    {
        ADD_FAILURE() << "IFD offset out of range";
        return tags;
    }
    const uint32_t n = ccwGet16(&data[off], big);
    if ((size_t)off + 2 + (size_t)n * 12 > data.size())
    {
        ADD_FAILURE() << "truncated IFD";
        return tags;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const size_t entry = off + 2 + (size_t)i * 12;
        tags.push_back(ccwGet16(&data[entry], big));
    }
    return tags;
}

/* A codec with its private tags to set: a horizontal predictor, or
 * Group3Options = FILLBITS. */
struct CodecSetting
{
    uint16_t compression;
    bool predictor;
    bool group3Options;
};

struct CodecSwitch
{
    const char *name;
    CodecSetting first;
    CodecSetting second;
    uint16_t bitsPerSample;
    /* Private codec tags the file must have, and must not have. */
    std::vector<uint32_t> present;
    std::vector<uint32_t> absent;
};

const uint32_t kAllCodecTags[] = {TIFFTAG_PREDICTOR,
                                  TIFFTAG_JPEGTABLES,
                                  TIFFTAG_GROUP3OPTIONS,
                                  TIFFTAG_GROUP4OPTIONS,
                                  TIFFTAG_BADFAXLINES,
                                  TIFFTAG_CLEANFAXDATA,
                                  TIFFTAG_CONSECUTIVEBADFAXLINES};

void applyCodecSetting(TIFF *t, const CodecSetting &c)
{
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, c.compression), 1);
    if (c.predictor)
    {
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL), 1);
    }
    if (c.group3Options)
    {
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_GROUP3OPTIONS, GROUP3OPT_FILLBITS),
                  1);
    }
}

class CodecSwitchWrite : public ::testing::TestWithParam<CodecSwitch>
{
};

TEST_P(CodecSwitchWrite, OnlyTheNewCodecTagsAreWritten)
{
    const CodecSwitch &p = GetParam();
    if (!TIFFIsCODECConfigured(p.first.compression) ||
        !TIFFIsCODECConfigured(p.second.compression))
    {
        GTEST_SKIP() << "codec not configured";
    }
    constexpr uint32_t kW = 16;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, p.bitsPerSample), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        ASSERT_NO_FATAL_FAILURE(applyCodecSetting(t, p.first));
        ASSERT_NO_FATAL_FAILURE(applyCodecSetting(t, p.second));

        /* Tags of the previous codec are no longer set. */
        for (uint32_t tag : p.absent)
        {
            SCOPED_TRACE(tag);
            uint64_t buf[4] = {0, 0, 0, 0};
            EXPECT_EQ(TIFFGetField(t, tag, &buf[0], &buf[2]), 0);
        }

        std::vector<uint8_t> row(kW * p.bitsPerSample / 8, 0);
        ASSERT_GE(TIFFWriteScanline(t, row.data(), 0, 0), 0);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
    }
    EXPECT_TRUE(cap.errors().empty())
        << cap.errors().size() << " errors, first: " << cap.errors()[0];

    const std::vector<uint32_t> tags = fileTags(mem.data());
    for (uint32_t tag : kAllCodecTags)
    {
        const bool expected = std::find(p.present.begin(), p.present.end(),
                                        tag) != p.present.end();
        const bool found =
            std::find(tags.begin(), tags.end(), tag) != tags.end();
        EXPECT_EQ(found, expected) << "tag " << tag;
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint16_t v = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, p.second.compression);
    EXPECT_TRUE(cap.errors().empty());
}

const CodecSetting kNone = {COMPRESSION_NONE, false, false};
const CodecSetting kLzw = {COMPRESSION_LZW, false, false};
const CodecSetting kLzwPred = {COMPRESSION_LZW, true, false};
const CodecSetting kDeflatePred = {COMPRESSION_ADOBE_DEFLATE, true, false};
const CodecSetting kJpeg = {COMPRESSION_JPEG, false, false};
const CodecSetting kFax3Opt = {COMPRESSION_CCITTFAX3, false, true};
const CodecSetting kFax3 = {COMPRESSION_CCITTFAX3, false, false};
const CodecSetting kFax4 = {COMPRESSION_CCITTFAX4, false, false};

std::vector<CodecSwitch> codecSwitches()
{
    return {
        {"Fax3OptionsToFax4", kFax3Opt, kFax4, 1, {}, {TIFFTAG_GROUP3OPTIONS}},
        {"LzwPredictorToFax3",
         kLzwPred,
         kFax3,
         1,
         {},
         {TIFFTAG_PREDICTOR, TIFFTAG_BADFAXLINES}},
        {"Fax3OptionsToLzwPredictor",
         kFax3Opt,
         kLzwPred,
         8,
         {TIFFTAG_PREDICTOR},
         {TIFFTAG_GROUP3OPTIONS, TIFFTAG_BADFAXLINES}},
        {"Fax4ToFax3Options",
         kFax4,
         kFax3Opt,
         1,
         {TIFFTAG_GROUP3OPTIONS},
         {TIFFTAG_GROUP4OPTIONS}},
        {"JpegToLzwPredictor",
         kJpeg,
         kLzwPred,
         8,
         {TIFFTAG_PREDICTOR},
         {TIFFTAG_JPEGTABLES}},
        {"LzwPredictorToJpeg",
         kLzwPred,
         kJpeg,
         8,
         {TIFFTAG_JPEGTABLES},
         {TIFFTAG_PREDICTOR}},
        {"JpegToNone", kJpeg, kNone, 8, {}, {TIFFTAG_JPEGTABLES}},
        {"DeflatePredictorToNone",
         kDeflatePred,
         kNone,
         8,
         {},
         {TIFFTAG_PREDICTOR}},
        {"DeflatePredictorToLzw",
         kDeflatePred,
         kLzw,
         8,
         {},
         {TIFFTAG_PREDICTOR}},
        {"LzwPredictorToDeflatePredictor",
         kLzwPred,
         kDeflatePred,
         8,
         {TIFFTAG_PREDICTOR},
         {}},
        {"NoneToLzwPredictor", kNone, kLzwPred, 8, {TIFFTAG_PREDICTOR}, {}},
    };
}

INSTANTIATE_TEST_SUITE_P(Switches, CodecSwitchWrite,
                         ::testing::ValuesIn(codecSwitches()),
                         [](const ::testing::TestParamInfo<CodecSwitch> &info)
                         { return std::string(info.param.name); });

/* A directory read from an OJPEG file: changing its compression drops the
 * OJPEG tags, which are then reported as not set rather than as "not
 * supported by codec" errors. */
TEST(CodecSwitchRead, OjpegTagsAreForgottenAfterCompressionChange)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    const std::string path =
        tifftest::imagePath("ojpeg_zackthecat_subsamp22_single_strip.tiff");
    ErrorCapture cap;
    TiffPtr tif = adopt(TIFFOpenExt(path.c_str(), "r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    uint16_t compression = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_COMPRESSION, &compression), 1);
    ASSERT_EQ(compression, COMPRESSION_OJPEG);
    uint16_t proc = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_JPEGPROC, &proc), 1);
    const size_t errorsBefore = cap.errors().size();

    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
    EXPECT_EQ(TIFFGetField(t, TIFFTAG_JPEGPROC, &proc), 0);
    uint64_t offset = 0;
    EXPECT_EQ(TIFFGetField(t, TIFFTAG_JPEGIFOFFSET, &offset), 0);
    EXPECT_EQ(cap.errors().size(), errorsBefore)
        << "last error: " << cap.errors().back();
}

/* ------------------------------------------------------------------ */
/* TIFFUnsetField(TIFFTAG_COMPRESSION)                                 */
/* ------------------------------------------------------------------ */

/*
 * Unsetting Compression releases the codec, so that setting a codec
 * afterwards starts from a clean state (issue #1006).  Before the fix, the
 * old codec's tag methods were left installed and the next codec chained to
 * them: tags set afterwards were passed to the old codec with the new
 * codec's state, reading past its allocation, or, with the same codec set
 * again, recursing until the stack overflowed.
 */

/* Every pair of builtin codecs, the same codec included. */
TEST(CodecUnset, SetAnyCodecAfterUnset)
{
    for (uint16_t first : kBuiltinSchemes)
    {
        for (uint16_t second : kBuiltinSchemes)
        {
            SCOPED_TRACE(::testing::Message()
                         << "first " << first << ", second " << second);
            MemoryTiff mem;
            ErrorCapture cap;
            {
                TiffPtr tif = adopt(mem.open("w", cap.options()));
                ASSERT_NE(tif, nullptr);
                TIFF *t = tif.get();
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, first), 1);
                ASSERT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, second), 1);
                EXPECT_EQ(compressionOf(t), second);
                /* Tags after the change go through the new codec only. */
                ASSERT_NO_FATAL_FAILURE(setImage(t));
            }
            EXPECT_TRUE(cap.errors().empty())
                << "first error: " << cap.errors().front();
        }
    }
}

/* Unsetting Compression leaves no compression in effect. */
TEST(CodecUnset, UnsetFallsBackToNone)
{
    for (uint16_t scheme : kBuiltinSchemes)
    {
        SCOPED_TRACE(scheme);
        MemoryTiff mem;
        ErrorCapture cap;
        {
            TiffPtr tif = adopt(mem.open("w", cap.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, scheme), 1);
            ASSERT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
            uint16_t v = 0xffff;
            EXPECT_EQ(TIFFGetField(t, TIFFTAG_COMPRESSION, &v), 0);
            EXPECT_EQ(v, 0xffff);
            EXPECT_EQ(TIFFGetFieldDefaulted(t, TIFFTAG_COMPRESSION, &v), 1);
            EXPECT_EQ(v, COMPRESSION_NONE);
            EXPECT_EQ(TIFFGetMaxCompressionRatio(t), 1u);
            /* A second unset is harmless. */
            EXPECT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
            ASSERT_NO_FATAL_FAILURE(setImage(t));
        }
        EXPECT_TRUE(cap.errors().empty())
            << "first error: " << cap.errors().front();
    }
}

/* Data written after unsetting Compression is stored uncompressed, and the
 * file reads back as uncompressed. */
TEST(CodecUnset, DataAfterUnsetIsUncompressed)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    std::vector<uint8_t> strip(16 * 16);
    for (size_t i = 0; i < strip.size(); i++)
    {
        strip[i] = static_cast<uint8_t>(i);
    }
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setImage(t));
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_LZW)),
                  1);
        ASSERT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));
    }
    ASSERT_TRUE(cap.errors().empty())
        << "first error: " << cap.errors().front();

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    EXPECT_EQ(compressionOf(t), COMPRESSION_NONE);
    EXPECT_EQ(TIFFRawStripSize64(t, 0), strip.size());
    std::vector<uint8_t> back(strip.size());
    ASSERT_EQ(TIFFReadEncodedStrip(t, 0, back.data(),
                                   static_cast<tmsize_t>(back.size())),
              static_cast<tmsize_t>(back.size()));
    EXPECT_EQ(back, strip);
    EXPECT_TRUE(cap.errors().empty())
        << "first error: " << cap.errors().front();
}

/* Like TIFFSetField(), TIFFUnsetField() cannot change Compression once
 * image data has been written. */
TEST(CodecUnset, UnsetWhileWritingFails)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    std::vector<uint8_t> strip(16 * 16, 0x42);
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setImage(t));
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_LZW)),
                  1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));
        ASSERT_TRUE(cap.errors().empty());

        EXPECT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 0);
        EXPECT_TRUE(cap.errorsContain(
            "Cannot modify tag \"Compression\" while writing"));
        EXPECT_EQ(compressionOf(t), COMPRESSION_LZW);
    }
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(compressionOf(tif.get()), COMPRESSION_LZW);
}

/* Unsetting a Compression tag that is already absent changes nothing, so
 * it succeeds even once image data has been written. */
TEST(CodecUnset, UnsetAbsentCompressionWhileWritingSucceeds)
{
    std::vector<uint8_t> strip(16 * 16, 0x42);
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setImage(t));
        ASSERT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));

        EXPECT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
        uint16_t v = 0xffff;
        EXPECT_EQ(TIFFGetField(t, TIFFTAG_COMPRESSION, &v), 0);
    }
    EXPECT_TRUE(cap.errors().empty())
        << "first error: " << cap.errors().front();
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(compressionOf(tif.get()), COMPRESSION_NONE);
}

/*
 * The fallback after unsetting Compression is the builtin no-compression
 * codec, not a codec registered for COMPRESSION_NONE.  The unset clears the
 * Compression field bit, so a later change of Compression does not clean
 * up the codec in place: a registered codec with its own state or tag
 * methods would leak them into the next codec.
 */
TEST(CodecUnset, UnsetDoesNotUseRegisteredNoneCodec)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    std::vector<uint8_t> strip(16 * 16);
    for (size_t i = 0; i < strip.size(); i++)
    {
        strip[i] = static_cast<uint8_t>(i);
    }
    /* Constructed before the handle, so the handle is closed first. */
    CodecRegistration reg(COMPRESSION_NONE, "counting-none", countingInit);
    ASSERT_NE(reg.get(), nullptr);
    g_initCalls = 0;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        /* Explicit selection still uses the registered codec. */
        EXPECT_EQ(g_initCalls, 1);
        ASSERT_NO_FATAL_FAILURE(setImage(t));
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_LZW)),
                  1);
        g_initCalls = 0;

        ASSERT_EQ(TIFFUnsetField(t, TIFFTAG_COMPRESSION), 1);
        EXPECT_EQ(g_initCalls, 0);
        EXPECT_EQ(TIFFGetMaxCompressionRatio(t), 1u);
        /* countingInit installs no encoder; the builtin codec has one. */
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));
    }
    ASSERT_TRUE(cap.errors().empty())
        << "first error: " << cap.errors().front();
    reg.reset();

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    EXPECT_EQ(compressionOf(t), COMPRESSION_NONE);
    std::vector<uint8_t> back(strip.size());
    ASSERT_EQ(TIFFReadEncodedStrip(t, 0, back.data(),
                                   static_cast<tmsize_t>(back.size())),
              static_cast<tmsize_t>(back.size()));
    EXPECT_EQ(back, strip);
}

/*
 * An OJPEG image with separate planes finds the scan of each later plane by
 * reading on from the previous one, through the data of every strile.
 * When the scan is missing, the search failed for each strile of the plane
 * in turn, so reading the image took time quadratic in the number of
 * striles: an OSS-Fuzz testcase with 57037 tiles per plane ran for many
 * minutes (#1104).  A failed search is now remembered, and each later
 * strile of the plane fails at once.  If this regresses, the test runs
 * until the ctest timeout.
 */
TEST(OjpegDecode, MissingPlaneScanFailsWithoutRescanning)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    const std::string path =
        tifftest::imagePath("ojpeg_separate_planes_missing_sos.tiff");
    ErrorCapture cap;
    TiffPtr tif = adopt(TIFFOpenExt(path.c_str(), "r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    uint32_t width = 0;
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &width), 1);
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &length), 1);
    ASSERT_EQ(TIFFNumberOfTiles(t), 3u * 57037u);

    std::vector<uint32_t> raster(static_cast<size_t>(width) * length);
    /* As the OSS-Fuzz harness does, do not stop on errors: the failed
     * tiles are tolerated, so the read still reports success. */
    EXPECT_EQ(TIFFReadRGBAImage(t, width, length, raster.data(), 0), 1);
    EXPECT_TRUE(cap.errorsContain("Cannot find the scan of sample 1"));
    EXPECT_TRUE(cap.errorsContain("Cannot find the scan of sample 2"));
}

/*
 * Only a search that read all the data it needed is remembered as failed.
 * A failed seek or client read may succeed next time, so the next strile
 * of the plane searches again; once the search has run out of data, later
 * striles of the plane fail without reading anything.  The file is opened
 * with "r", so the strile offsets are already loaded and the search's
 * first seek and read are those of the strile data.
 */
void expectIoErrorDuringPlaneScanSearchIsNotCached(
    void (*injectFault)(MemoryTiff &, TIFF *))
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    std::ifstream in(
        tifftest::imagePath("ojpeg_separate_planes_missing_sos.tiff"),
        std::ios::binary);
    ASSERT_TRUE(in);
    MemoryTiff mem;
    mem.data().assign(std::istreambuf_iterator<char>(in),
                      std::istreambuf_iterator<char>());
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFNumberOfTiles(t), 3u * 57037u);
    /* The first two tiles of the second plane. */
    const uint32_t plane1 = 57037;
    const uint32_t plane1Next = plane1 + 1;
    std::vector<uint8_t> buf(static_cast<size_t>(TIFFTileSize(t)));
    const tmsize_t bufSize = static_cast<tmsize_t>(buf.size());

    /* The first plane's scan is found when the header is read. */
    (void)TIFFReadEncodedTile(t, 0, buf.data(), bufSize);

    injectFault(mem, t);
    EXPECT_EQ(TIFFReadEncodedTile(t, plane1, buf.data(), bufSize), -1);
    EXPECT_TRUE(cap.errorsContain(
        "I/O error while searching for the scan of sample 1"));
    EXPECT_FALSE(cap.errorsContain("Cannot find the scan of sample 1"));
    mem.resetFaults();

    const uint64_t beforeRetry = mem.readCalls();
    EXPECT_EQ(TIFFReadEncodedTile(t, plane1, buf.data(), bufSize), -1);
    EXPECT_GT(mem.readCalls(), beforeRetry);
    EXPECT_TRUE(cap.errorsContain("Cannot find the scan of sample 1"));

    const uint64_t beforeCached = mem.readCalls();
    EXPECT_EQ(TIFFReadEncodedTile(t, plane1Next, buf.data(), bufSize), -1);
    EXPECT_EQ(mem.readCalls(), beforeCached);
}

TEST(OjpegDecode, ReadErrorDuringPlaneScanSearchIsNotCached)
{
    expectIoErrorDuringPlaneScanSearchIsNotCached([](MemoryTiff &mem, TIFF *)
                                                  { mem.failReadsAfter(0); });
}

/*
 * A failed seek used to be ignored: the search read on from wherever the
 * client was, and with later seeks succeeding, it ran out of data and was
 * remembered as failed.  The client is first moved to the start of the
 * file, so that a read there succeeds, and only the first seek of the
 * search fails.
 */
TEST(OjpegDecode, SeekErrorDuringPlaneScanSearchIsNotCached)
{
    expectIoErrorDuringPlaneScanSearchIsNotCached(
        [](MemoryTiff &mem, TIFF *tif)
        {
            ASSERT_EQ(TIFFGetSeekProc(tif)(TIFFClientdata(tif), 0, SEEK_SET),
                      0u);
            mem.failOneSeekAfter(0);
        });
}

/* ------------------------------------------------------------------ */
/* Leaving a codec restores the default post-decoding step             */
/* ------------------------------------------------------------------ */

/*
 * The OJPEG codec installs its own post-decoding step, and its cleanup
 * left it installed after freeing the codec state.  Writing or reading a
 * strip after switching away from OJPEG then called it with no state
 * (issue #939).  Leaving a codec now restores the byte-swapping step that
 * BitsPerSample selects.
 */

TEST(CodecChange, WriteAfterSwitchingAwayFromOjpeg)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    std::vector<uint8_t> strip(16 * 16);
    for (size_t i = 0; i < strip.size(); i++)
    {
        strip[i] = static_cast<uint8_t>(i);
    }
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setImage(t));
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_OJPEG)),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_NONE)),
                  1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                        static_cast<tmsize_t>(strip.size())),
                  static_cast<tmsize_t>(strip.size()));
    }
    ASSERT_TRUE(cap.errors().empty())
        << "first error: " << cap.errors().front();

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(strip.size());
    ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), 0, back.data(),
                                   static_cast<tmsize_t>(back.size())),
              static_cast<tmsize_t>(back.size()));
    EXPECT_EQ(back, strip);
}

/* A 16-bit file in each byte order, so that one of them is byte-swapped
 * whatever the host's byte order, reads back correctly after switching a
 * read handle to OJPEG and back. */
TEST(CodecChange, SwitchingAwayFromOjpegRestoresByteSwapping)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_OJPEG))
    {
        GTEST_SKIP() << "OJPEG codec not configured";
    }
    std::vector<uint16_t> strip(16 * 16);
    for (size_t i = 0; i < strip.size(); i++)
    {
        strip[i] = static_cast<uint16_t>(0x0102 * (i + 1));
    }
    const tmsize_t size = static_cast<tmsize_t>(strip.size()) * 2;
    for (const char *mode : {"wl", "wb"})
    {
        SCOPED_TRACE(mode);
        MemoryTiff mem;
        ErrorCapture cap;
        {
            TiffPtr tif = adopt(mem.open(mode, cap.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_NO_FATAL_FAILURE(setImage(t));
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, uint16_t{16}), 1);
            std::vector<uint16_t> copy = strip; /* may be swapped in place */
            ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, copy.data(), size), size);
        }
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_OJPEG)),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION,
                               static_cast<uint16_t>(COMPRESSION_NONE)),
                  1);
        std::vector<uint16_t> back(strip.size());
        ASSERT_EQ(TIFFReadEncodedStrip(t, 0, back.data(), size), size);
        EXPECT_EQ(back, strip);
        EXPECT_TRUE(cap.errors().empty())
            << "first error: " << cap.errors().front();
    }
}

} // namespace
