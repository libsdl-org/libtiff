/*
 * Black-box tests of the structural robustness of IFD reading
 * (tif_dirread.c) against malformed files, through the public API.
 *
 * The files are hand-assembled with RawTiff and then selectively
 * corrupted: out-of-line entry values with offsets past or straddling the
 * end of file, into the header, or misaligned; ASCII values with missing
 * or embedded NUL terminators; arrays large enough to cross the reader's
 * progressive-allocation threshold; empty directories; duplicate tags;
 * count*typesize overflows; missing required tags; and abnormal next-IFD
 * links.  Each test characterises the current behaviour: where it is
 * surprising, a comment starting "Surprise:" records it rather than
 * asserting what might be preferable.
 *
 * Deliberately not covered here because other suites own them:
 * unsorted IFDs, directory loops, insane entry counts and linked chains
 * (test_raw_tiff.cpp); sub-directory bogus/past-EOF offsets and corrupted
 * entry counts (test_directory.cpp); truncated or non-TIFF headers
 * (test_open.cpp).
 */

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_image_compare.h"
#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* Every image is 4x2 pixels of 8-bit grey in one strip of 8 bytes. */
constexpr uint32_t kWidth = 4;
constexpr uint32_t kLength = 2;
const uint8_t kPixels[kWidth * kLength] = {1, 2, 3, 4, 5, 6, 7, 8};

/* The entries of a minimal greyscale single-strip image whose pixel data
 * is already in the file at offset `strip`. */
std::vector<RawTiff::Entry> baseEntries(const RawTiff &raw, uint64_t strip)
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

/* All the given messages, one per line, for failure output. */
std::string joined(const std::vector<std::string> &v)
{
    std::string out;
    for (const auto &s : v)
    {
        out += s + "\n";
    }
    return out;
}

void eraseTag(std::vector<RawTiff::Entry> &entries, uint16_t tag)
{
    for (auto it = entries.begin(); it != entries.end(); ++it)
    {
        if (it->tag == tag)
        {
            entries.erase(it);
            return;
        }
    }
    FAIL() << "tag " << tag << " not present";
}

/* ===================================================================
 * Raw file access, for locating and patching IFD entries
 * =================================================================== */

bool bigEndianFile(const std::vector<uint8_t> &d) { return d[0] == 'M'; }

uint64_t getN(const std::vector<uint8_t> &d, size_t off, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++)
    {
        const size_t idx = bigEndianFile(d) ? off + i : off + n - 1 - i;
        v = (v << 8) | d[idx];
    }
    return v;
}

void putN(std::vector<uint8_t> &d, size_t off, size_t n, uint64_t v)
{
    for (size_t i = 0; i < n; i++)
    {
        const size_t idx = bigEndianFile(d) ? off + n - 1 - i : off + i;
        d[idx] = static_cast<uint8_t>(v & 0xFF);
        v >>= 8;
    }
}

bool isBigFile(const std::vector<uint8_t> &d) { return getN(d, 2, 2) == 43; }

size_t countSize(const std::vector<uint8_t> &d) { return isBigFile(d) ? 8 : 2; }
size_t entrySize(const std::vector<uint8_t> &d)
{
    return isBigFile(d) ? 20 : 12;
}
size_t slotSize(const std::vector<uint8_t> &d) { return isBigFile(d) ? 8 : 4; }

/* The position of the value/offset slot of the first entry with `tag`
 * in the IFD at `ifdOff`, or 0 when the tag is not present. */
size_t entrySlotPos(const std::vector<uint8_t> &d, uint64_t ifdOff,
                    uint16_t tag)
{
    const uint64_t n = getN(d, static_cast<size_t>(ifdOff), countSize(d));
    for (uint64_t i = 0; i < n; i++)
    {
        const size_t e = static_cast<size_t>(ifdOff) + countSize(d) +
                         static_cast<size_t>(i) * entrySize(d);
        if (getN(d, e, 2) == tag)
        {
            return e + (isBigFile(d) ? 12 : 8);
        }
    }
    return 0;
}

/* Point the out-of-line value of `tag` in the IFD at `ifdOff` at `offset`. */
void patchEntryOffset(std::vector<uint8_t> &d, uint64_t ifdOff, uint16_t tag,
                      uint64_t offset)
{
    const size_t slot = entrySlotPos(d, ifdOff, tag);
    ASSERT_NE(slot, 0u) << "tag " << tag << " not found";
    putN(d, slot, slotSize(d), offset);
}

/* ===================================================================
 * Parameterisation over file format and byte order
 * =================================================================== */

struct Format
{
    const char *name;
    RawTiff::ByteOrder order;
    RawTiff::Variant variant;
};

void PrintTo(const Format &format, std::ostream *os) { *os << format.name; }

class DirReadMalformed : public ::testing::TestWithParam<Format>
{
};

INSTANTIATE_TEST_SUITE_P(
    Formats, DirReadMalformed,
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

/* An out-of-line ImageDescription in every format (16 chars + NUL). */
constexpr const char kDescription[] = "a description!!!";

/* Build the minimal image plus an out-of-line ImageDescription; returns
 * the IFD offset so that the entry can be patched afterwards. */
uint64_t buildWithDescription(RawTiff &raw)
{
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    entries.push_back(raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION, kDescription));
    return raw.addIfd(std::move(entries));
}

void expectImageReadsBack(TIFF *tif)
{
    ASSERT_NE(tif, nullptr);
    uint32_t width = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
    EXPECT_EQ(width, kWidth);
    uint8_t out[sizeof(kPixels)] = {0};
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, out, sizeof(out)),
              static_cast<tmsize_t>(sizeof(out)));
    EXPECT_EQ(std::memcmp(out, kPixels, sizeof(out)), 0);
}

} // namespace

/* ===================================================================
 * Out-of-line entry values with abnormal offsets
 * =================================================================== */

TEST_P(DirReadMalformed, OutOfLineValueOffsetPastEofIsIgnored)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t ifd = buildWithDescription(raw);

    MemoryTiff mem;
    mem.data() = raw.bytes();
    patchEntryOffset(mem.data(), ifd, TIFFTAG_IMAGEDESCRIPTION,
                     mem.data().size() + 512);

    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    /* The unreadable optional tag is ignored and the open succeeds. */
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 0);
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"IO error", "ImageDescription", "ignored"}));
}

TEST_P(DirReadMalformed, OutOfLineValueStraddlingEofIsIgnored)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t ifd = buildWithDescription(raw);

    MemoryTiff mem;
    mem.data() = raw.bytes();
    /* Only 4 of the 17 value bytes are inside the file. */
    patchEntryOffset(mem.data(), ifd, TIFFTAG_IMAGEDESCRIPTION,
                     mem.data().size() - 4);

    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    /* The partially readable value is not used at all: all or nothing. */
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 0);
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"IO error", "ImageDescription", "ignored"}));
}

TEST(DirReadMalformedFixed, OutOfLineValueOffsetZeroReadsHeaderBytes)
{
    /*
     * Surprise: a value offset of 0 (and any offset pointing into the
     * TIFF header) is not rejected; the reader fetches the header bytes
     * as the value.  For an 8-byte ASCII value at offset 0 in a
     * little-endian classic file that is "II*\0...", which is then
     * truncated at the embedded NUL with a warning.
     */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    /* Count 8 with a 9-byte payload so the value is laid out of line;
     * the slot is then redirected at the header. */
    entries.push_back(RawTiff::entryRaw(TIFFTAG_IMAGEDESCRIPTION, TIFF_ASCII, 8,
                                        std::vector<uint8_t>(9, 'x')));
    const uint64_t ifd = raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    patchEntryOffset(mem.data(), ifd, TIFFTAG_IMAGEDESCRIPTION, 0);

    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "II*");
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"contains null byte", "ImageDescription"}));
}

TEST_P(DirReadMalformed, OutOfLineValueAtOddOffsetIsAccepted)
{
    /*
     * The TIFF specification requires values to begin on a word
     * boundary; the reader does not enforce this, and reads a value at
     * an odd offset without any diagnostic.  Pinned as accepted.
     */
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t ifd = buildWithDescription(raw);

    /* Append a copy of the value at an odd offset and point the entry
     * at it. */
    if (raw.bytes().size() % 2 == 0)
    {
        raw.bytes().push_back(0);
    }
    const uint64_t odd = raw.bytes().size();
    ASSERT_EQ(odd % 2, 1u);
    raw.bytes().insert(raw.bytes().end(), kDescription,
                       kDescription + sizeof(kDescription));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    patchEntryOffset(mem.data(), ifd, TIFFTAG_IMAGEDESCRIPTION, odd);

    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, kDescription);
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ===================================================================
 * ASCII tag termination handling
 * =================================================================== */

TEST_P(DirReadMalformed, AsciiMissingFinalNulIsRepairedWithWarning)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    /* An unterminated out-of-line string, ending exactly at EOF. */
    entries.push_back(
        raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION, "unterminated text", false));
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* The value is repaired: a NUL is appended on reading. */
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "unterminated text");
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"not end in null byte", "ImageDescription"}));
}

TEST_P(DirReadMalformed, AsciiEmbeddedNulTruncatesValueWithWarning)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    entries.push_back(raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION,
                                     std::string_view("front\0back", 10)));
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* Everything after the embedded NUL is lost. */
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "front");
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"contains null byte", "ImageDescription"}));
}

TEST(DirReadMalformedFixed, AsciiCountZeroYieldsEmptyString)
{
    /* A zero-count ASCII value is read as the empty string, with the
     * missing-terminator warning. */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    entries.push_back(
        RawTiff::entryRaw(TIFFTAG_IMAGEDESCRIPTION, TIFF_ASCII, 0, {}));
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "");
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"not end in null byte", "ImageDescription"}));
}

/* ===================================================================
 * Large out-of-line arrays and the progressive-allocation path
 * =================================================================== */

namespace
{

/* Larger than the reader's initial 1MB progressive-read threshold. */
constexpr uint32_t kBigCount = 2500000;

uint8_t bigByte(uint32_t i) { return static_cast<uint8_t>(i * 7 + 13); }

/* A minimal image plus an XMLPacket byte array of kBigCount bytes whose
 * data is genuinely present in the file. */
std::vector<uint8_t> buildBigArrayFile(const Format &format)
{
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<uint8_t> big(kBigCount);
    for (uint32_t i = 0; i < kBigCount; i++)
    {
        big[i] = bigByte(i);
    }
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    entries.push_back(RawTiff::entryRaw(TIFFTAG_XMLPACKET, TIFF_BYTE, kBigCount,
                                        std::move(big)));
    raw.addIfd(std::move(entries));
    return raw.bytes();
}

/* Whether the XMLPacket of the open file holds the full expected data. */
::testing::AssertionResult bigArrayReadsBack(TIFF *tif)
{
    uint32_t count = 0;
    void *data = nullptr;
    if (TIFFGetField(tif, TIFFTAG_XMLPACKET, &count, &data) != 1)
    {
        return ::testing::AssertionFailure() << "XMLPacket not read";
    }
    if (count != kBigCount)
    {
        return ::testing::AssertionFailure() << "count " << count;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    /* Spot-check around the 1MB progressive-read boundary and the ends. */
    for (uint32_t i : {0u, 1024u * 1024u - 1, 1024u * 1024u, 1024u * 1024u + 1,
                       kBigCount - 1})
    {
        if (bytes[i] != bigByte(i))
        {
            return ::testing::AssertionFailure()
                   << "byte " << i << " is " << int(bytes[i]);
        }
    }
    return ::testing::AssertionSuccess();
}

} // namespace

TEST_P(DirReadMalformed, LargeOutOfLineArrayReadsAcrossReallocThreshold)
{
    /* 2.5MB of tag data crosses the reader's 1MB progressive-allocation
     * threshold (TIFFReadDirEntryDataAndRealloc) and is read complete. */
    MemoryTiff mem;
    mem.data() = buildBigArrayFile(GetParam());

    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(bigArrayReadsBack(tif.get()));
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(DirReadMalformedFixed, LargeOutOfLineArrayReadFaultSweepFailsCleanly)
{
    /*
     * Fail every read call of the open in turn, including those of the
     * chunked large-array fetch: every fault point must surface as a
     * failed open or an ignored tag, never a crash, leak or partially
     * filled value presented as complete.
     */
    const Format classicLE{"ClassicLE", RawTiff::ByteOrder::little,
                           RawTiff::Variant::classic};
    const std::vector<uint8_t> file = buildBigArrayFile(classicLE);

    /* Baseline: the number of read calls of a fault-free open. */
    uint64_t total;
    {
        MemoryTiff mem;
        mem.data() = file;
        auto tif = adopt(mem.open("r"));
        ASSERT_NE(tif, nullptr);
        ASSERT_TRUE(bigArrayReadsBack(tif.get()));
        tif.reset();
        total = mem.readCalls();
    }
    ASSERT_GT(total, 2u);

    for (uint64_t n = 0; n <= total; n++)
    {
        SCOPED_TRACE("failing read " + std::to_string(n) + " of " +
                     std::to_string(total));
        MemoryTiff mem;
        mem.data() = file;
        mem.failReadsAfter(n);
        ErrorCapture cap;
        auto tif = adopt(mem.open("r", cap.options()));
        if (n == total)
        {
            /* All reads before the fault: the open is complete. */
            ASSERT_NE(tif, nullptr);
            EXPECT_TRUE(bigArrayReadsBack(tif.get()));
            EXPECT_TRUE(cap.errors().empty());
            EXPECT_TRUE(cap.warnings().empty());
            continue;
        }
        if (tif == nullptr)
        {
            EXPECT_FALSE(cap.errors().empty());
            continue;
        }
        /* The open survived the fault: the array is either complete or
         * wholly absent, never partial. */
        uint32_t count = 0;
        void *data = nullptr;
        if (TIFFGetField(tif.get(), TIFFTAG_XMLPACKET, &count, &data) == 1)
        {
            EXPECT_TRUE(bigArrayReadsBack(tif.get()));
        }
        else
        {
            EXPECT_FALSE(cap.errors().empty() && cap.warnings().empty());
        }
    }
}

/* ===================================================================
 * Zero-entry IFDs
 * =================================================================== */

TEST_P(DirReadMalformed, ZeroEntryFirstIfdFailsOpen)
{
    /*
     * Surprise: a directory with zero entries is rejected because the
     * zero-sized entry-array allocation fails, so the diagnostic is a
     * misleading "Failed to allocate memory", not a statement that the
     * directory is empty.
     */
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    raw.addIfd({});

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    EXPECT_EQ(mem.open("r", cap.options()), nullptr);
    ASSERT_EQ(cap.errors().size(), 2u);
    EXPECT_TRUE(isDiag(
        cap.errors()[0], "_TIFFCheckRealloc",
        {"memory.tif", "Failed to allocate memory", "read TIFF directory"}));
    EXPECT_TRUE(isDiag(cap.errors()[1], "TIFFReadDirectory",
                       {"Failed to read directory"}));
}

TEST(DirReadMalformedFixed, ZeroEntryLaterIfdIsCountedButUnreadable)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    raw.addIfd(baseEntries(raw, strip));
    raw.addIfd({}); /* linked as the second directory */

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /*
     * Surprise: the chain walk counts the empty directory (its entry
     * count and link are readable), yet reading it fails.
     */
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    ASSERT_EQ(cap.errors().size(), 2u);
    EXPECT_TRUE(isDiag(
        cap.errors()[0], "_TIFFCheckRealloc",
        {"memory.tif", "Failed to allocate memory", "read TIFF directory"}));
    EXPECT_TRUE(isDiag(cap.errors()[1], "TIFFReadDirectory",
                       {"Failed to read directory"}));
    /* The first directory stays current and intact. */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    expectImageReadsBack(tif.get());
}

/* ===================================================================
 * Duplicate tags
 * =================================================================== */

TEST_P(DirReadMalformed, DuplicateTagFirstEntryWins)
{
    /*
     * Duplicates of a tag within one IFD are ignored; the first entry in
     * file order wins.  Surprise: the only diagnostic is a misleading
     * "tags are not sorted in ascending order" warning (the order check
     * requires strictly ascending tags), not one about the duplicate.
     */
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    entries.push_back(raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION, "first wins"));
    entries.push_back(raw.entryAscii(TIFFTAG_IMAGEDESCRIPTION, "second loses"));
    /* The stable sort keeps the duplicates in order. */
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    char *text = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &text), 1);
    EXPECT_STREQ(text, "first wins");
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFReadDirectoryCheckOrder",
                       {"not sorted in ascending order"}));
}

/* ===================================================================
 * count * typesize arithmetic overflow
 * =================================================================== */

TEST_P(DirReadMalformed, CountTimesTypesizeOverflowIgnoresTag)
{
    /*
     * A count whose byte size overflows the address arithmetic
     * (count * 4 wraps 32 bits in ClassicTIFF, 64 bits in BigTIFF) on
     * an optional tag: the size sanity check rejects the tag, the open
     * succeeds, and nothing is allocated or read.
     */
    const Format &format = GetParam();
    const bool big = format.variant == RawTiff::Variant::bigtiff;
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    /* count * sizeof(LONG) == 2^32 (classic) or 2^64 (BigTIFF). */
    const uint64_t count = big ? (UINT64_C(1) << 62) : (UINT64_C(1) << 30);
    /* The value slot holds a (never dereferenced) in-file offset. */
    std::vector<uint8_t> slot(big ? 8 : 4, 0);
    slot[0] = 8;
    entries.push_back(RawTiff::entryRaw(TIFFTAG_XMLPACKET, TIFF_LONG, count,
                                        std::move(slot)));
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint32_t n = 0;
    void *data = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_XMLPACKET, &n, &data), 0);
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    ASSERT_EQ(cap.warnings().size(), 1u);
    EXPECT_TRUE(isDiag(cap.warnings()[0], "TIFFFetchNormalTag",
                       {"Sanity check on size", "XMLPacket", "ignored"}));
}

/* ===================================================================
 * Missing required tags
 * =================================================================== */

TEST_P(DirReadMalformed, MissingImageWidthFailsOpenAsZeroScanlineSize)
{
    /*
     * Surprise: ImageWidth is not covered by the required-field check
     * (which reports only a missing ImageLength); its absence is caught
     * later, when the defaulted width of 0 produces a zero scanline
     * size, so the diagnostic does not name the missing tag.
     */
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    eraseTag(entries, TIFFTAG_IMAGEWIDTH);
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    EXPECT_EQ(mem.open("r", cap.options()), nullptr);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(isDiag(cap.errors()[0], "TIFFScanlineSize64",
                       {"scanline size is zero"}))
        << joined(cap.errors());
    EXPECT_TRUE(isDiag(cap.errors().back(), "TIFFReadDirectory",
                       {"zero scanline size"}))
        << joined(cap.errors());
}

TEST_P(DirReadMalformed, MissingStripOffsetsFailsOpen)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    eraseTag(entries, TIFFTAG_STRIPOFFSETS);
    raw.addIfd(std::move(entries));

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    EXPECT_EQ(mem.open("r", cap.options()), nullptr);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(isDiag(cap.errors()[0], "MissingRequired",
                       {"missing required", "StripOffsets"}));
}

/* ===================================================================
 * Next-IFD offset abnormalities
 * =================================================================== */

TEST(DirReadMalformedFixed, NextIfdAtOddOffsetIsAccepted)
{
    /*
     * The specification requires IFDs to begin on a word boundary; the
     * reader does not enforce this.  An IFD at an odd offset is read
     * without any diagnostic.  Pinned as accepted.
     */
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    const uint64_t first = raw.addIfd(baseEntries(raw, strip));
    RawTiff::IfdOptions unlinked;
    unlinked.linkFromPrevious = false;
    const uint64_t second = raw.addIfd(baseEntries(raw, strip), unlinked);
    ASSERT_EQ(second % 2, 0u);
    /* Shift the second IFD to an odd offset.  Everything it refers to
     * (the pixel data) lies before the insertion point. */
    raw.bytes().insert(raw.bytes().begin() + static_cast<ptrdiff_t>(second),
                       0x00);
    raw.setNextIfd(first, second + 1);

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), second + 1);
    expectImageReadsBack(tif.get());
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST_P(DirReadMalformed, NextIfdJustPastEofStopsChainCleanly)
{
    const Format &format = GetParam();
    RawTiff raw(format.order, format.variant);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    const uint64_t first = raw.addIfd(baseEntries(raw, strip));
    /* The next-IFD link points at the first byte past the end. */
    raw.setNextIfd(first, raw.bytes().size());

    MemoryTiff mem;
    mem.data() = raw.bytes();
    ErrorCapture cap;
    auto tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* Counting stops at the unreadable link, with a diagnostic. */
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    EXPECT_FALSE(cap.errors().empty());

    /* Walking fails cleanly and the first directory stays current. */
    const size_t before = cap.errors().size();
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    ASSERT_GT(cap.errors().size(), before);
    EXPECT_TRUE(isDiag(cap.errors()[before], "TIFFFetchDirectory",
                       {"Can not read TIFF directory count"}));
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    expectImageReadsBack(tif.get());
}

/* ===================================================================== */
/* ported from test/test_ifd_loop_detection.c                            */
/*                                                                       */
/* IFD loop detection when reading through the IFDs of a file            */
/* sequentially or arbitrarily, within chained SubIFDs, and in           */
/* TIFFLinkDirectory() when appending IFDs (issue #788).  The read       */
/* cases use four crafted images from test/images.                       */
/* ===================================================================== */

namespace
{

using tifftest::imagePath;

/* Opens a crafted image read-only with captured diagnostics. */
TiffPtr openImage(const char *name, ErrorCapture &cap)
{
    return adopt(TIFFOpenExt(imagePath(name).c_str(), "r", cap.options()));
}

/* Whether the IFD identification number in the PageName tag matches. */
::testing::AssertionResult loopIsRequestedDirectory(TIFF *tif, int requested)
{
    char *ptr = nullptr;
    if (!TIFFGetField(tif, TIFFTAG_PAGENAME, &ptr))
    {
        return ::testing::AssertionFailure() << "can't get the PageName tag";
    }
    const char *aux = ptr != nullptr ? strchr(ptr, ' ') : nullptr;
    if (ptr == nullptr || aux == nullptr || strncmp(aux, " th.", 4) != 0)
    {
        return ::testing::AssertionFailure()
               << "can't parse the IFD number from PageName \""
               << (ptr != nullptr ? ptr : "(null)") << "\"";
    }
    // The number must be all of the PageName up to " th.".
    char *end = nullptr;
    const long nthIfd = std::strtol(ptr, &end, 10);
    if (end == ptr || end != aux)
    {
        return ::testing::AssertionFailure()
               << "can't parse the IFD number from PageName \"" << ptr << "\"";
    }
    if (nthIfd == requested)
    {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << "expected directory " << requested
                                         << " but loaded \"" << ptr << "\"";
}

/* The basic 1x1 RGB page of the write-link-loop case, with a PageName
 * identifying the IFD. */
void writeLoopPage(TIFF *t, int i)
{
    char pageName[32];
    unsigned char buf[3] = {0, 127, 255};
    snprintf(pageName, sizeof(pageName), "%d th. IFD", i);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PAGENAME, pageName), 1);
    ASSERT_NE(TIFFWriteScanline(t, buf, 0, 0), -1);
}

} // namespace

TEST(IfdLoop, LoopToSelf)
{
    ErrorCapture cap;
    {
        /* (1): the IFD links to itself; the next read fails. */
        TiffPtr tif = openImage("test_ifd_loop_to_self.tif", cap);
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    }
    {
        /* (2): the loop is not counted. */
        TiffPtr tif = openImage("test_ifd_loop_to_self.tif", cap);
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    }
}

TEST(IfdLoop, LoopToFirst)
{
    ErrorCapture cap;
    {
        /* (3)-(9): the second IFD links back to the first. */
        TiffPtr tif = openImage("test_ifd_loop_to_first.tif", cap);
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        EXPECT_EQ(TIFFReadDirectory(t), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 1), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 0), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
    }
    {
        /* (10) */
        TiffPtr tif = openImage("test_ifd_loop_to_first.tif", cap);
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    }
}

TEST(IfdLoop, TwoIfds)
{
    ErrorCapture cap;
    {
        /* (11)-(22): a loop-free two-IFD file for comparison. */
        TiffPtr tif = openImage("test_two_ifds.tif", cap);
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        EXPECT_EQ(TIFFReadDirectory(t), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 1), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 0), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 1);
        EXPECT_EQ(TIFFReadDirectory(t), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 0), 1);
        EXPECT_EQ(TIFFSetDirectory(t, 1), 1);
        EXPECT_EQ(TIFFSetDirectory(t, 2), 0);
        EXPECT_EQ(TIFFSetDirectory(t, 1), 1);
        EXPECT_EQ(TIFFSetDirectory(t, 0), 1);
    }
    {
        /* (23) */
        TiffPtr tif = openImage("test_two_ifds.tif", cap);
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    }
}

TEST(IfdLoop, SubIfdLoop)
{
    /* test_ifd_loop_subifd.tif has seven main IFDs (0-6, PageName numbers
     * 0-6) and three SubIFDs (200-202) in IFD 1.  Main IFD 4 loops back
     * to main IFD 2; SubIFD 2 loops back to SubIFD 1. */
    ErrorCapture cap;
    TiffPtr tif = openImage("test_ifd_loop_subifd.tif", cap);
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    /* (30)-(31): of six further reads, the fifth fails. */
    int i;
    for (i = 0; i < 6; i++)
    {
        if (!TIFFReadDirectory(t))
        {
            break;
        }
    }
    EXPECT_EQ(i, 4) << "the fifth TIFFReadDirectory() should have failed";
    EXPECT_TRUE(loopIsRequestedDirectory(t, 4));

    /* (32)-(34): the SubIFD chain loops after its last member. */
    ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
    uint16_t numSubIfds = 0;
    void *ptr = nullptr;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_SUBIFD, &numSubIfds, &ptr), 1);
    ASSERT_EQ(numSubIfds, 3) << "no or wrong SubIFDs within the main IFD";
    toff_t subIfdOffsets[3];
    memcpy(subIfdOffsets, ptr, numSubIfds * sizeof(subIfdOffsets[0]));
    for (i = 0; i < numSubIfds; i++)
    {
        ASSERT_EQ(TIFFSetSubDirectory(t, subIfdOffsets[i]), 1);
        EXPECT_TRUE(loopIsRequestedDirectory(t, 200 + i));
        int n;
        for (n = 0; n < numSubIfds; n++)
        {
            if (!TIFFReadDirectory(t))
            {
                break;
            }
        }
        EXPECT_EQ(i + n, 2)
            << "the third SubIFD TIFFReadDirectory() should have failed";
    }
    ASSERT_EQ(TIFFSetDirectory(t, 3), 1);
    EXPECT_TRUE(loopIsRequestedDirectory(t, 3));
}

TEST(IfdLoop, WriteLinkLoop)
{
    /* IFD loop detection in TIFFLinkDirectory() when appending (issue
     * #788), over the four open modes, with the loop in the first and in
     * the second IFD. */
    for (const char *mode : {"wl", "wb", "w8l", "w8b"})
    {
        SCOPED_TRACE(mode);
        for (int i = 0; i < 2; i++)
        {
            SCOPED_TRACE("loop in IFD " + std::to_string(i));
            MemoryTiff mem;
            ErrorCapture cap;
            uint64_t offsetBase[2] = {0, 0};
            {
                TiffPtr tif = adopt(mem.open(mode, cap.options()));
                ASSERT_NE(tif, nullptr);
                TIFF *t = tif.get();
                for (int k = 0; k <= i; k++)
                {
                    ASSERT_NO_FATAL_FAILURE(writeLoopPage(t, k));
                    ASSERT_EQ(TIFFWriteDirectory(t), 1);
                    ASSERT_EQ(TIFFSetDirectory(t, (tdir_t)k), 1);
                    offsetBase[k] = TIFFCurrentDirOffset(t);
                    TIFFCreateDirectory(t);
                }

                /* Patch the next-directory offset of the i-th IFD back to
                 * the first IFD, directly through the client procs. */
                TIFFSeekProc seekProc = TIFFGetSeekProc(t);
                TIFFReadWriteProc readProc = TIFFGetReadProc(t);
                TIFFReadWriteProc writeProc = TIFFGetWriteProc(t);
                if (!TIFFIsBigTIFF(t))
                {
                    (void)seekProc(TIFFClientdata(t), offsetBase[i], 0);
                    uint16_t cnt = 0;
                    (void)readProc(TIFFClientdata(t), &cnt, 2);
                    if (TIFFIsByteSwapped(t))
                    {
                        TIFFSwabShort(&cnt);
                    }
                    (void)seekProc(TIFFClientdata(t),
                                   offsetBase[i] +
                                       static_cast<uint64_t>(cnt) * 12U + 2U,
                                   0);
                    ASSERT_LE(offsetBase[0], UINT32_MAX);
                    uint32_t wt = (uint32_t)offsetBase[0];
                    if (TIFFIsByteSwapped(t))
                    {
                        TIFFSwabLong(&wt);
                    }
                    (void)writeProc(TIFFClientdata(t), &wt, 4);
                }
                else
                {
                    (void)seekProc(TIFFClientdata(t), offsetBase[i], 0);
                    uint64_t cnt64 = 0;
                    (void)readProc(TIFFClientdata(t), &cnt64, 8);
                    if (TIFFIsByteSwapped(t))
                    {
                        TIFFSwabLong8(&cnt64);
                    }
                    (void)seekProc(TIFFClientdata(t),
                                   offsetBase[i] + cnt64 * 20U + 8U, 0);
                    uint64_t wt64 = offsetBase[0];
                    if (TIFFIsByteSwapped(t))
                    {
                        TIFFSwabLong8(&wt64);
                    }
                    (void)writeProc(TIFFClientdata(t), &wt64, 8);
                }
            }

            /* Appending another IFD triggered issue #788: TIFFOpen() in
             * append mode does not read the looped IFD but sets up a
             * default IFD for writing; TIFFLinkDirectory() must detect
             * the loop and TIFFWriteDirectory() fail.  The dirty
             * directory left behind exercises the rewrite traversal in
             * TIFFClose(). */
            std::string appendMode = mode;
            appendMode[0] = 'a';
            TiffPtr tif = adopt(mem.open(appendMode.c_str(), cap.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_NO_FATAL_FAILURE(writeLoopPage(tif.get(), i + 1));
            EXPECT_EQ(TIFFWriteDirectory(tif.get()), 0)
                << "appending to a looped IFD chain was expected to fail";
        }
    }
}

/* ===================================================================== */
/* Unknown tags whose anonymous field cannot be registered (issue #983)  */
/*                                                                       */
/* Each unknown tag gets an anonymous field definition, which is merged  */
/* into the handle's field table.  When growing the table fails (here,   */
/* under a cumulated memory limit, as set by the OSS-Fuzz harnesses),    */
/* the tag is skipped and the definition must be freed.  A leak shows    */
/* as TIFFCleanup's "tif_cur_cumulated_mem_alloc" error (and under       */
/* LeakSanitizer as a leak report).                                      */
/* ===================================================================== */

namespace
{

constexpr uint16_t kUnknownTagBase = 65000;

/* `count` unknown SHORT tags, kUnknownTagBase onwards. */
std::vector<RawTiff::Entry> unknownEntries(const RawTiff &raw, uint16_t count)
{
    std::vector<RawTiff::Entry> entries;
    entries.reserve(count);
    for (uint16_t i = 0; i < count; i++)
    {
        entries.push_back(
            raw.entryShort(static_cast<uint16_t>(kUnknownTagBase + i), {i}));
    }
    return entries;
}

/* A single-strip image with 20 unknown tags in its main IFD and 200 in its
 * EXIF IFD, so that reading the EXIF IFD needs the most memory.  Returns
 * the EXIF IFD offset. */
uint64_t writeUnknownTagsFile(MemoryTiff &mem)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(kPixels, sizeof(kPixels));
    RawTiff::IfdOptions exifOpts;
    exifOpts.linkFromPrevious = false;
    const uint64_t exif = raw.addIfd(unknownEntries(raw, 200), exifOpts);
    std::vector<RawTiff::Entry> entries = baseEntries(raw, strip);
    for (auto &e : unknownEntries(raw, 20))
    {
        entries.push_back(std::move(e));
    }
    entries.push_back(
        raw.entryLong(TIFFTAG_EXIFIFD, {static_cast<uint32_t>(exif)}));
    raw.addIfd(std::move(entries));
    mem.data() = raw.bytes();
    return exif;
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

} // namespace

TEST(DirReadMalformedFixed, FailedAnonymousFieldRegistrationDoesNotLeak)
{
    MemoryTiff mem;
    const uint64_t exif = writeUnknownTagsFile(mem);

    /* Sweep the cumulated limit from nothing up to the first limit under
     * which both directories are read with every unknown tag registered,
     * so that the field-table growth fails at every unknown tag of both
     * the main IFD (TIFFReadDirectory) and the EXIF IFD
     * (TIFFReadCustomDirectory).  A step of 32 bytes keeps the sweep
     * short while still making the table growth fail after the field
     * definition has been allocated. */
    bool mainMergeFailed = false;
    bool exifMergeFailed = false;
    for (tmsize_t limit = 32;; limit += 32)
    {
        ASSERT_LE(limit, 1000000) << "directories still not read in full";
        ErrorCapture cap;
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), limit);
        TIFFOpenOptionsSetWarnAboutUnknownTags(cap.options(), 1);
        TIFF *tif = mem.open("r", cap.options());
        bool complete = false;
        if (tif != nullptr)
        {
            const bool mainFailed =
                anyContains(cap.warnings(), "Registering anonymous field");
            mainMergeFailed = mainMergeFailed || mainFailed;
            const size_t before = cap.warnings().size();
            const int exifRead = TIFFReadEXIFDirectory(tif, exif);
            const std::vector<std::string> exifWarnings(
                cap.warnings().begin() + static_cast<std::ptrdiff_t>(before),
                cap.warnings().end());
            const bool exifFailed =
                anyContains(exifWarnings, "Registering anonymous field");
            exifMergeFailed = exifMergeFailed || exifFailed;
            complete = exifRead == 1 && !mainFailed && !exifFailed;
            TIFFClose(tif);
        }
        EXPECT_FALSE(anyContains(cap.errors(), "tif_cur_cumulated_mem_alloc"))
            << "limit " << limit << ": memory still allocated at close\n"
            << joined(cap.errors());
        if (complete)
        {
            break;
        }
    }
    EXPECT_TRUE(mainMergeFailed)
        << "no limit made the main IFD's field registration fail";
    EXPECT_TRUE(exifMergeFailed)
        << "no limit made the EXIF IFD's field registration fail";
}
