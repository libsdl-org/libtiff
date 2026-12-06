/*
 * Black-box tests for custom tags and client info (tif_dirinfo.c,
 * tif_dir.c, tif_extension.c): TIFFMergeFieldInfo, TIFFSetTagExtender,
 * TIFFGetTagListCount, TIFFGetTagListEntry, TIFFAccessTagMethods,
 * TIFFSetClientInfo and TIFFGetClientInfo.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 *
 * The tag extender is process-global, and every test in this executable runs
 * in one process: an extender left installed would run for every handle any
 * later test opens.  Extenders are therefore only ever installed through
 * ExtenderGuard, which restores the previous one even when an assertion
 * fails, and the guard is always constructed before the handles it affects.
 *
 * Not tested, because neither tiffio.h nor the manual pages document the
 * behaviour: TIFFFieldInfo entries with invalid read/write counts, and NULL
 * names passed to TIFFSetClientInfo() or TIFFGetClientInfo().
 */

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/*
 * Custom tag ids in the reusable range (65000-65535).  None is registered
 * by libtiff; KnownTagIdsAreUnregistered asserts that.
 */
constexpr uint32_t kLongTag = 65200;
constexpr uint32_t kAsciiTag = 65201;
constexpr uint32_t kExtTag = 65202;

/*
 * Field definitions.  TIFFMergeFieldInfo() copies the TIFFFieldInfo entries
 * but keeps the field_name pointers, so the arrays (and their string
 * literals) have static lifetime.
 */
const TIFFFieldInfo kCustomFields[] = {
    {kLongTag, 1, 1, TIFF_LONG, FIELD_CUSTOM, 1, 0, "UnitTestLong"},
    {kAsciiTag, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
     "UnitTestAscii"},
};

/* A second definition of kLongTag, conflicting in type and name. */
const TIFFFieldInfo kConflictingLong[] = {
    {kLongTag, 1, 1, TIFF_SHORT, FIELD_CUSTOM, 1, 0, "UnitTestConflict"},
};

/* A redefinition of the builtin ImageWidth tag. */
const TIFFFieldInfo kConflictingBuiltin[] = {
    {TIFFTAG_IMAGEWIDTH, 1, 1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 0,
     "UnitTestImageWidth"},
};

/* Legacy fields whose set/get type is undefined by TIFFMergeFieldInfo(). */
constexpr uint32_t kLegacySamples = 65301;
constexpr uint32_t kLegacyCounted = 65302;
const TIFFFieldInfo kLegacyFields[] = {
    {kLegacySamples, TIFF_SPP, TIFF_SPP, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
     "PerSampleShorts"},
    {kLegacyCounted, 3, 3, TIFF_SHORT, FIELD_CUSTOM, 1, 1, "CountedShorts"},
};

/* The tag merged by mergingExtender(). */
const TIFFFieldInfo kExtFields[] = {
    {kExtTag, 1, 1, TIFF_LONG, FIELD_CUSTOM, 1, 0, "UnitTestExtender"},
};

/*
 * Extenders.  They are plain functions, so their state is file-scope.  Each
 * follows the pattern in doc/addingtags.rst: chain to the extender that was
 * installed before it, if any.
 */
TIFFExtendProc g_mergingParent = nullptr;
int g_mergingCalls = 0;
int g_mergingResult = -99;

void mergingExtender(TIFF *tif)
{
    ++g_mergingCalls;
    if (g_mergingParent)
    {
        (*g_mergingParent)(tif);
    }
    g_mergingResult = TIFFMergeFieldInfo(tif, kExtFields, 1);
}

TIFFExtendProc g_countingParent = nullptr;
int g_countingCalls = 0;

void countingExtender(TIFF *tif)
{
    ++g_countingCalls;
    if (g_countingParent)
    {
        (*g_countingParent)(tif);
    }
}

/*
 * Installs an extender for its lifetime and restores the previous one on
 * destruction.  If parentSlot is given, the previous extender is stored
 * there (for the extender to chain to) and cleared again on destruction.
 */
class ExtenderGuard
{
  public:
    ExtenderGuard(TIFFExtendProc ext, TIFFExtendProc *parentSlot)
        : prev_(TIFFSetTagExtender(ext)), slot_(parentSlot)
    {
        if (slot_)
        {
            *slot_ = prev_;
        }
    }

    ~ExtenderGuard()
    {
        TIFFSetTagExtender(prev_);
        if (slot_)
        {
            *slot_ = nullptr;
        }
    }

    ExtenderGuard(const ExtenderGuard &) = delete;
    ExtenderGuard &operator=(const ExtenderGuard &) = delete;

    TIFFExtendProc previous() const { return prev_; }

  private:
    TIFFExtendProc prev_;
    TIFFExtendProc *slot_;
};

/* The extender currently installed, observed through the public setter. */
TIFFExtendProc currentExtender()
{
    TIFFExtendProc cur = TIFFSetTagExtender(nullptr);
    TIFFSetTagExtender(cur);
    return cur;
}

/* Set the tags for a 4x2 8-bit greyscale image in the current directory. */
void setImage(TIFF *tif)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t{4}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{2}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t{2}), 1);
}

/* Write the whole image as strip 0, filled with zeros. */
void writeStrip(TIFF *tif)
{
    std::vector<uint8_t> buf(8, 0);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
}

/*
 * Write a one-directory file holding kLongTag and kAsciiTag, merging them
 * directly on the write handle.
 */
void writeCustomFile(MemoryTiff &mem, uint32_t longValue,
                     const char *asciiValue)
{
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), kLongTag, longValue), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), kAsciiTag, asciiValue), 1);
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Write a plain one-directory file with no custom tags. */
void writePlainFile(MemoryTiff &mem, int directories = 1)
{
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < directories; ++i)
        {
            ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
            ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ------------------------------------------------------------------ */
/* TIFFMergeFieldInfo                                                  */
/* ------------------------------------------------------------------ */

TEST(MergeFieldInfo, LegacyShortArraysKeepTheirElementWidth)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kLegacyFields, 2), 0);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{3}), 1);

    const uint16_t values[3] = {0x1111, 0x2222, 0x3333};
    uint16_t *got = nullptr;
    uint16_t count = 0;

    ASSERT_EQ(TIFFSetField(tif.get(), kLegacySamples, values), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), kLegacySamples, &got), 1);
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(got[2], values[2]);

    ASSERT_EQ(TIFFSetField(tif.get(), kLegacyCounted, 3, values), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), kLegacyCounted, &count, &got), 1);
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(count, 3);
    EXPECT_EQ(got[2], values[2]);
}

TEST(MergeFieldInfo, KnownTagIdsAreUnregistered)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kLongTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kAsciiTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kExtTag, TIFF_ANY), nullptr);
}

TEST(MergeFieldInfo, RegistersFieldsWithGivenDefinition)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    /* Returns 0 on success (not the number of fields merged). */
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);

    const TIFFField *lf = TIFFFindField(tif.get(), kLongTag, TIFF_ANY);
    ASSERT_NE(lf, nullptr);
    EXPECT_STREQ(TIFFFieldName(lf), "UnitTestLong");
    EXPECT_EQ(TIFFFieldDataType(lf), TIFF_LONG);
    EXPECT_EQ(TIFFFieldPassCount(lf), 0);
    EXPECT_EQ(TIFFFieldReadCount(lf), 1);
    EXPECT_EQ(TIFFFieldWriteCount(lf), 1);
    EXPECT_EQ(TIFFFieldIsAnonymous(lf), 0);

    const TIFFField *af = TIFFFieldWithName(tif.get(), "UnitTestAscii");
    ASSERT_NE(af, nullptr);
    EXPECT_EQ(TIFFFieldTag(af), kAsciiTag);
    EXPECT_EQ(TIFFFieldDataType(af), TIFF_ASCII);

    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(MergeFieldInfo, MergedTagsSetAndGetOnSameHandle)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);

    EXPECT_EQ(TIFFSetField(tif.get(), kLongTag, uint32_t{123456}), 1);
    EXPECT_EQ(TIFFSetField(tif.get(), kAsciiTag, "hello"), 1);

    uint32_t lv = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), kLongTag, &lv), 1);
    EXPECT_EQ(lv, 123456u);
    const char *av = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), kAsciiTag, &av), 1);
    EXPECT_STREQ(av, "hello");

    EXPECT_TRUE(cap.errors().empty());
}

TEST(MergeFieldInfo, SetBeforeMergeFailsAsUnknownTag)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFSetField(tif.get(), kLongTag, uint32_t{1}), 0);
    EXPECT_TRUE(cap.errorsContain("Unknown"));
}

TEST(MergeFieldInfo, ValuesPersistThroughWriteAndReopen)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeCustomFile(mem, 0xCAFEF00D, "custom text"));

    /*
     * A reading handle reads the first directory inside TIFFClientOpen(),
     * before the caller could call TIFFMergeFieldInfo(), so the definitions
     * are supplied through an extender for the read side (the pattern
     * doc/addingtags.rst describes).
     */
    struct Local
    {
        static void ext(TIFF *tif)
        {
            TIFFMergeFieldInfo(tif, kCustomFields, 2);
        }
    };
    ExtenderGuard guard(&Local::ext, nullptr);

    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    uint32_t lv = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), kLongTag, &lv), 1);
    EXPECT_EQ(lv, 0xCAFEF00Du);
    const char *av = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), kAsciiTag, &av), 1);
    EXPECT_STREQ(av, "custom text");

    const TIFFField *lf = TIFFFindField(tif.get(), kLongTag, TIFF_ANY);
    ASSERT_NE(lf, nullptr);
    EXPECT_STREQ(TIFFFieldName(lf), "UnitTestLong");
    EXPECT_EQ(TIFFFieldIsAnonymous(lf), 0);

    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(MergeFieldInfo, ReopenWithoutDefinitionReadsAnonymousField)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeCustomFile(mem, 77, "x"));

    /*
     * Without a definition the value is still in the file: the reader
     * registers an anonymous field whose value is read in the count + array
     * form.  No warning is emitted: unknown-tag warnings are off unless
     * enabled with TIFFOpenOptionsSetWarnAboutUnknownTags().
     */
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.warnings().empty());

    const TIFFField *lf = TIFFFindField(tif.get(), kLongTag, TIFF_ANY);
    ASSERT_NE(lf, nullptr);
    EXPECT_NE(TIFFFieldIsAnonymous(lf), 0);
    EXPECT_STRNE(TIFFFieldName(lf), "UnitTestLong");

    uint32_t count = 0;
    const uint32_t *values = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), kLongTag, &count, &values), 1);
    ASSERT_EQ(count, 1u);
    ASSERT_NE(values, nullptr);
    EXPECT_EQ(values[0], 77u);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(MergeFieldInfo, DirectMergeIsLostWhenDirectoryIsReset)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);
    ASSERT_NE(TIFFFindField(tif.get(), kLongTag, TIFF_ANY), nullptr);

    ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
    ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

    /*
     * Surprise (pinned): a definition merged directly on a handle lasts only
     * for the current directory.  Each directory set-up (here the new
     * directory started by TIFFWriteDirectory()) resets the field list to
     * the builtin tags and then runs the extender; only definitions merged
     * by an extender are re-established.
     */
    EXPECT_EQ(TIFFFindField(tif.get(), kLongTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kAsciiTag, TIFF_ANY), nullptr);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(MergeFieldInfo, DuplicateTagIdKeepsFirstDefinition)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);

    /*
     * Merging a conflicting definition for an already-known tag id reports
     * success (0) and emits no diagnostic, but is silently ignored: the
     * first definition stays in effect.
     */
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kConflictingLong, 1), 0);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    const TIFFField *lf = TIFFFindField(tif.get(), kLongTag, TIFF_ANY);
    ASSERT_NE(lf, nullptr);
    EXPECT_STREQ(TIFFFieldName(lf), "UnitTestLong");
    EXPECT_EQ(TIFFFieldDataType(lf), TIFF_LONG);
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "UnitTestConflict"), nullptr);

    /* Re-merging the identical definition is likewise a successful no-op. */
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);
    EXPECT_STREQ(TIFFFieldName(TIFFFindField(tif.get(), kLongTag, TIFF_ANY)),
                 "UnitTestLong");
}

TEST(MergeFieldInfo, RedefiningBuiltinTagIsIgnored)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kConflictingBuiltin, 1), 0);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    const TIFFField *wf =
        TIFFFindField(tif.get(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    ASSERT_NE(wf, nullptr);
    EXPECT_STREQ(TIFFFieldName(wf), "ImageWidth");
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "UnitTestImageWidth"), nullptr);
}

/* ------------------------------------------------------------------ */
/* TIFFGetTagListCount / TIFFGetTagListEntry                           */
/* ------------------------------------------------------------------ */

TEST(TagList, EmptyOnNewDirectory)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 0);

    /* Tags held in the fixed directory fields are not in the list. */
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 0);
}

TEST(TagList, GrowsInSetOrderWithMergedTags)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);

    ASSERT_EQ(TIFFSetField(tif.get(), kAsciiTag, "a"), 1);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), kAsciiTag);

    ASSERT_EQ(TIFFSetField(tif.get(), kLongTag, uint32_t{5}), 1);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 2);
    /* Entries are in the order the tags were first set, not tag order. */
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), kAsciiTag);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 1), kLongTag);

    /* Setting a tag again replaces its value without a new entry. */
    ASSERT_EQ(TIFFSetField(tif.get(), kAsciiTag, "b"), 1);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 2);

    /* Unsetting removes the entry. */
    ASSERT_EQ(TIFFUnsetField(tif.get(), kAsciiTag), 1);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), kLongTag);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(TagList, IncludesBuiltinCustomStorageTags)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    /*
     * The list is not limited to application-merged tags: builtin tags that
     * libtiff stores as custom values (such as Software) are listed too.
     */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SOFTWARE, "unit test"), 1);
    EXPECT_EQ(TIFFGetTagListCount(tif.get()), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0),
              static_cast<uint32_t>(TIFFTAG_SOFTWARE));
}

TEST(TagList, OutOfRangeIndexReturnsAllOnes)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kCustomFields, 2), 0);

    /*
     * The documentation does not specify the result for an index outside
     * [0, count); the implementation range-checks it and returns
     * (uint32_t)-1, without a diagnostic.
     */
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), UINT32_MAX);
    ASSERT_EQ(TIFFSetField(tif.get(), kLongTag, uint32_t{5}), 1);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 1), UINT32_MAX);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), -1), UINT32_MAX);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(TagList, ReflectsTagsReadFromFile)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeCustomFile(mem, 1, "z"));

    struct Local
    {
        static void ext(TIFF *tif)
        {
            TIFFMergeFieldInfo(tif, kCustomFields, 2);
        }
    };
    ExtenderGuard guard(&Local::ext, nullptr);

    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    /* Read in directory (ascending tag) order. */
    ASSERT_EQ(TIFFGetTagListCount(tif.get()), 2);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 0), kLongTag);
    EXPECT_EQ(TIFFGetTagListEntry(tif.get(), 1), kAsciiTag);
    EXPECT_TRUE(cap.errors().empty());
}

/* ------------------------------------------------------------------ */
/* TIFFSetTagExtender                                                  */
/* ------------------------------------------------------------------ */

TEST(TagExtender, NoneInstalledByDefault)
{
    /* Relies on every test restoring the extender through ExtenderGuard. */
    EXPECT_EQ(currentExtender(), nullptr);
}

TEST(TagExtender, SetReturnsPreviousExtender)
{
    {
        ExtenderGuard outer(&countingExtender, nullptr);
        EXPECT_EQ(outer.previous(), nullptr);
        EXPECT_EQ(currentExtender(), &countingExtender);
        {
            ExtenderGuard inner(&mergingExtender, nullptr);
            EXPECT_EQ(inner.previous(), &countingExtender);
            EXPECT_EQ(currentExtender(), &mergingExtender);
        }
        EXPECT_EQ(currentExtender(), &countingExtender);
    }
    EXPECT_EQ(currentExtender(), nullptr);
}

TEST(TagExtender, RunsForEveryHandleOpened)
{
    /*
     * The extender runs for every TIFF handle opened while it is installed,
     * whatever file it is, and for every directory set up on that handle.
     */
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writePlainFile(mem, 2));

    ExtenderGuard guard(&countingExtender, &g_countingParent);
    g_countingCalls = 0;
    ErrorCapture cap;

    {
        MemoryTiff other;
        TiffPtr tif = adopt(other.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(g_countingCalls, 1);
    }

    g_countingCalls = 0;
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        /* Once, for directory 0 (read during TIFFClientOpen()). */
        EXPECT_EQ(g_countingCalls, 1);

        ASSERT_EQ(TIFFReadDirectory(tif.get()), 1);
        EXPECT_EQ(g_countingCalls, 2);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
        EXPECT_EQ(g_countingCalls, 3);
    }

    g_countingCalls = 0;
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(g_countingCalls, 1);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(TagExtender, MergedTagsAreUsableAndPersist)
{
    ExtenderGuard guard(&mergingExtender, &g_mergingParent);
    g_mergingCalls = 0;
    g_mergingResult = -99;

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_GE(g_mergingCalls, 1);
        EXPECT_EQ(g_mergingResult, 0);

        const TIFFField *f = TIFFFindField(tif.get(), kExtTag, TIFF_ANY);
        ASSERT_NE(f, nullptr);
        EXPECT_STREQ(TIFFFieldName(f), "UnitTestExtender");

        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), kExtTag, uint32_t{4242}), 1);
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

        /* Unlike a direct merge, the definition survives a new directory. */
        EXPECT_NE(TIFFFindField(tif.get(), kExtTag, TIFF_ANY), nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), kExtTag, uint32_t{4343}), 1);
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        uint32_t v = 0;
        EXPECT_EQ(TIFFGetField(tif.get(), kExtTag, &v), 1);
        EXPECT_EQ(v, 4242u);
        ASSERT_EQ(TIFFReadDirectory(tif.get()), 1);
        EXPECT_EQ(TIFFGetField(tif.get(), kExtTag, &v), 1);
        EXPECT_EQ(v, 4343u);
        EXPECT_EQ(
            TIFFFieldIsAnonymous(TIFFFindField(tif.get(), kExtTag, TIFF_ANY)),
            0);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(TagExtender, ChainedExtendersBothRun)
{
    ExtenderGuard parent(&countingExtender, &g_countingParent);
    ExtenderGuard child(&mergingExtender, &g_mergingParent);
    EXPECT_EQ(g_mergingParent, &countingExtender);
    g_countingCalls = 0;
    g_mergingCalls = 0;

    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(g_mergingCalls, 1);
    EXPECT_EQ(g_countingCalls, 1);
    EXPECT_NE(TIFFFindField(tif.get(), kExtTag, TIFF_ANY), nullptr);
}

TEST(TagExtender, RemovedExtenderNoLongerRuns)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        ExtenderGuard guard(&mergingExtender, &g_mergingParent);
    }
    g_mergingCalls = 0;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(g_mergingCalls, 0);
    EXPECT_EQ(TIFFFindField(tif.get(), kExtTag, TIFF_ANY), nullptr);
}

/* ------------------------------------------------------------------ */
/* TIFFAccessTagMethods                                                */
/* ------------------------------------------------------------------ */

TIFFVSetMethod g_origVSet = nullptr;
TIFFVGetMethod g_origVGet = nullptr;
std::vector<uint32_t> g_vsetTags;
std::vector<uint32_t> g_vgetTags;
uint32_t g_rejectTag = 0;

int wrappedVSet(TIFF *tif, uint32_t tag, va_list ap)
{
    g_vsetTags.push_back(tag);
    if (tag == g_rejectTag)
    {
        return 0;
    }
    return (*g_origVSet)(tif, tag, ap);
}

int wrappedVGet(TIFF *tif, uint32_t tag, va_list ap)
{
    g_vgetTags.push_back(tag);
    return (*g_origVGet)(tif, tag, ap);
}

/*
 * Wraps a handle's vsetfield/vgetfield methods for its lifetime and restores
 * the originals on destruction.  Declare it after the TiffPtr it wraps, so
 * that the methods are restored before the handle is closed.
 */
class TagMethodsWrapper
{
  public:
    explicit TagMethodsWrapper(TIFF *tif) : methods_(TIFFAccessTagMethods(tif))
    {
        g_vsetTags.clear();
        g_vgetTags.clear();
        g_rejectTag = 0;
        g_origVSet = methods_->vsetfield;
        g_origVGet = methods_->vgetfield;
        methods_->vsetfield = &wrappedVSet;
        methods_->vgetfield = &wrappedVGet;
    }

    ~TagMethodsWrapper()
    {
        methods_->vsetfield = g_origVSet;
        methods_->vgetfield = g_origVGet;
        g_origVSet = nullptr;
        g_origVGet = nullptr;
    }

    TagMethodsWrapper(const TagMethodsWrapper &) = delete;
    TagMethodsWrapper &operator=(const TagMethodsWrapper &) = delete;

  private:
    TIFFTagMethods *methods_;
};

TEST(TagMethods, AccessReturnsStableNonNullMethods)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    TIFFTagMethods *m = TIFFAccessTagMethods(tif.get());
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(TIFFAccessTagMethods(tif.get()), m);
    EXPECT_NE(m->vsetfield, nullptr);
    EXPECT_NE(m->vgetfield, nullptr);

    /* Each handle has its own methods. */
    MemoryTiff mem2;
    TiffPtr tif2 = adopt(mem2.open("w", cap.options()));
    ASSERT_NE(tif2, nullptr);
    EXPECT_NE(TIFFAccessTagMethods(tif2.get()), m);
}

TEST(TagMethods, WrappedMethodsSeeSetAndGetAndDelegate)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFFTagMethods *m = TIFFAccessTagMethods(tif.get());
    const TIFFVSetMethod origSet = m->vsetfield;
    const TIFFVGetMethod origGet = m->vgetfield;
    {
        TagMethodsWrapper wrap(tif.get());

        /* TIFFSetField() calls vsetfield exactly once, with the tag. */
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{17}), 1);
        ASSERT_EQ(g_vsetTags.size(), 1u);
        EXPECT_EQ(g_vsetTags[0], static_cast<uint32_t>(TIFFTAG_IMAGEWIDTH));

        /* TIFFGetField() calls vgetfield, and the delegated value is real. */
        uint32_t w = 0;
        EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &w), 1);
        EXPECT_EQ(w, 17u);
        ASSERT_EQ(g_vgetTags.size(), 1u);
        EXPECT_EQ(g_vgetTags[0], static_cast<uint32_t>(TIFFTAG_IMAGEWIDTH));

        /* A tag that is not set is rejected before vgetfield is called. */
        uint16_t bps = 0;
        EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_BITSPERSAMPLE, &bps), 0);
        EXPECT_EQ(g_vgetTags.size(), 1u);

        /* An unknown tag is rejected before vsetfield is called. */
        EXPECT_EQ(TIFFSetField(tif.get(), kLongTag, uint32_t{1}), 0);
        EXPECT_EQ(g_vsetTags.size(), 1u);
        EXPECT_TRUE(cap.errorsContain("Unknown"));
    }
    /* Restored. */
    EXPECT_EQ(m->vsetfield, origSet);
    EXPECT_EQ(m->vgetfield, origGet);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{3}), 1);
}

TEST(TagMethods, WrapperResultIsReturnedBySetField)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    {
        TagMethodsWrapper wrap(tif.get());
        g_rejectTag = TIFFTAG_IMAGEWIDTH;
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{9}), 0);
        EXPECT_EQ(g_vsetTags.size(), 1u);
    }
    /* The rejected value was never stored. */
    uint32_t w = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &w), 0);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(TagMethods, NewDirectoryResetsMethods)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFFTagMethods *m = TIFFAccessTagMethods(tif.get());
    {
        TagMethodsWrapper wrap(tif.get());
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

        /*
         * Surprise (pinned): the wrap lasts only for the current directory.
         * Setting up the next directory reinstalls the default methods, so
         * the wrapper is no longer called.  (Wrappers that must persist are
         * reinstalled from a tag extender.)
         */
        EXPECT_NE(m->vsetfield, &wrappedVSet);
        EXPECT_NE(m->vgetfield, &wrappedVGet);
        const size_t before = g_vsetTags.size();
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{4}), 1);
        EXPECT_EQ(g_vsetTags.size(), before);
    }
    EXPECT_TRUE(cap.errors().empty());
}

/* ------------------------------------------------------------------ */
/* TIFFSetClientInfo / TIFFGetClientInfo                               */
/* ------------------------------------------------------------------ */

TEST(ClientInfo, UnknownNameReturnsNull)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-absent"), nullptr);
}

TEST(ClientInfo, StoresAndRetrievesNamedPointers)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    int a = 1;
    int b = 2;
    TIFFSetClientInfo(tif.get(), &a, "unit-test-a");
    TIFFSetClientInfo(tif.get(), &b, "unit-test-b");
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-a"), &a);
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-b"), &b);
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-c"), nullptr);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(ClientInfo, NameIsMatchedByContent)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    int a = 1;
    {
        /* The name is copied: the caller's buffer need not outlive the call. */
        std::string name = "unit-test-name";
        TIFFSetClientInfo(tif.get(), &a, name.c_str());
        name.assign("overwritten-buf");
    }
    const std::string lookup = "unit-test-name";
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), lookup.c_str()), &a);
    /* Matching is exact (case-sensitive, whole name). */
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "UNIT-TEST-NAME"), nullptr);
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test"), nullptr);
}

TEST(ClientInfo, SameNameReplaces)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);

    int a = 1;
    int b = 2;
    TIFFSetClientInfo(tif.get(), &a, "unit-test-x");
    TIFFSetClientInfo(tif.get(), &b, "unit-test-x");
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-x"), &b);

    /* Setting NULL is indistinguishable from an unknown name. */
    TIFFSetClientInfo(tif.get(), nullptr, "unit-test-x");
    EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-x"), nullptr);
}

TEST(ClientInfo, IsHandleLocalAndSurvivesDirectoryChanges)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writePlainFile(mem, 2));

    ErrorCapture cap;
    int a = 1;
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFFSetClientInfo(tif.get(), &a, "unit-test-dir");
        ASSERT_EQ(TIFFReadDirectory(tif.get()), 1);
        EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-dir"), &a);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
        EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-dir"), &a);
    }
    {
        /* Not stored in the file, nor shared with other handles. */
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFGetClientInfo(tif.get(), "unit-test-dir"), nullptr);
    }
    EXPECT_TRUE(cap.errors().empty());
}

/* ===================================================================== */
/* ported from test/test_signed_tags.c                                   */
/*                                                                       */
/* Tests signed custom tags, user-defined tag definitions (including a  */
/* NULL field name), preventing anonymous tags from being read by       */
/* defining them as FIELD_IGNORE (issue #532), immediate freeing of the */
/* TIFFFieldInfo array passed to TIFFMergeFieldInfo() inside the        */
/* extender, and TIFF_LONG8/TIFF_IFD8 handling in BigTIFF and           */
/* ClassicTIFF, including reading with exchanged IFD8/LONG8 types.      */
/* ===================================================================== */

#define SIGNED_FIELD_IGNORE 0 /* same as FIELD_PSEUDO */

enum
{
    SINT8 = 65100,
    SINT16,
    SINT32,
    SINT64,
    C0_SINT8,
    C0_SINT16,
    C0_SINT32,
    C0_SINT64,
    C16_SINT8,
    C16_SINT16,
    C16_SINT32,
    C16_SINT64,
    C32_SINT8,
    C32_SINT16,
    C32_SINT32,
    C32_SINT64,
    C32_SINT64NULL,
    IFD8_Max32,
    IFD8_Max32_u32,
    IFD8_Max64,
    C0_IFD8_Max32,
    C0_IFD8_Max64,
    C16_IFD8_Max32,
    C16_IFD8_Max64,
    C32_IFD8_Max32,
    C32_IFD8_Max64,
    UINT64_Max32,
    UINT64_Max32_u32,
    UINT64_Max64,
    C0_UINT64_Max32,
    C0_UINT64_Max64,
    C16_UINT64_Max32,
    C16_UINT64_Max64,
    C32_UINT64_Max32,
    C32_UINT64_Max64,
};

const TIFFFieldInfo kSignedFieldInfo[] = {
    {SINT8, 1, 1, TIFF_SBYTE, FIELD_CUSTOM, 0, 0, "SINT8"},
    {SINT16, 1, 1, TIFF_SSHORT, FIELD_CUSTOM, 0, 0, "SINT16"},
    {SINT32, 1, 1, TIFF_SLONG, FIELD_CUSTOM, 0, 0, "SINT32"},
    {SINT64, 1, 1, TIFF_SLONG8, FIELD_CUSTOM, 0, 0, "SINT64"},
    {C0_SINT8, 6, 6, TIFF_SBYTE, FIELD_CUSTOM, 0, 0, "C0_SINT8"},
    {C0_SINT16, 6, 6, TIFF_SSHORT, FIELD_CUSTOM, 0, 0, "C0_SINT16"},
    {C0_SINT32, 6, 6, TIFF_SLONG, FIELD_CUSTOM, 0, 0, "C0_SINT32"},
    {C0_SINT64, 6, 6, TIFF_SLONG8, FIELD_CUSTOM, 0, 0, "C0_SINT64"},
    {C16_SINT8, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_SBYTE, FIELD_CUSTOM, 0, 1,
     "C16_SINT8"},
    {C16_SINT16, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_SSHORT, FIELD_CUSTOM, 0, 1,
     "C16_SINT16"},
    {C16_SINT32, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_SLONG, FIELD_CUSTOM, 0, 1,
     "C16_SINT32"},
    {C16_SINT64, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_SLONG8, FIELD_CUSTOM, 0, 1,
     "C16_SINT64"},
    {C32_SINT8, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SBYTE, FIELD_CUSTOM, 0, 1,
     "C32_SINT8"},
    {C32_SINT16, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SSHORT, FIELD_CUSTOM, 0,
     1, "C32_SINT16"},
    {C32_SINT32, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SLONG, FIELD_CUSTOM, 0, 1,
     "C32_SINT32"},
    {C32_SINT64, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SLONG8, FIELD_CUSTOM, 0,
     1, "C32_SINT64"},
    /* A NULL field_name in a static const array is possible because it is
     * handled within TIFFMergeFieldInfo(). */
    {C32_SINT64NULL, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SLONG8, FIELD_CUSTOM,
     0, 1, nullptr},
    /* TIFF_IFD8 is written as TIFF_IFD for ClassicTIFF, as comparison to
     * TIFF_LONG8. */
    {IFD8_Max32, 1, 1, TIFF_IFD8, FIELD_CUSTOM, 0, 0, "IFD8_Max32"},
    {IFD8_Max32_u32, 1, 1, TIFF_IFD8, FIELD_CUSTOM, 0, 0, "IFD8_Max32_u32"},
    {IFD8_Max64, 1, 1, TIFF_IFD8, FIELD_CUSTOM, 0, 0, "IFD8_Max64"},
    {C0_IFD8_Max32, 4, 4, TIFF_IFD8, FIELD_CUSTOM, 0, 0, "C0_IFD8_Max32"},
    {C0_IFD8_Max64, 4, 4, TIFF_IFD8, FIELD_CUSTOM, 0, 0, "C0_IFD8_Max64"},
    {C16_IFD8_Max32, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_IFD8, FIELD_CUSTOM, 0,
     1, "C16_IFD8_Max32"},
    {C16_IFD8_Max64, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_IFD8, FIELD_CUSTOM, 0,
     1, "C16_IFD8_Max64"},
    {C32_IFD8_Max32, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_IFD8, FIELD_CUSTOM, 0,
     1, "C32_IFD8_Max32"},
    {C32_IFD8_Max64, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_IFD8, FIELD_CUSTOM, 0,
     1, "C32_IFD8_Max64"},
    /* TIFF_LONG8 is written as TIFF_LONG for ClassicTIFF. */
    {UINT64_Max32, 1, 1, TIFF_LONG8, FIELD_CUSTOM, 0, 0, "UINT64_Max32"},
    {UINT64_Max32_u32, 1, 1, TIFF_LONG8, FIELD_CUSTOM, 0, 0,
     "UINT64_Max32_u32"},
    {UINT64_Max64, 1, 1, TIFF_LONG8, FIELD_CUSTOM, 0, 0, "UINT64_Max64"},
    {C0_UINT64_Max32, 4, 4, TIFF_LONG8, FIELD_CUSTOM, 0, 0, "C0_UINT64_Max32"},
    {C0_UINT64_Max64, 4, 4, TIFF_LONG8, FIELD_CUSTOM, 0, 0, "C0_UINT64_Max64"},
    {C16_UINT64_Max32, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_LONG8, FIELD_CUSTOM,
     0, 1, "C16_UINT64_Max32"},
    {C16_UINT64_Max64, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_LONG8, FIELD_CUSTOM,
     0, 1, "C16_UINT64_Max64"},
    {C32_UINT64_Max32, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_LONG8, FIELD_CUSTOM,
     0, 1, "C32_UINT64_Max32"},
    {C32_UINT64_Max64, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_LONG8, FIELD_CUSTOM,
     0, 1, "C32_UINT64_Max64"},
};
constexpr uint32_t kNSignedFieldInfo =
    sizeof(kSignedFieldInfo) / sizeof(kSignedFieldInfo[0]);

/* The field array the extender merges; tests point it at a modified heap
 * copy to prove that libtiff copies the entries rather than keeping the
 * caller's pointer. */
const TIFFFieldInfo *g_signedFields = kSignedFieldInfo;
uint32_t g_nSignedFields = kNSignedFieldInfo;
TIFFExtendProc g_signedParent = nullptr;

void signedTagsExtender(TIFF *tif)
{
    TIFFMergeFieldInfo(tif, g_signedFields, static_cast<int>(g_nSignedFields));
    if (g_signedParent)
    {
        (*g_signedParent)(tif);
    }
}

/*-- Test arrays for writing and reading of IFD8 and LONG8 arrays. --*/
constexpr uint64_t kU64MaxIfdTest = UINT64_MAX - 2;
const int8_t kS8[] = {-8, -9, -10, -11, INT8_MAX, INT8_MIN};
const int16_t kS16[] = {-16, -17, -18, -19, INT16_MAX, INT16_MIN};
const int32_t kS32[] = {-32, -33, -34, -35, INT32_MAX, INT32_MIN};
const int64_t kS64[] = {-64, -65, -66, -67, INT64_MAX, INT64_MIN};
const uint64_t kU64_32[] = {0, 34, INT32_MAX, UINT32_MAX};
const uint64_t kU64[] = {0, 64, INT64_MAX, kU64MaxIfdTest};

template <typename T, size_t N> constexpr uint32_t countOf(const T (&)[N])
{
    return static_cast<uint32_t>(N);
}

class SignedTags : public ::testing::Test
{
  protected:
    /*
     * The exact write sequence of writeTestTiff(): every signed tag,
     * the IFD8 and LONG8 singles and arrays, then a 1x1 dummy image.
     * Values above UINT32_MAX must be rejected by ClassicTIFF and
     * accepted by BigTIFF.
     */
    void writeTestTiff(bool isBigTiff)
    {
        TiffPtr tif = adopt(mem_.open(isBigTiff ? "w8" : "w", cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        /* Signed data types. */
        ASSERT_EQ(TIFFSetField(t, SINT8, kS8[0]), 1);
        ASSERT_EQ(TIFFSetField(t, SINT16, kS16[0]), 1);
        ASSERT_EQ(TIFFSetField(t, SINT32, kS32[0]), 1);

        TIFFSetField(t, C0_SINT8, &kS8);
        TIFFSetField(t, C0_SINT16, &kS16);
        TIFFSetField(t, C0_SINT32, &kS32);

        TIFFSetField(t, C16_SINT8, 6, &kS8);
        TIFFSetField(t, C16_SINT16, 6, &kS16);
        TIFFSetField(t, C16_SINT32, 6, &kS32);

        TIFFSetField(t, C16_SINT8, 6, &kS8);
        TIFFSetField(t, C16_SINT16, 6, &kS16);
        TIFFSetField(t, C16_SINT32, 6, &kS32);

        TIFFSetField(t, C32_SINT8, 6, &kS8);
        TIFFSetField(t, C32_SINT16, 6, &kS16);
        TIFFSetField(t, C32_SINT32, 6, &kS32);

        if (isBigTiff)
        {
            ASSERT_EQ(TIFFSetField(t, SINT64, kS64[0]), 1);
            ASSERT_EQ(TIFFSetField(t, C0_SINT64, &kS64), 1);
            ASSERT_EQ(TIFFSetField(t, C16_SINT64, countOf(kS64), &kS64), 1);
            ASSERT_EQ(TIFFSetField(t, C32_SINT64, countOf(kS64), &kS64), 1);
            ASSERT_EQ(TIFFSetField(t, C32_SINT64NULL, countOf(kS64), &kS64), 1);
        }

        /* TIFF_IFD8: values that fit in 32 bits are written everywhere;
         * values above UINT32_MAX only to BigTIFF.  (Casts to uint64_t for
         * x32 va_arg integer promotion, as in the original.) */
        EXPECT_EQ(TIFFSetField(t, IFD8_Max32, (uint64_t)UINT32_MAX), 1);
        EXPECT_EQ(TIFFSetField(t, IFD8_Max32_u32, (uint64_t)UINT32_MAX), 1);
        EXPECT_EQ(TIFFSetField(t, IFD8_Max64, kU64MaxIfdTest),
                  isBigTiff ? 1 : 0)
            << "IFD8 value above UINT32_MAX and ClassicTIFF";
        EXPECT_EQ(TIFFSetField(t, C0_IFD8_Max32, &kU64_32), 1);
        EXPECT_EQ(TIFFSetField(t, C0_IFD8_Max64, &kU64), isBigTiff ? 1 : 0);
        EXPECT_EQ(TIFFSetField(t, C16_IFD8_Max32, countOf(kU64_32), &kU64_32),
                  1);
        EXPECT_EQ(TIFFSetField(t, C16_IFD8_Max64, countOf(kU64), &kU64),
                  isBigTiff ? 1 : 0);
        EXPECT_EQ(TIFFSetField(t, C32_IFD8_Max32, countOf(kU64_32), &kU64_32),
                  1);
        EXPECT_EQ(TIFFSetField(t, C32_IFD8_Max64, countOf(kU64), &kU64),
                  isBigTiff ? 1 : 0);

        /* TIFF_LONG8, under the same rule. */
        EXPECT_EQ(TIFFSetField(t, UINT64_Max32, (uint64_t)UINT32_MAX), 1);
        EXPECT_EQ(TIFFSetField(t, UINT64_Max32_u32, (uint64_t)UINT32_MAX), 1);
        EXPECT_EQ(TIFFSetField(t, UINT64_Max64, kU64MaxIfdTest),
                  isBigTiff ? 1 : 0)
            << "LONG8 value above UINT32_MAX and ClassicTIFF";
        EXPECT_EQ(TIFFSetField(t, C0_UINT64_Max32, &kU64_32), 1);
        EXPECT_EQ(TIFFSetField(t, C0_UINT64_Max64, &kU64), isBigTiff ? 1 : 0);
        EXPECT_EQ(TIFFSetField(t, C16_UINT64_Max32, countOf(kU64_32), &kU64_32),
                  1);
        EXPECT_EQ(TIFFSetField(t, C16_UINT64_Max64, countOf(kU64), &kU64),
                  isBigTiff ? 1 : 0);
        EXPECT_EQ(TIFFSetField(t, C32_UINT64_Max32, countOf(kU64_32), &kU64_32),
                  1);
        EXPECT_EQ(TIFFSetField(t, C32_UINT64_Max64, countOf(kU64), &kU64),
                  isBigTiff ? 1 : 0);

        /* Dummy image data. */
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1);
        ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, (void *)"\0", 1), 1);
    }

    /* READ_CHECK_SINGLE_VALUE: a big value must not be readable from a
     * ClassicTIFF; everything else must read back equal. */
    void readCheckSingleU64(TIFF *tif, uint32_t tag, const char *name,
                            uint64_t expected, bool valueIsBig, bool isBigTiff)
    {
        SCOPED_TRACE(name);
        uint64_t v = 0;
        const int ret = TIFFGetField(tif, tag, &v);
        if (valueIsBig && !isBigTiff)
        {
            EXPECT_EQ(ret, 0)
                << "a >32-bit value was read back from a ClassicTIFF";
            return;
        }
        ASSERT_EQ(ret, 1);
        EXPECT_EQ(v, expected);
    }

    /* READ_CHECK_C0_ARRAY / READ_CHECK_Cxx_ARRAY for uint64_t arrays. */
    enum class Count
    {
        Fixed, /* C0: no count argument */
        U16,   /* C16: uint16_t count */
        U32    /* C32: uint32_t count */
    };

    void readCheckU64Array(TIFF *tif, uint32_t tag, const char *name,
                           Count countKind, const uint64_t *expected,
                           uint32_t expectedCount, bool valueIsBig,
                           bool isBigTiff)
    {
        SCOPED_TRACE(name);
        const uint64_t *p = nullptr;
        uint16_t c16 = 0;
        uint32_t c32 = 0;
        int ret;
        uint32_t count = expectedCount;
        switch (countKind)
        {
            case Count::Fixed:
                ret = TIFFGetField(tif, tag, &p);
                break;
            case Count::U16:
                ret = TIFFGetField(tif, tag, &c16, &p);
                count = c16;
                break;
            case Count::U32:
                ret = TIFFGetField(tif, tag, &c32, &p);
                count = c32;
                break;
        }
        if (valueIsBig && !isBigTiff)
        {
            EXPECT_TRUE(ret != 1 || p == nullptr)
                << "a >32-bit array was read back from a ClassicTIFF";
            return;
        }
        ASSERT_EQ(ret, 1);
        ASSERT_NE(p, nullptr);
        ASSERT_EQ(count, expectedCount);
        for (uint32_t k = 0; k < count; k++)
        {
            EXPECT_EQ(p[k], expected[k]) << "index " << k;
        }
    }

    /* The exact read sequence of readTestTiff().  With exchange set, the
     * extender merges a heap copy whose IFD8 and LONG8 field_types are
     * exchanged, and the copy is freed right after TIFFOpen() to prove
     * that libtiff copied it. */
    void readTestTiff(bool isBigTiff, bool exchange)
    {
        std::vector<TIFFFieldInfo> copy;
        if (exchange)
        {
            copy.assign(kSignedFieldInfo, kSignedFieldInfo + kNSignedFieldInfo);
            for (int i = 17; i < 17 + 9; i++)
            {
                copy[i].field_type = TIFF_LONG8;
                copy[i + 9].field_type = TIFF_IFD8;
            }
            g_signedFields = copy.data();
        }

        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        if (exchange)
        {
            /* The copy must not be needed anymore, as long as the still
             * active extender is not called again. */
            copy.clear();
            copy.shrink_to_fit();
            g_signedFields = kSignedFieldInfo;
        }
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        int8_t s8l = 0;
        int16_t s16l = 0;
        int32_t s32l = 0;
        int64_t s64l = 0;
        uint16_t count = 0;
        uint32_t count32 = 0;

        ASSERT_EQ(TIFFGetField(t, SINT8, &s8l), 1);
        EXPECT_EQ(s8l, kS8[0]);
        ASSERT_EQ(TIFFGetField(t, SINT16, &s16l), 1);
        EXPECT_EQ(s16l, kS16[0]);
        ASSERT_EQ(TIFFGetField(t, SINT32, &s32l), 1);
        EXPECT_EQ(s32l, kS32[0]);

        const int8_t *s8p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C0_SINT8, &s8p), 1);
        for (uint32_t i = 0; i < countOf(kS8); i++)
        {
            EXPECT_EQ(s8p[i], kS8[i]) << "C0_SINT8 index " << i;
        }

        const int16_t *s16p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C0_SINT16, &s16p), 1);
        for (uint32_t i = 0; i < countOf(kS16); i++)
        {
            EXPECT_EQ(s16p[i], kS16[i]) << "C0_SINT16 index " << i;
        }

        const int32_t *s32p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C0_SINT32, &s32p), 1);
        for (uint32_t i = 0; i < countOf(kS32); i++)
        {
            EXPECT_EQ(s32p[i], kS32[i]) << "C0_SINT32 index " << i;
        }

        s8p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C16_SINT8, &count, &s8p), 1);
        ASSERT_NE(s8p, nullptr);
        for (uint16_t i = 0; i < count; i++)
        {
            EXPECT_EQ(s8p[i], kS8[i]) << "C16_SINT8 index " << i;
        }

        s16p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C16_SINT16, &count, &s16p), 1);
        ASSERT_NE(s16p, nullptr);
        for (uint16_t i = 0; i < count; i++)
        {
            EXPECT_EQ(s16p[i], kS16[i]) << "C16_SINT16 index " << i;
        }

        s32p = nullptr;
        ASSERT_EQ(TIFFGetField(t, C16_SINT32, &count, &s32p), 1);
        ASSERT_NE(s32p, nullptr);
        for (uint16_t i = 0; i < count; i++)
        {
            EXPECT_EQ(s32p[i], kS32[i]) << "C16_SINT32 index " << i;
        }

        if (isBigTiff)
        {
            ASSERT_EQ(TIFFGetField(t, SINT64, &s64l), 1);
            EXPECT_EQ(s64l, kS64[0]);

            const int64_t *s64p = nullptr;
            ASSERT_EQ(TIFFGetField(t, C0_SINT64, &s64p), 1);
            for (uint32_t i = 0; i < countOf(kS64); i++)
            {
                EXPECT_EQ(s64p[i], kS64[i]) << "C0_SINT64 index " << i;
            }

            s64p = nullptr;
            ASSERT_EQ(TIFFGetField(t, C16_SINT64, &count, &s64p), 1);
            ASSERT_NE(s64p, nullptr);
            for (uint16_t i = 0; i < count; i++)
            {
                EXPECT_EQ(s64p[i], kS64[i]) << "C16_SINT64 index " << i;
            }

            s64p = nullptr;
            ASSERT_EQ(TIFFGetField(t, C32_SINT64, &count32, &s64p), 1);
            ASSERT_NE(s64p, nullptr);
            for (uint32_t i = 0; i < count32; i++)
            {
                EXPECT_EQ(s64p[i], kS64[i]) << "C32_SINT64 index " << i;
            }
        }

        /* IFD8 and LONG8 values. */
        readCheckSingleU64(t, IFD8_Max32, "IFD8_Max32", UINT32_MAX, false,
                           isBigTiff);
        readCheckSingleU64(t, IFD8_Max32_u32, "IFD8_Max32_u32", UINT32_MAX,
                           false, isBigTiff);
        readCheckSingleU64(t, IFD8_Max64, "IFD8_Max64", kU64MaxIfdTest, true,
                           isBigTiff);
        readCheckSingleU64(t, UINT64_Max32, "UINT64_Max32", UINT32_MAX, false,
                           isBigTiff);
        readCheckSingleU64(t, UINT64_Max32_u32, "UINT64_Max32_u32", UINT32_MAX,
                           false, isBigTiff);
        readCheckSingleU64(t, UINT64_Max64, "UINT64_Max64", kU64MaxIfdTest,
                           true, isBigTiff);

        readCheckU64Array(t, C0_IFD8_Max32, "C0_IFD8_Max32", Count::Fixed,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C0_IFD8_Max64, "C0_IFD8_Max64", Count::Fixed, kU64,
                          countOf(kU64), true, isBigTiff);
        readCheckU64Array(t, C16_IFD8_Max32, "C16_IFD8_Max32", Count::U16,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C16_IFD8_Max64, "C16_IFD8_Max64", Count::U16, kU64,
                          countOf(kU64), true, isBigTiff);
        readCheckU64Array(t, C32_IFD8_Max32, "C32_IFD8_Max32", Count::U32,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C32_IFD8_Max64, "C32_IFD8_Max64", Count::U32, kU64,
                          countOf(kU64), true, isBigTiff);

        readCheckU64Array(t, C0_UINT64_Max32, "C0_UINT64_Max32", Count::Fixed,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C0_UINT64_Max64, "C0_UINT64_Max64", Count::Fixed,
                          kU64, countOf(kU64), true, isBigTiff);
        readCheckU64Array(t, C16_UINT64_Max32, "C16_UINT64_Max32", Count::U16,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C16_UINT64_Max64, "C16_UINT64_Max64", Count::U16,
                          kU64, countOf(kU64), true, isBigTiff);
        readCheckU64Array(t, C32_UINT64_Max32, "C32_UINT64_Max32", Count::U32,
                          kU64_32, countOf(kU64_32), false, isBigTiff);
        readCheckU64Array(t, C32_UINT64_Max64, "C32_UINT64_Max64", Count::U32,
                          kU64, countOf(kU64), true, isBigTiff);
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(SignedTags, ClassicRoundTrip)
{
    ExtenderGuard guard(signedTagsExtender, &g_signedParent);
    ASSERT_NO_FATAL_FAILURE(writeTestTiff(false));
    ASSERT_NO_FATAL_FAILURE(readTestTiff(false, false));
    ASSERT_NO_FATAL_FAILURE(readTestTiff(false, true));
}

TEST_F(SignedTags, BigTiffRoundTrip)
{
    ExtenderGuard guard(signedTagsExtender, &g_signedParent);
    ASSERT_NO_FATAL_FAILURE(writeTestTiff(true));
    ASSERT_NO_FATAL_FAILURE(readTestTiff(true, false));
    ASSERT_NO_FATAL_FAILURE(readTestTiff(true, true));
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(SignedTags, IgnoredTagsAreNotRead)
{
    /* LibTIFF can be prevented from reading unknown tags present in the
     * file as anonymous tags by defining them with field_bit =
     * FIELD_IGNORE (issue #532). */
    ExtenderGuard guard(signedTagsExtender, &g_signedParent);
    ASSERT_NO_FATAL_FAILURE(writeTestTiff(false));

    std::vector<TIFFFieldInfo> copy(kSignedFieldInfo,
                                    kSignedFieldInfo + kNSignedFieldInfo);
    /* a.) Just set field_bit to FIELD_IGNORE. */
    copy[2].field_bit = SIGNED_FIELD_IGNORE;
    /* b.) Usecase with all field array infos zero but the tag value. */
    const ttag_t tag = copy[4].field_tag;
    std::memset(&copy[4], 0, sizeof(copy[4]));
    copy[4].field_tag = tag;
    g_signedFields = copy.data();

    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    /* The copy must not be needed once the file is open. */
    copy.clear();
    copy.shrink_to_fit();
    g_signedFields = kSignedFieldInfo;
    ASSERT_NE(tif, nullptr);

    int8_t s8l = 0;
    int16_t s16l = 0;
    int32_t s32l = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), SINT8, &s8l), 1);
    EXPECT_EQ(s8l, kS8[0]);
    ASSERT_EQ(TIFFGetField(tif.get(), SINT16, &s16l), 1);
    EXPECT_EQ(s16l, kS16[0]);

    /* The two ignored tags must not be present. */
    EXPECT_EQ(TIFFGetField(tif.get(), kSignedFieldInfo[2].field_tag, &s32l), 0)
        << "tag set to be ignored was read from the file";
    EXPECT_EQ(TIFFGetField(tif.get(), kSignedFieldInfo[4].field_tag, &s32l), 0)
        << "tag set to be ignored was read from the file";
}

/* ------------------------------------------------------------------ */
/* TIFF_IFD custom and anonymous tags (#995)                           */
/* ------------------------------------------------------------------ */

/*
 * Custom and anonymous fields of file type TIFF_IFD have 64-bit
 * (TIFF_SETGET_IFD8 / C*_IFD8) storage, so TIFFFieldSetGetSize() is 8.  The
 * setter and getter take uint64_t values and pointers to them, like
 * TIFF_IFD8, and the printer and writer read the 64-bit storage.  Values are
 * written with the IFD file type; only in BigTIFF are values above
 * UINT32_MAX allowed, and they are then written as IFD8.
 */
constexpr uint32_t kIfdTag = 65210;
constexpr uint32_t kIfdArrayTag = 65211;
constexpr uint32_t kAnonIfdTag = 65212;

const TIFFFieldInfo kIfdFields[] = {
    {kIfdTag, 1, 1, TIFF_IFD, FIELD_CUSTOM, 1, 0, "UnitTestIfd"},
    {kIfdArrayTag, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_IFD, FIELD_CUSTOM, 1, 1,
     "UnitTestIfdArray"},
};

void ifdExtender(TIFF *tif) { TIFFMergeFieldInfo(tif, kIfdFields, 2); }

/*
 * Closes a FILE.  A function object rather than decltype(&std::fclose):
 * taking the address of a standard library function is unspecified, and
 * GCC drops glibc's attributes on fclose with -Wignored-attributes.
 */
struct FileCloser
{
    void operator()(FILE *fp) const { std::fclose(fp); }
};

/* Print the current directory and return the text. */
std::string printDirectory(TIFF *tif)
{
    std::string out;
    std::unique_ptr<FILE, FileCloser> fp(std::tmpfile());
    if (!fp)
    {
        ADD_FAILURE() << "tmpfile() failed";
        return out;
    }
    TIFFPrintDirectory(tif, fp.get(), 0);
    std::fflush(fp.get());
    std::rewind(fp.get());
    char buf[512];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), fp.get())) > 0)
    {
        out.append(buf, n);
    }
    return out;
}

struct IfdFormat
{
    const char *name;
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

class IfdTags : public ::testing::TestWithParam<IfdFormat>
{
  protected:
    bool isBig() const
    {
        return GetParam().variant == RawTiff::Variant::bigtiff;
    }

    const char *writeMode() const
    {
        const bool be = GetParam().order == RawTiff::ByteOrder::big;
        if (isBig())
        {
            return be ? "w8b" : "w8l";
        }
        return be ? "wb" : "wl";
    }

    /* Encode values of the given byte width in the file byte order. */
    std::vector<uint8_t> encode(size_t width,
                                std::initializer_list<uint64_t> values) const
    {
        std::vector<uint8_t> out;
        const bool be = GetParam().order == RawTiff::ByteOrder::big;
        for (uint64_t value : values)
        {
            for (size_t i = 0; i < width; i++)
            {
                const size_t shift = 8 * (be ? width - 1 - i : i);
                out.push_back(static_cast<uint8_t>(value >> shift));
            }
        }
        return out;
    }

    /* A 1x1 8-bit image with an unknown tag of type IFD holding
     * 0x08, 0x10 and 0x18. */
    void writeAnonymousIfdFile()
    {
        RawTiff raw(GetParam().order, GetParam().variant);
        const uint8_t pixel = 0x7F;
        const uint64_t data = raw.addData(&pixel, 1);
        raw.addIfd({
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {1}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            raw.entryShort(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
            raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {1}),
            RawTiff::entryRaw(static_cast<uint16_t>(kAnonIfdTag), TIFF_IFD, 3,
                              encode(4, {0x08, 0x10, 0x18})),
        });
        mem_.data() = raw.bytes();
    }

    /* Expect the anonymous kAnonIfdTag to hold 0x08, 0x10, 0x18 as type
     * IFD. */
    void expectAnonymousIfdValues(TIFF *tif)
    {
        const TIFFField *fip = TIFFFindField(tif, kAnonIfdTag, TIFF_ANY);
        ASSERT_NE(fip, nullptr);
        EXPECT_NE(TIFFFieldIsAnonymous(fip), 0);
        EXPECT_EQ(TIFFFieldDataType(fip), TIFF_IFD);
        EXPECT_EQ(TIFFFieldSetGetSize(fip), 8);
        uint32_t count = 0;
        const uint64_t *values = nullptr;
        ASSERT_EQ(TIFFGetField(tif, kAnonIfdTag, &count, &values), 1);
        ASSERT_EQ(count, 3u);
        ASSERT_NE(values, nullptr);
        EXPECT_EQ(values[0], 0x08u);
        EXPECT_EQ(values[1], 0x10u);
        EXPECT_EQ(values[2], 0x18u);
    }

    /* Write a 1x1 image with the registered TIFF_IFD tags set to the
     * given values. */
    void writeRegisteredIfdFile(uint64_t scalar,
                                const std::vector<uint64_t> &array)
    {
        TiffPtr tif = adopt(mem_.open(writeMode(), cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kIfdFields, 2), 0);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), kIfdTag, scalar), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), kIfdArrayTag,
                               static_cast<uint32_t>(array.size()),
                               array.data()),
                  1);
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

/* The printer shows the 64-bit values of an unknown IFD tag read from a
 * file (it used to index the storage as uint32_t: "0x8,0x0,0x10"). */
TEST_P(IfdTags, AnonymousTagIsPrintedWithItsValues)
{
    ASSERT_NO_FATAL_FAILURE(writeAnonymousIfdFile());
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectAnonymousIfdValues(tif.get()));
    const std::string text = printDirectory(tif.get());
    EXPECT_NE(text.find(": 0x8,0x10,0x18\n"), std::string::npos) << text;
    EXPECT_TRUE(cap_.errors().empty());
}

/* Rewriting the directory keeps the values and the IFD type of an unknown
 * IFD tag (it used to write the 64-bit storage as uint32_t: <8 0 16>). */
TEST_P(IfdTags, AnonymousTagSurvivesDirectoryRewrite)
{
    ASSERT_NO_FATAL_FAILURE(writeAnonymousIfdFile());
    {
        TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SOFTWARE, "rewrite"), 1);
        ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
    }
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectAnonymousIfdValues(tif.get()));
    EXPECT_TRUE(cap_.errors().empty());
}

/* A registered scalar TIFF_IFD tag takes and returns a uint64_t (the
 * setter used to read a uint32_t and copy 8 bytes from it). */
TEST_P(IfdTags, RegisteredTagsSetGetPrintAndRoundTrip)
{
    const std::vector<uint64_t> array = {0x08, 0x10, 0x18};
    {
        TiffPtr tif = adopt(mem_.open(writeMode(), cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kIfdFields, 2), 0);
        const TIFFField *fip = TIFFFindField(tif.get(), kIfdTag, TIFF_ANY);
        ASSERT_NE(fip, nullptr);
        EXPECT_EQ(TIFFFieldSetGetSize(fip), 8);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get()));
        ASSERT_EQ(TIFFSetField(tif.get(), kIfdTag, uint64_t{0x12345678}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), kIfdArrayTag,
                               static_cast<uint32_t>(array.size()),
                               array.data()),
                  1);

        uint64_t scalar = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), kIfdTag, &scalar), 1);
        EXPECT_EQ(scalar, 0x12345678u);

        const std::string text = printDirectory(tif.get());
        EXPECT_NE(text.find("  UnitTestIfd: 0x12345678\n"), std::string::npos)
            << text;
        EXPECT_NE(text.find("  UnitTestIfdArray: 0x8,0x10,0x18\n"),
                  std::string::npos)
            << text;
        ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get()));
    }
    EXPECT_TRUE(cap_.errors().empty());

    {
        ExtenderGuard guard(&ifdExtender, nullptr);
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        uint64_t scalar = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), kIfdTag, &scalar), 1);
        EXPECT_EQ(scalar, 0x12345678u);
        uint32_t count = 0;
        const uint64_t *values = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), kIfdArrayTag, &count, &values), 1);
        ASSERT_EQ(count, 3u);
        EXPECT_EQ(values[0], 0x08u);
        EXPECT_EQ(values[1], 0x10u);
        EXPECT_EQ(values[2], 0x18u);
    }

    /* Without the definitions, the on-disk type is visible: IFD in both
     * ClassicTIFF and BigTIFF. */
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    const TIFFField *fip = TIFFFindField(tif.get(), kIfdTag, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_IFD);
    fip = TIFFFindField(tif.get(), kIfdArrayTag, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_IFD);
    EXPECT_TRUE(cap_.errors().empty());
}

/* Values above UINT32_MAX cannot be stored in ClassicTIFF and are
 * rejected by the setter, as for TIFF_IFD8; BigTIFF writes them as IFD8. */
TEST_P(IfdTags, LargeValuesNeedBigTiff)
{
    const uint64_t big = 0x123456789ull;
    const std::vector<uint64_t> array = {0x08, big};
    if (!isBig())
    {
        TiffPtr tif = adopt(mem_.open(writeMode(), cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kIfdFields, 2), 0);
        EXPECT_EQ(TIFFSetField(tif.get(), kIfdTag, big), 0);
        EXPECT_TRUE(cap_.errorsContain("ClassicTIFF"));
        EXPECT_EQ(TIFFSetField(tif.get(), kIfdArrayTag,
                               static_cast<uint32_t>(array.size()),
                               array.data()),
                  0);
        uint64_t scalar = 0;
        EXPECT_EQ(TIFFGetField(tif.get(), kIfdTag, &scalar), 0);
        return;
    }

    ASSERT_NO_FATAL_FAILURE(writeRegisteredIfdFile(big, array));
    EXPECT_TRUE(cap_.errors().empty());

    {
        ExtenderGuard guard(&ifdExtender, nullptr);
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        uint64_t scalar = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), kIfdTag, &scalar), 1);
        EXPECT_EQ(scalar, big);
        uint32_t count = 0;
        const uint64_t *values = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), kIfdArrayTag, &count, &values), 1);
        ASSERT_EQ(count, 2u);
        EXPECT_EQ(values[0], 0x08u);
        EXPECT_EQ(values[1], big);
    }

    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    const TIFFField *fip = TIFFFindField(tif.get(), kIfdTag, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_IFD8);
    EXPECT_TRUE(cap_.errors().empty());
}

const IfdFormat kIfdFormats[] = {
    {"ClassicLE", RawTiff::ByteOrder::little, RawTiff::Variant::classic},
    {"ClassicBE", RawTiff::ByteOrder::big, RawTiff::Variant::classic},
    {"BigTiffLE", RawTiff::ByteOrder::little, RawTiff::Variant::bigtiff},
    {"BigTiffBE", RawTiff::ByteOrder::big, RawTiff::Variant::bigtiff},
};

INSTANTIATE_TEST_SUITE_P(Formats, IfdTags, ::testing::ValuesIn(kIfdFormats),
                         [](const ::testing::TestParamInfo<IfdFormat> &info)
                         { return std::string(info.param.name); });

} // namespace
