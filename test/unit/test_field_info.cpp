/*
 * Black-box tests for the field information queries (tif_dirinfo.c):
 * TIFFFindField, TIFFFieldWithTag, TIFFFieldWithName, the TIFFField
 * accessors (TIFFFieldTag, TIFFFieldName, TIFFFieldDataType,
 * TIFFFieldPassCount, TIFFFieldReadCount, TIFFFieldWriteCount,
 * TIFFFieldSetGetSize, TIFFFieldSetGetCountSize, TIFFFieldIsAnonymous) and
 * TIFFDataWidth.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 *
 * Not tested, because neither tiffio.h nor the manual pages document the
 * behaviour: the accessors called with a NULL field pointer, and
 * TIFFFieldWithName() with a NULL name.
 */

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

/*
 * An unassigned tag id that sorts between PhotometricInterpretation (262)
 * and StripOffsets (273), so replacing ImageDescription (270) with it keeps
 * the directory in ascending tag order.  Tag 268 is not defined by TIFF 6.0
 * or by libtiff.
 */
constexpr uint32_t kUnknownTag = 268;

/* Another unassigned tag id, never present in any file written here. */
constexpr uint32_t kNeverDefinedTag = 65000;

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

/* Write a single-pixel 8-bit greyscale image with an ImageDescription. */
void writeImage(MemoryTiff &mem)
{
    ErrorCapture capture;
    {
        TiffPtr tif = adopt(mem.open("w", capture.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{1}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{1}), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC,
                               static_cast<uint16_t>(PHOTOMETRIC_MINISBLACK)),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION,
                               "unknown tag payload"),
                  1);
        uint8_t row[1] = {0};
        ASSERT_EQ(TIFFWriteScanline(tif.get(), row, 0, 0), 1);
    }
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/*
 * Write an image, then patch the ImageDescription entry's tag id in the
 * first (classic TIFF) IFD to kUnknownTag, so that reading the file
 * auto-registers an anonymous ASCII field for it.
 */
void writeImageWithUnknownTag(MemoryTiff &mem)
{
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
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

/*
 * Fixture providing an open (write-mode) handle whose field table is the
 * library's built-in set.  No directory content is needed for lookups.
 */
class FieldInfo : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        tif_.reset(mem_.open("w", capture_.options()));
        ASSERT_NE(tif_, nullptr);
    }

    void TearDown() override
    {
        /* Lookups, including failed ones, emit no diagnostics by default. */
        tif_.reset();
        EXPECT_TRUE(capture_.errors().empty());
        EXPECT_TRUE(capture_.warnings().empty());
    }

    TIFF *tif() { return tif_.get(); }

    MemoryTiff mem_;
    ErrorCapture capture_;
    TiffPtr tif_{nullptr, &TIFFClose};
};

/* ===================================================================
 * TIFFFindField
 * =================================================================== */

TEST_F(FieldInfo, FindFieldWithAnyTypeFindsKnownTag)
{
    const TIFFField *fip = TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldTag(fip), uint32_t{TIFFTAG_IMAGEWIDTH});
}

TEST_F(FieldInfo, FindFieldWithMatchingTypeFindsKnownTag)
{
    const TIFFField *any = TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    const TIFFField *typed =
        TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_LONG);
    ASSERT_NE(any, nullptr);
    EXPECT_EQ(typed, any);
}

TEST_F(FieldInfo, FindFieldWithWrongTypeReturnsNull)
{
    /* ImageWidth is defined only as TIFF_LONG. */
    EXPECT_EQ(TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_SHORT), nullptr);
    EXPECT_EQ(TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ASCII), nullptr);
}

/*
 * The last successful lookup is cached; a typed lookup that does not match
 * the cached entry must still fail rather than return the cached field.
 */
TEST_F(FieldInfo, FindFieldWrongTypeAfterSuccessfulLookupReturnsNull)
{
    ASSERT_NE(TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_SHORT), nullptr);
    EXPECT_NE(TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY), nullptr);
}

TEST_F(FieldInfo, FindFieldUnknownTagReturnsNull)
{
    EXPECT_EQ(TIFFFindField(tif(), kNeverDefinedTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif(), kUnknownTag, TIFF_ANY), nullptr);
}

/* TIFFFindField() never warns, even when unknown-tag warnings are enabled. */
TEST(FieldInfoWarnings, FindFieldUnknownTagIsSilentEvenWhenWarningsEnabled)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("w", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kNeverDefinedTag, TIFF_ANY), nullptr);
    EXPECT_TRUE(capture.warnings().empty());
    EXPECT_TRUE(capture.errors().empty());
}

/* ===================================================================
 * TIFFFieldWithTag / TIFFFieldWithName
 * =================================================================== */

TEST_F(FieldInfo, FieldWithTagAgreesWithFindField)
{
    const TIFFField *found = TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(TIFFFieldWithTag(tif(), TIFFTAG_IMAGEWIDTH), found);
}

TEST_F(FieldInfo, FieldWithNameAgreesWithFindField)
{
    const TIFFField *found = TIFFFindField(tif(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(TIFFFieldWithName(tif(), "ImageWidth"), found);
}

TEST_F(FieldInfo, FieldWithNameFindsOtherFields)
{
    const TIFFField *fip = TIFFFieldWithName(tif(), "ImageDescription");
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldTag(fip), uint32_t{TIFFTAG_IMAGEDESCRIPTION});
    EXPECT_EQ(fip, TIFFFieldWithTag(tif(), TIFFTAG_IMAGEDESCRIPTION));
}

/* The name lookup is an exact, case-sensitive match. */
TEST_F(FieldInfo, FieldWithNameIsCaseSensitive)
{
    EXPECT_EQ(TIFFFieldWithName(tif(), "imagewidth"), nullptr);
    EXPECT_EQ(TIFFFieldWithName(tif(), "IMAGEWIDTH"), nullptr);
}

/* With the default options, failed lookups are silent (checked in TearDown). */
TEST_F(FieldInfo, FieldWithTagUnknownReturnsNull)
{
    EXPECT_EQ(TIFFFieldWithTag(tif(), kNeverDefinedTag), nullptr);
}

TEST_F(FieldInfo, FieldWithNameUnknownReturnsNull)
{
    EXPECT_EQ(TIFFFieldWithName(tif(), "NoSuchField"), nullptr);
    EXPECT_EQ(TIFFFieldWithName(tif(), ""), nullptr);
}

/*
 * Unlike TIFFFindField(), TIFFFieldWithTag() and TIFFFieldWithName() warn
 * about an unknown tag when TIFFOpenOptionsSetWarnAboutUnknownTags() is on.
 */
TEST(FieldInfoWarnings, FieldWithTagUnknownWarnsWhenWarningsEnabled)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("w", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFieldWithTag(tif.get(), kNeverDefinedTag), nullptr);
    /* The tag is reported in hexadecimal: 65000 == 0xfde8. */
    EXPECT_TRUE(anyContains(capture.warnings(), "0xfde8"));
    EXPECT_TRUE(capture.errors().empty());
}

TEST(FieldInfoWarnings, FieldWithNameUnknownWarnsWhenWarningsEnabled)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("w", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "NoSuchField"), nullptr);
    EXPECT_TRUE(anyContains(capture.warnings(), "NoSuchField"));
    EXPECT_TRUE(capture.errors().empty());
}

TEST(FieldInfoWarnings, KnownLookupsAreSilentWhenWarningsEnabled)
{
    MemoryTiff mem;
    ErrorCapture capture;
    TIFFOpenOptionsSetWarnAboutUnknownTags(capture.options(), 1);
    TiffPtr tif = adopt(mem.open("w", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_NE(TIFFFieldWithTag(tif.get(), TIFFTAG_IMAGEWIDTH), nullptr);
    EXPECT_NE(TIFFFieldWithName(tif.get(), "ImageWidth"), nullptr);
    EXPECT_TRUE(capture.warnings().empty());
    EXPECT_TRUE(capture.errors().empty());
}

/* ===================================================================
 * Accessors on well-known fields
 * =================================================================== */

TEST_F(FieldInfo, ImageWidthAccessors)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_IMAGEWIDTH);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldTag(fip), 256u);
    EXPECT_STREQ(TIFFFieldName(fip), "ImageWidth");
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_LONG);
    EXPECT_EQ(TIFFFieldPassCount(fip), 0);
    EXPECT_EQ(TIFFFieldReadCount(fip), 1);
    EXPECT_EQ(TIFFFieldWriteCount(fip), 1);
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 4); /* uint32_t */
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 0);
    EXPECT_EQ(TIFFFieldIsAnonymous(fip), 0);
}

TEST_F(FieldInfo, ImageDescriptionAccessors)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_IMAGEDESCRIPTION);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldTag(fip), 270u);
    EXPECT_STREQ(TIFFFieldName(fip), "ImageDescription");
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_ASCII);
    EXPECT_EQ(TIFFFieldReadCount(fip), TIFF_VARIABLE);
    EXPECT_EQ(TIFFFieldWriteCount(fip), TIFF_VARIABLE);
    /*
     * Surprising: the read count is TIFF_VARIABLE, which the
     * TIFFFieldReadCount manual page says implies a uint16_t count argument,
     * yet no count is passed: TIFFSetField/TIFFGetField take just the string
     * pointer, as TIFFFieldPassCount() and TIFFFieldSetGetCountSize() say.
     */
    EXPECT_EQ(TIFFFieldPassCount(fip), 0);
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 0);
    /* Element size of the ASCII storage (char), not the pointer size. */
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 1);
    EXPECT_EQ(TIFFFieldIsAnonymous(fip), 0);
}

/*
 * StripByteCounts is an array tag, but its set/get handling is internal
 * (it is not settable through TIFFSetField), so it reports no pass count and
 * an undefined set/get type.  The brief described it as "counted"; the
 * library does not report a count argument for it.
 */
TEST_F(FieldInfo, StripByteCountsAccessors)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_STRIPBYTECOUNTS);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldTag(fip), 279u);
    EXPECT_STREQ(TIFFFieldName(fip), "StripByteCounts");
    /* Declared as TIFF_LONG8 even for a classic (non-BigTIFF) handle. */
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_LONG8);
    EXPECT_EQ(TIFFFieldReadCount(fip), TIFF_VARIABLE);
    EXPECT_EQ(TIFFFieldWriteCount(fip), TIFF_VARIABLE);
    EXPECT_EQ(TIFFFieldPassCount(fip), 0);
    /* TIFF_SETGET_UNDEFINED reports a size of 1 and no count. */
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 1);
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 0);
    EXPECT_EQ(TIFFFieldIsAnonymous(fip), 0);
}

/* MinSampleValue pins the TIFF_SPP sentinel and a read/write mismatch. */
TEST_F(FieldInfo, MinSampleValueAccessors)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_MINSAMPLEVALUE);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_SHORT);
    EXPECT_EQ(TIFFFieldReadCount(fip), TIFF_SPP);
    EXPECT_EQ(TIFFFieldWriteCount(fip), TIFF_VARIABLE);
    EXPECT_EQ(TIFFFieldPassCount(fip), 0);
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 2); /* uint16_t */
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 0);
}

/*
 * XResolution is TIFF_RATIONAL but set/get as float, so the set/get size is
 * 4 rather than the 8-byte on-disk width (as documented in TIFFFieldQuery).
 */
TEST_F(FieldInfo, XResolutionSetGetSizeIsFloat)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_XRESOLUTION);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_RATIONAL);
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 4);
    EXPECT_EQ(TIFFDataWidth(TIFFFieldDataType(fip)), 8);
}

/* ExtraSamples is a known field that takes a uint16_t count argument. */
TEST_F(FieldInfo, ExtraSamplesPassesUint16Count)
{
    const TIFFField *fip = TIFFFieldWithTag(tif(), TIFFTAG_EXTRASAMPLES);
    ASSERT_NE(fip, nullptr);
    EXPECT_EQ(TIFFFieldPassCount(fip), 1);
    EXPECT_EQ(TIFFFieldReadCount(fip), TIFF_VARIABLE);
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 2); /* uint16_t count */
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 2);      /* uint16_t values */
}

/* ===================================================================
 * TIFFFieldIsAnonymous on an auto-registered field
 * =================================================================== */

TEST(FieldInfoAnonymous, UnknownTagReadFromFileIsAnonymous)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImageWithUnknownTag(mem));
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);

    const TIFFField *fip = TIFFFindField(tif.get(), kUnknownTag, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_NE(TIFFFieldIsAnonymous(fip), 0);
    EXPECT_EQ(TIFFFieldTag(fip), kUnknownTag);
    EXPECT_STREQ(TIFFFieldName(fip), "Tag 268");
    /* The type is taken from the directory entry. */
    EXPECT_EQ(TIFFFieldDataType(fip), TIFF_ASCII);
    /* Anonymous fields always pass a uint32_t count. */
    EXPECT_EQ(TIFFFieldPassCount(fip), 1);
    EXPECT_EQ(TIFFFieldReadCount(fip), TIFF_VARIABLE2);
    EXPECT_EQ(TIFFFieldWriteCount(fip), TIFF_VARIABLE2);
    EXPECT_EQ(TIFFFieldSetGetCountSize(fip), 4);
    EXPECT_EQ(TIFFFieldSetGetSize(fip), 1);

    /* The auto-registered field is reachable by tag and by name. */
    EXPECT_EQ(TIFFFieldWithTag(tif.get(), kUnknownTag), fip);
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "Tag 268"), fip);

    /* Known fields in the same handle remain non-anonymous. */
    const TIFFField *width = TIFFFieldWithTag(tif.get(), TIFFTAG_IMAGEWIDTH);
    ASSERT_NE(width, nullptr);
    EXPECT_EQ(TIFFFieldIsAnonymous(width), 0);

    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/* Without the patch, nothing is registered for the unknown tag id. */
TEST(FieldInfoAnonymous, UnpatchedFileRegistersNoAnonymousField)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeImage(mem));
    ErrorCapture capture;
    TiffPtr tif = adopt(mem.open("r", capture.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), kUnknownTag, TIFF_ANY), nullptr);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
}

/* ===================================================================
 * TIFFDataWidth
 * =================================================================== */

TEST(DataWidth, EveryDataType)
{
    EXPECT_EQ(TIFFDataWidth(TIFF_BYTE), 1);
    EXPECT_EQ(TIFFDataWidth(TIFF_ASCII), 1);
    EXPECT_EQ(TIFFDataWidth(TIFF_SHORT), 2);
    EXPECT_EQ(TIFFDataWidth(TIFF_LONG), 4);
    EXPECT_EQ(TIFFDataWidth(TIFF_RATIONAL), 8);
    EXPECT_EQ(TIFFDataWidth(TIFF_SBYTE), 1);
    EXPECT_EQ(TIFFDataWidth(TIFF_UNDEFINED), 1);
    EXPECT_EQ(TIFFDataWidth(TIFF_SSHORT), 2);
    EXPECT_EQ(TIFFDataWidth(TIFF_SLONG), 4);
    EXPECT_EQ(TIFFDataWidth(TIFF_SRATIONAL), 8);
    EXPECT_EQ(TIFFDataWidth(TIFF_FLOAT), 4);
    EXPECT_EQ(TIFFDataWidth(TIFF_DOUBLE), 8);
    EXPECT_EQ(TIFFDataWidth(TIFF_IFD), 4);
    EXPECT_EQ(TIFFDataWidth(TIFF_LONG8), 8);
    EXPECT_EQ(TIFFDataWidth(TIFF_SLONG8), 8);
    EXPECT_EQ(TIFFDataWidth(TIFF_IFD8), 8);
}

/*
 * Surprising: TIFF_NOTYPE (the TIFF_ANY placeholder) is not in the manual
 * page's list of supported types, which says 0 is returned for an unknown
 * type, but the implementation returns 1 for it.  Pinned as observed; the
 * plan brief expected 0.
 */
TEST(DataWidth, NoTypeReturnsOne) { EXPECT_EQ(TIFFDataWidth(TIFF_NOTYPE), 1); }

/*
 * Documented: 0 is returned for an unknown data type.  The values used lie
 * past TIFF_IFD8 but within the range of the TIFFDataType enumeration
 * (0..31 for enumerators 0..18), so the conversion is well-defined in C++.
 */
TEST(DataWidth, UnknownTypeReturnsZero)
{
    EXPECT_EQ(TIFFDataWidth(static_cast<TIFFDataType>(19)), 0);
    EXPECT_EQ(TIFFDataWidth(static_cast<TIFFDataType>(31)), 0);
}

} // namespace
