/*
 * Unit tests for the RawTiff builder (raw_tiff.h), which hand-assembles
 * TIFF files byte by byte so that tests can construct valid, edge-case
 * or malformed files that the library's writer would refuse to produce.
 */

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

using tifftest::RawTiff;

namespace
{

constexpr uint32_t kWidth = 4;
constexpr uint32_t kLength = 2;
const uint8_t kPixels[kWidth * kLength] = {1, 2, 3, 4, 5, 6, 7, 8};

// Add the IFD of a minimal greyscale single-strip image whose pixel
// data is already in the file at offset `strip`.
uint64_t addMinimalIfd(RawTiff &raw, uint64_t strip,
                       const RawTiff::IfdOptions &opts = {})
{
    return raw.addIfd(
        {
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
            raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
            raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {sizeof(kPixels)}),
        },
        opts);
}

void expectReadsBack(TIFF *tif)
{
    ASSERT_NE(tif, nullptr);
    uint32_t width = 0;
    uint32_t length = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length), 1);
    EXPECT_EQ(width, kWidth);
    EXPECT_EQ(length, kLength);
    uint8_t out[sizeof(kPixels)] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, sizeof(out)),
              static_cast<tmsize_t>(sizeof(out)));
    EXPECT_EQ(std::memcmp(out, kPixels, sizeof(out)), 0);
}

} // namespace

TEST(RawTiff, MinimalClassicLittleEndianReads)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    addMinimalIfd(raw, strip);

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    expectReadsBack(tif);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    if (tif)
    {
        TIFFClose(tif);
    }
}

namespace
{

struct Format
{
    const char *name;
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class RawTiffFormat : public ::testing::TestWithParam<Format>
{
};

} // namespace

INSTANTIATE_TEST_SUITE_P(
    Formats, RawTiffFormat,
    ::testing::Values(Format{"ClassicLE", RawTiff::ByteOrder::little,
                             RawTiff::Variant::classic},
                      Format{"ClassicBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::classic},
                      Format{"BigTiffLE", RawTiff::ByteOrder::little,
                             RawTiff::Variant::bigtiff},
                      Format{"BigTiffBE", RawTiff::ByteOrder::big,
                             RawTiff::Variant::bigtiff}),
    [](const ::testing::TestParamInfo<Format> &info)
    { return std::string(info.param.name); });

TEST_P(RawTiffFormat, MinimalImageReads)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    addMinimalIfd(raw, strip);

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsBigTIFF(tif) != 0,
              format.variant == RawTiff::Variant::bigtiff);
    EXPECT_EQ(TIFFIsBigEndian(tif) != 0,
              format.order == RawTiff::ByteOrder::big);
    expectReadsBack(tif);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST_P(RawTiffFormat, OutOfLineAndInlineValuesRead)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    /* The description never fits a value slot; the 8-byte rational is
     * out of line in ClassicTIFF and inline in BigTIFF. */
    const char description[] = "hand-assembled raw TIFF file";
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {sizeof(kPixels)}),
        raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION, description),
        raw.entryRational(TIFFTAG_XRESOLUTION, 300, 1),
    });

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, description);
    float xres = 0.0f;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
    EXPECT_EQ(xres, 300.0f);
    expectReadsBack(tif);
    EXPECT_TRUE(capture.errors().empty());
    EXPECT_TRUE(capture.warnings().empty());
    TIFFClose(tif);
}

TEST(RawTiff, LinkedIfdsFormAChain)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    addMinimalIfd(raw, strip);
    addMinimalIfd(raw, strip);

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    TIFF *tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif), 2u);
    TIFFClose(tif);
}

TEST(RawTiff, UnlinkedIfdReachedThroughPatchedHeader)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    RawTiff::IfdOptions unlinked;
    unlinked.linkFromPrevious = false;
    const uint64_t ifd = addMinimalIfd(raw, strip, unlinked);

    /* Not linked: the file has no readable directory... */
    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    EXPECT_EQ(mem.open("r", capture.options()), nullptr);

    /* ...until the header is pointed at the IFD. */
    raw.setFirstIfd(ifd);
    mem.data() = raw.bytes();
    TIFF *tif = mem.open("r");
    expectReadsBack(tif);
    if (tif)
    {
        TIFFClose(tif);
    }
}

TEST(RawTiff, UnsortedIfdIsDiagnosed)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    RawTiff::IfdOptions unsorted;
    unsorted.sortEntries = false;
    raw.addIfd(
        {
            /* Deliberately out of tag order. */
            raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {sizeof(kPixels)}),
            raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
            raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
            raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
            raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
            raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
            raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
            raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        },
        unsorted);

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    /* The reader diagnoses the unsorted directory and still reads it. */
    expectReadsBack(tif);
    EXPECT_FALSE(capture.warnings().empty());
    if (tif)
    {
        TIFFClose(tif);
    }
}

TEST(RawTiff, DirectoryLoopIsContained)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    const uint64_t ifd = addMinimalIfd(raw, strip);
    raw.setNextIfd(ifd, ifd); /* the IFD points at itself */

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    ASSERT_NE(tif, nullptr);
    /* The loop must be detected and the directory count stay finite. */
    EXPECT_EQ(TIFFNumberOfDirectories(tif), 1u);
    EXPECT_FALSE(capture.errors().empty() && capture.warnings().empty());
    TIFFClose(tif);
}

TEST(RawTiff, InsaneEntryCountIsRejected)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {kWidth}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {kLength}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {1}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {kLength}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        /* A byte-count array claiming 2^30 elements with 4 bytes of
         * payload: the reader's sanity checks must reject it. */
        RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG, 1u << 30,
                          {8, 0, 0, 0}),
    });

    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture capture;
    TIFF *tif = mem.open("r", capture.options());
    EXPECT_FALSE(capture.errors().empty());
    if (tif)
    {
        TIFFClose(tif);
    }
}
