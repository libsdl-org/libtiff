/*
 * Black-box tests of the IFD entry type-coercion matrix in tif_dirread.c,
 * through the public API.
 *
 * TIFF directory entries carry a wire type (SHORT, LONG, RATIONAL, ...)
 * which need not be the type the specification prescribes for the tag.
 * The reader coerces a wide set of wire types into each target
 * (TIFFReadDirEntryByte/Short/Long/Long8/Float/Double and the array
 * variants), with range checks on narrowing and sign-crossing
 * conversions.  These tests hand-assemble files with RawTiff whose
 * entries carry each plausible wire type, and pin what TIFFGetField
 * returns, which entries are fatal to the open, which are ignored, and
 * the diagnostics reported.  The same coercions are exercised in all
 * four file formats (ClassicTIFF and BigTIFF, both byte orders), so
 * byte-swapped reads are covered.
 *
 * The tests characterise the current behaviour; surprising behaviour is
 * pinned with a "Surprise:" comment rather than silently encoded.
 */

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

namespace
{

constexpr uint32_t kWidth = 4;
constexpr uint32_t kLength = 2;
const uint8_t kPixels[kWidth * kLength] = {1, 2, 3, 4, 5, 6, 7, 8};

struct Format
{
    const char *name;
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

constexpr Format kClassicLE{"ClassicLE", RawTiff::ByteOrder::little,
                            RawTiff::Variant::classic};
constexpr Format kBigTiffLE{"BigTiffLE", RawTiff::ByteOrder::little,
                            RawTiff::Variant::bigtiff};

bool isBigEndian(const Format &format)
{
    return format.order == RawTiff::ByteOrder::big;
}

// Encode integers of the given byte width in the file byte order, for
// RawTiff::entryRaw() payloads of wire types RawTiff has no maker for.
std::vector<uint8_t> encodeInts(const Format &format, size_t width,
                                std::initializer_list<uint64_t> values)
{
    std::vector<uint8_t> out;
    for (uint64_t value : values)
    {
        for (size_t i = 0; i < width; i++)
        {
            const size_t shift = 8 * (isBigEndian(format) ? width - 1 - i : i);
            out.push_back(static_cast<uint8_t>(value >> shift));
        }
    }
    return out;
}

std::vector<uint8_t> encodeFloat(const Format &format, float value)
{
    return encodeInts(format, 4, {std::bit_cast<uint32_t>(value)});
}

std::vector<uint8_t> encodeDouble(const Format &format, double value)
{
    return encodeInts(format, 8, {std::bit_cast<uint64_t>(value)});
}

// The IFD entries of a minimal greyscale single-strip image.
std::vector<RawTiff::Entry> baseEntries(RawTiff &raw, uint64_t strip)
{
    return {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {sizeof(kPixels)}),
    };
}

// Replace the base entry with the same tag, or add a new entry.
void replaceEntry(std::vector<RawTiff::Entry> &entries, RawTiff::Entry entry)
{
    for (RawTiff::Entry &old : entries)
    {
        if (old.tag == entry.tag)
        {
            old = std::move(entry);
            return;
        }
    }
    entries.push_back(std::move(entry));
}

// Build the minimal image with `mutate` applied to its entry list.
template <typename Mutate>
std::vector<uint8_t> minimalFile(const Format &format, Mutate mutate)
{
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    mutate(raw, entries);
    raw.addIfd(std::move(entries));
    return raw.bytes();
}

std::vector<uint8_t> minimalFileWith(const Format &format, RawTiff::Entry entry)
{
    return minimalFile(format,
                       [&entry](RawTiff &, std::vector<RawTiff::Entry> &e)
                       { replaceEntry(e, std::move(entry)); });
}

class DirReadTypesFormat : public ::testing::TestWithParam<Format>
{
};

INSTANTIATE_TEST_SUITE_P(
    Formats, DirReadTypesFormat,
    ::testing::Values(kClassicLE,
                      Format{"ClassicBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::classic},
                      kBigTiffLE,
                      Format{"BigTiffBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::bigtiff}),
    [](const ::testing::TestParamInfo<Format> &info)
    { return std::string(info.param.name); });

} // namespace

/*
 * ImageWidth is a UINT32 target (the specification says SHORT or LONG).
 * Every integer wire type that can hold a non-negative value in range
 * coerces silently, in both byte orders and both file variants.
 */
TEST_P(DirReadTypesFormat, ImageWidthCoercesFromIntegerWireTypes)
{
    const Format &format = GetParam();

    struct Wire
    {
        const char *name;
        RawTiff::Entry entry;
    };
    RawTiff probe(format.order, format.variant); /* for the entry makers */
    const std::vector<Wire> wires = {
        {"SHORT", probe.entryShort(TIFFTAG_IMAGEWIDTH, {kWidth})},
        {"LONG", probe.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth})},
        {"BYTE", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_BYTE, 1,
                                   {uint8_t{kWidth}})},
        {"SBYTE", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_SBYTE, 1,
                                    {uint8_t{kWidth}})},
        {"SSHORT", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_SSHORT, 1,
                                     encodeInts(format, 2, {kWidth}))},
        {"SLONG", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_SLONG, 1,
                                    encodeInts(format, 4, {kWidth}))},
        /* LONG8/SLONG8 are BigTIFF types, but ClassicTIFF readers
         * accept them too (out of line, 8 bytes). */
        {"LONG8", probe.entryLong8(TIFFTAG_IMAGEWIDTH, {kWidth})},
        {"SLONG8", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_SLONG8, 1,
                                     encodeInts(format, 8, {kWidth}))},
        /* Surprise: the IFD wire type (13) is accepted for a UINT32
         * target exactly as if it were LONG, with no diagnostic;
         * TIFFReadDirEntryLong treats TIFF_LONG and TIFF_IFD alike. */
        {"IFD", RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_IFD, 1,
                                  encodeInts(format, 4, {kWidth}))},
    };

    for (const Wire &wire : wires)
    {
        SCOPED_TRACE(wire.name);
        MemoryTiff mem;
        mem.data() = minimalFileWith(format, wire.entry);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint32_t width = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
        EXPECT_EQ(width, kWidth);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(tif);
    }
}

/*
 * ImageWidth is fetched without recovery: an incoercible wire type is
 * an error and the whole open fails.
 */
TEST_P(DirReadTypesFormat, ImageWidthRationalWireTypeFailsTheOpen)
{
    const Format &format = GetParam();
    RawTiff probe(format.order, format.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format, probe.entryRational(TIFFTAG_IMAGEWIDTH, kWidth, 1));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFetchNormalTag",
                       {"Incompatible type", "ImageWidth"}));
}

/* SLONG -1 fails the range check into the unsigned target, fatally. */
TEST_P(DirReadTypesFormat, ImageWidthNegativeSlongFailsTheOpen)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format, RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_SLONG, 1,
                                  encodeInts(format, 4, {0xFFFFFFFFu})));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFetchNormalTag",
                       {"Incorrect value", "ImageWidth"}));
}

/*
 * Photometric is a UINT16 target fetched with recovery: a LONG value of
 * 65535 fits exactly and coerces; 65536 fails the range check and the
 * tag is ignored with a warning, leaving the field unset.
 */
TEST_P(DirReadTypesFormat, PhotometricLongAtUint16BoundaryCoercesOrIgnores)
{
    const Format &format = GetParam();
    {
        SCOPED_TRACE("65535 fits");
        MemoryTiff mem;
        mem.data() = minimalFileWith(
            format, RawTiff::entryRaw(TIFFTAG_PHOTOMETRIC, TIFF_LONG, 1,
                                      encodeInts(format, 4, {65535})));
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint16_t photometric = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric), 1);
        EXPECT_EQ(photometric, 65535);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(tif);
    }
    {
        SCOPED_TRACE("65536 out of range");
        MemoryTiff mem;
        mem.data() = minimalFileWith(
            format, RawTiff::entryRaw(TIFFTAG_PHOTOMETRIC, TIFF_LONG, 1,
                                      encodeInts(format, 4, {65536})));
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint16_t photometric = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric), 0);
        EXPECT_TRUE(capture.errors().empty());
        ASSERT_EQ(capture.warnings().size(), 1u);
        EXPECT_TRUE(isDiag(
            capture.warnings()[0], "TIFFFetchNormalTag",
            {"Incorrect value", "PhotometricInterpretation", "ignored"}));
        TIFFClose(tif);
    }
}

/*
 * XResolution is a float target whose specified wire type is RATIONAL;
 * the reader also accepts SRATIONAL, FLOAT, DOUBLE and every integer
 * wire type.
 */
TEST_P(DirReadTypesFormat, XResolutionCoercesFromNumericWireTypes)
{
    const Format &format = GetParam();
    RawTiff probe(format.order, format.variant);

    struct Wire
    {
        const char *name;
        RawTiff::Entry entry;
        float expected;
    };
    const std::vector<Wire> wires = {
        {"RATIONAL", probe.entryRational(TIFFTAG_XRESOLUTION, 300, 2), 150.0f},
        {"SRATIONAL",
         RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_SRATIONAL, 1,
                           encodeInts(format, 4, {300, 2})),
         150.0f},
        /* Both terms of an SRATIONAL are signed (issue #1026); read
         * through the scalar TIFFReadDirEntryCheckedSrational. */
        {"SRATIONAL negative numerator and denominator",
         RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_SRATIONAL, 1,
                           encodeInts(format, 4,
                                      {static_cast<uint32_t>(-300),
                                       static_cast<uint32_t>(-2)})),
         150.0f},
        {"FLOAT",
         RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_FLOAT, 1,
                           encodeFloat(format, 72.5f)),
         72.5f},
        {"DOUBLE",
         RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_DOUBLE, 1,
                           encodeDouble(format, 72.5)),
         72.5f},
        {"LONG", probe.entryLong(TIFFTAG_XRESOLUTION, {72}), 72.0f},
        {"SHORT", probe.entryShort(TIFFTAG_XRESOLUTION, {72}), 72.0f},
    };

    for (const Wire &wire : wires)
    {
        SCOPED_TRACE(wire.name);
        MemoryTiff mem;
        mem.data() = minimalFileWith(format, wire.entry);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        float xres = 0.0f;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
        EXPECT_EQ(xres, wire.expected);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(tif);
    }
}

/* ASCII does not coerce to a float target: the tag is ignored. */
TEST_P(DirReadTypesFormat, XResolutionAsciiWireTypeIsIgnoredWithWarning)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format, RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_ASCII, 1, {'7'}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    float xres = 0.0f;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 0);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFFetchNormalTag",
                       {"Incompatible type", "XResolution", "ignored"}));
    TIFFClose(tif);
}

/* PageNumber (two UINT16s) accepts a LONG pair, per-element checked. */
TEST_P(DirReadTypesFormat, PageNumberCoercesFromLongPair)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format, RawTiff::entryRaw(TIFFTAG_PAGENUMBER, TIFF_LONG, 2,
                                  encodeInts(format, 4, {3, 7})));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t page = 0;
    uint16_t total = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &total), 1);
    EXPECT_EQ(page, 3);
    EXPECT_EQ(total, 7);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/*
 * SMinSampleValue is a double target declared TIFF_ANY: integer,
 * rational and floating-point wire types all coerce.
 */
TEST_P(DirReadTypesFormat, SMinSampleValueCoercesFromNumericWireTypes)
{
    const Format &format = GetParam();
    RawTiff probe(format.order, format.variant);

    struct Wire
    {
        const char *name;
        RawTiff::Entry entry;
        double expected;
    };
    const std::vector<Wire> wires = {
        {"SHORT", probe.entryShort(TIFFTAG_SMINSAMPLEVALUE, {3}), 3.0},
        {"RATIONAL", probe.entryRational(TIFFTAG_SMINSAMPLEVALUE, 7, 2), 3.5},
        {"SRATIONAL negative numerator",
         RawTiff::entryRaw(
             TIFFTAG_SMINSAMPLEVALUE, TIFF_SRATIONAL, 1,
             encodeInts(format, 4, {static_cast<uint32_t>(-7), uint32_t{2}})),
         -3.5},
        /* SRATIONAL is two SLONGs: the denominator is signed too
         * (issue #1026; it was read as unsigned, giving -300/4294967294).
         * SMinSampleValue is read through TIFFReadDirEntryDoubleArray. */
        {"SRATIONAL negative numerator and denominator",
         RawTiff::entryRaw(TIFFTAG_SMINSAMPLEVALUE, TIFF_SRATIONAL, 1,
                           encodeInts(format, 4,
                                      {static_cast<uint32_t>(-300),
                                       static_cast<uint32_t>(-2)})),
         150.0},
        {"SRATIONAL negative denominator only",
         RawTiff::entryRaw(
             TIFFTAG_SMINSAMPLEVALUE, TIFF_SRATIONAL, 1,
             encodeInts(format, 4, {uint32_t{7}, static_cast<uint32_t>(-2)})),
         -3.5},
        {"FLOAT",
         RawTiff::entryRaw(TIFFTAG_SMINSAMPLEVALUE, TIFF_FLOAT, 1,
                           encodeFloat(format, 1.25f)),
         1.25},
        {"DOUBLE",
         RawTiff::entryRaw(TIFFTAG_SMINSAMPLEVALUE, TIFF_DOUBLE, 1,
                           encodeDouble(format, 1.25)),
         1.25},
    };

    for (const Wire &wire : wires)
    {
        SCOPED_TRACE(wire.name);
        MemoryTiff mem;
        mem.data() = minimalFileWith(format, wire.entry);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        double value = 0.0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &value), 1);
        EXPECT_EQ(value, wire.expected);
        EXPECT_TRUE(capture.errors().empty());
        EXPECT_TRUE(capture.warnings().empty());
        TIFFClose(tif);
    }
}

/*
 * An unknown SRATIONAL tag is read through TIFFReadDirEntryFloatArray;
 * both terms of each value are signed (issue #1026).
 */
TEST_P(DirReadTypesFormat, UnknownSrationalArrayHasSignedDenominators)
{
    const Format &format = GetParam();
    constexpr uint32_t kTag = 65000;
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format,
        RawTiff::entryRaw(
            kTag, TIFF_SRATIONAL, 3,
            encodeInts(format, 4,
                       {static_cast<uint32_t>(-300), static_cast<uint32_t>(-2),
                        uint32_t{7}, static_cast<uint32_t>(-2), uint32_t{5},
                        uint32_t{2}})));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint32_t count = 0;
    const float *values = nullptr;
    ASSERT_EQ(TIFFGetField(tif, kTag, &count, &values), 1);
    ASSERT_EQ(count, 3u);
    ASSERT_NE(values, nullptr);
    EXPECT_EQ(values[0], 150.0f);
    EXPECT_EQ(values[1], -3.5f);
    EXPECT_EQ(values[2], 2.5f);
    EXPECT_TRUE(capture.errors().empty());
    TIFFClose(tif);
}

/*
 * Surprise: SMinSampleValue is optional, yet an incoercible wire type
 * on it is fatal to the open (it is fetched without recovery in
 * TIFFReadDirectory), unlike other optional tags such as XResolution
 * whose bad entries are merely ignored.
 */
TEST_P(DirReadTypesFormat, SMinSampleValueAsciiWireTypeFailsTheOpen)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    mem.data() =
        minimalFileWith(format, RawTiff::entryRaw(TIFFTAG_SMINSAMPLEVALUE,
                                                  TIFF_ASCII, 1, {'A'}));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFReadDirectory",
                       {"Incompatible type", "SMinSampleValue"}));
}

/* BitsPerSample (per-sample UINT16) accepts a LONG wire type. */
TEST_P(DirReadTypesFormat, BitsPerSampleCoercesFromLongWireType)
{
    const Format &format = GetParam();
    RawTiff probe(format.order, format.variant);
    MemoryTiff mem;
    /* The value 8 keeps the strip byte count consistent, so that only
     * the wire type is unusual. */
    mem.data() =
        minimalFileWith(format, probe.entryLong(TIFFTAG_BITSPERSAMPLE, {8}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t bits = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bits), 1);
    EXPECT_EQ(bits, 8);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/*
 * Surprise: an ASCII target accepts the SHORT wire type (and every
 * other integer type up to SLONG8): each integer in 0..255 becomes one
 * character.  The specification gives ImageDescription type ASCII only.
 */
TEST_P(DirReadTypesFormat, ImageDescriptionCoercesFromShortWireType)
{
    const Format &format = GetParam();
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        format, RawTiff::entryRaw(TIFFTAG_IMAGEDESCRIPTION, TIFF_SHORT, 3,
                                  encodeInts(format, 2, {'H', 'i', 0})));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "Hi");
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/* Count 0 on a required UINT32 tag is fatal. */
TEST(DirReadTypes, ImageWidthCountZeroFailsTheOpen)
{
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_LONG, 0, {}));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFetchNormalTag",
                       {"Incorrect count", "ImageWidth"}));
}

/* Count 2 where 1 is expected on a required UINT32 tag is fatal too. */
TEST(DirReadTypes, ImageWidthCountTwoFailsTheOpen)
{
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE,
        RawTiff::entryRaw(TIFFTAG_IMAGEWIDTH, TIFF_LONG, 2,
                          encodeInts(kClassicLE, 4, {kWidth, kWidth})));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFetchNormalTag",
                       {"Incorrect count", "ImageWidth"}));
}

/* Count 0 on an optional UINT16 tag is ignored with a warning. */
TEST(DirReadTypes, PhotometricCountZeroIsIgnoredWithWarning)
{
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, RawTiff::entryRaw(TIFFTAG_PHOTOMETRIC, TIFF_SHORT, 0, {}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t photometric = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric), 0);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(
        isDiag(capture.warnings()[0], "TIFFFetchNormalTag",
               {"Incorrect count", "PhotometricInterpretation", "ignored"}));
    TIFFClose(tif);
}

/* SLONG -1 into an optional UINT16 target is ignored with a warning. */
TEST(DirReadTypes, PhotometricNegativeSlongIsIgnoredWithWarning)
{
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE,
        RawTiff::entryRaw(TIFFTAG_PHOTOMETRIC, TIFF_SLONG, 1,
                          encodeInts(kClassicLE, 4, {0xFFFFFFFFu})));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t photometric = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric), 0);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(
        isDiag(capture.warnings()[0], "TIFFFetchNormalTag",
               {"Incorrect value", "PhotometricInterpretation", "ignored"}));
    TIFFClose(tif);
}

/*
 * Unknown wire type codes on a known tag: the entry is skipped with an
 * "Incompatible type" warning.  Type 13 (IFD) is a known code, but a
 * UINT16 target does not accept it, unlike a UINT32 target (see
 * ImageWidthCoercesFromIntegerWireTypes).
 */
TEST(DirReadTypes, PhotometricUnknownWireTypesAreIgnoredWithWarning)
{
    const uint16_t types[] = {0, TIFF_IFD, 0xFF};
    for (uint16_t type : types)
    {
        SCOPED_TRACE(type);
        MemoryTiff mem;
        mem.data() =
            minimalFileWith(kClassicLE, RawTiff::entryRaw(TIFFTAG_PHOTOMETRIC,
                                                          type, 1, {0, 0}));
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint16_t photometric = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric), 0);
        EXPECT_TRUE(capture.errors().empty());
        ASSERT_EQ(capture.warnings().size(), 1u);
        EXPECT_TRUE(isDiag(
            capture.warnings()[0], "TIFFFetchNormalTag",
            {"Incompatible type", "PhotometricInterpretation", "ignored"}));
        TIFFClose(tif);
    }
}

/* Compression (UINT16, read before the main pass) accepts LONG. */
TEST(DirReadTypes, CompressionCoercesFromLongWireType)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryLong(TIFFTAG_COMPRESSION, {COMPRESSION_NONE}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t compression = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_NONE);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/*
 * An incoercible wire type on Compression is fatal, and is reported by
 * the TIFFReadDirectory module (not TIFFFetchNormalTag: Compression has
 * a dedicated early fetch).
 */
TEST(DirReadTypes, CompressionRationalWireTypeFailsTheOpen)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryRational(TIFFTAG_COMPRESSION, 1, 1));
    ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);
    ASSERT_FALSE(capture.errors().empty());
    EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFReadDirectory",
                       {"Incompatible type", "Compression"}));
}

/*
 * Count 2 where 1 is expected on Compression: the old-spec per-sample
 * compatibility path takes over, warns, and reads the first value.
 */
TEST(DirReadTypes, CompressionCountTwoWarnsAndTakesFirstValue)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryShort(TIFFTAG_COMPRESSION,
                                     {COMPRESSION_NONE, COMPRESSION_NONE}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t compression = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_NONE);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFReadDirEntryPersampleShort",
                       {"Compression", "Ignoring extra entries"}));
    TIFFClose(tif);
}

/*
 * BitsPerSample with count 2 but SamplesPerPixel 1 takes the first
 * value after a warning.  Surprise: the extra value is not even
 * compared with the first, so a file claiming 8 and 9 bits reads as
 * uniformly 8 bits; the values-differ check (ErrPsdif) only runs when
 * the count is less than or equal to SamplesPerPixel.
 */
TEST(DirReadTypes, BitsPerSampleCountTwoWithOneSampleTakesFirstValue)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 9}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    uint16_t bits = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bits), 1);
    EXPECT_EQ(bits, 8);
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFReadDirEntryPersampleShort",
                       {"BitsPerSample", "Ignoring extra entries"}));
    TIFFClose(tif);
}

/*
 * PageNumber requires exactly two values; counts of 1 and 3 are both
 * ignored with a warning rather than padded or truncated.
 */
TEST(DirReadTypes, PageNumberWrongCountIsIgnoredWithWarning)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    const RawTiff::Entry entries[] = {
        probe.entryShort(TIFFTAG_PAGENUMBER, {5}),
        probe.entryShort(TIFFTAG_PAGENUMBER, {5, 6, 7}),
    };
    for (const RawTiff::Entry &entry : entries)
    {
        SCOPED_TRACE(entry.count);
        MemoryTiff mem;
        mem.data() = minimalFileWith(kClassicLE, entry);
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint16_t page = 0;
        uint16_t total = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &total), 0);
        EXPECT_TRUE(capture.errors().empty());
        ASSERT_EQ(capture.warnings().size(), 1u);
        EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFFetchNormalTag",
                           {"incorrect count", "PageNumber", "expected 2"}));
        TIFFClose(tif);
    }
}

/*
 * Surprise: an ASCII tag with count 0 is not ignored; the reader
 * manufactures an empty string for it, warning that the value does not
 * end in a null byte.  TIFFGetField then reports the tag as present.
 */
TEST(DirReadTypes, ImageDescriptionCountZeroReadsEmptyString)
{
    MemoryTiff mem;
    mem.data() =
        minimalFileWith(kClassicLE, RawTiff::entryRaw(TIFFTAG_IMAGEDESCRIPTION,
                                                      TIFF_ASCII, 0, {}));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "");
    EXPECT_TRUE(capture.errors().empty());
    ASSERT_EQ(capture.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFFetchNormalTag",
                       {"ImageDescription", "null byte"}));
    TIFFClose(tif);
}

/* A large count whose data is present in the file reads cleanly. */
TEST(DirReadTypes, ImageDescriptionLargeInFileCountReads)
{
    const std::string description(3000, 'x');
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryAscii(TIFFTAG_IMAGEDESCRIPTION, description));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, description.c_str());
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/*
 * Surprise: a RATIONAL with denominator zero reads as 0.0 with no
 * diagnostic (TIFFReadDirEntryCheckedRational avoids the division by
 * zero and substitutes 0.0 silently), rather than being rejected.
 */
TEST(DirReadTypes, XResolutionZeroDenominatorReadsZero)
{
    RawTiff probe(kClassicLE.order, kClassicLE.variant);
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, probe.entryRational(TIFFTAG_XRESOLUTION, 300, 0));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    float xres = -1.0f;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
    EXPECT_EQ(xres, 0.0f);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

/*
 * A negative XResolution coerces from SRATIONAL, but TIFFSetField then
 * rejects the value during the directory read: the tag ends up unset
 * and an error (not a warning) is reported, yet the open succeeds.
 */
TEST(DirReadTypes, XResolutionNegativeValueIsRejectedWithError)
{
    MemoryTiff mem;
    mem.data() = minimalFileWith(
        kClassicLE, RawTiff::entryRaw(TIFFTAG_XRESOLUTION, TIFF_SRATIONAL, 1,
                                      encodeInts(kClassicLE, 4,
                                                 {static_cast<uint32_t>(-300),
                                                  uint32_t{2}})));
    ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    float xres = 0.0f;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 0);
    EXPECT_TRUE(capture.warnings().empty());
    ASSERT_EQ(capture.errors().size(), 1u);
    EXPECT_TRUE(isDiag(capture.errors()[0], "_TIFFVSetField",
                       {"Bad value", "XResolution"}));
    TIFFClose(tif);
}

/*
 * BigTIFF LONG8 into the UINT32 ImageWidth target: UINT32_MAX fits
 * exactly; one more fails the range check and is fatal.
 */
TEST(DirReadTypes, BigTiffImageWidthLong8AtUint32Boundary)
{
    {
        SCOPED_TRACE("UINT32_MAX fits");
        MemoryTiff mem;
        mem.data() = minimalFile(
            kBigTiffLE,
            [](RawTiff &raw, std::vector<RawTiff::Entry> &entries)
            {
                replaceEntry(entries, raw.entryLong8(TIFFTAG_IMAGEWIDTH,
                                                     {UINT64_C(0xFFFFFFFF)}));
                // Keep the strip size representable in a 32-bit tmsize_t.
                replaceEntry(entries,
                             raw.entryShort(TIFFTAG_BITSPERSAMPLE, {1}));
            });
        ErrorCapture capture;
        TIFF *tif = mem.open("r", capture.options());
        ASSERT_NE(tif, nullptr);
        uint32_t width = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
        EXPECT_EQ(width, 0xFFFFFFFFu);
        EXPECT_TRUE(capture.errors().empty());
        /* The huge width makes the 8-byte strip look too small, so the
         * byte count is re-estimated with a warning; the width itself
         * is accepted. */
        ASSERT_EQ(capture.warnings().size(), 1u);
        EXPECT_TRUE(isDiag(capture.warnings()[0], "TIFFReadDirectory",
                           {"Bogus", "StripByteCounts"}));
        TIFFClose(tif);
    }
    {
        SCOPED_TRACE("UINT32_MAX + 1 is out of range");
        RawTiff probe(kBigTiffLE.order, kBigTiffLE.variant);
        MemoryTiff mem;
        mem.data() = minimalFileWith(
            kBigTiffLE,
            probe.entryLong8(TIFFTAG_IMAGEWIDTH, {UINT64_C(0x100000000)}));
        ErrorCapture capture;
        EXPECT_EQ(mem.open("r", capture.options()), nullptr);
        ASSERT_FALSE(capture.errors().empty());
        EXPECT_TRUE(isDiag(capture.errors()[0], "TIFFFetchNormalTag",
                           {"Incorrect value", "ImageWidth"}));
    }
}
