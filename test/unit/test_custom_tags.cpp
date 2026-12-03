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

} // namespace
