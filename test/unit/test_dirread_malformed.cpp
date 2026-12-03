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
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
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
    return raw.addIfd(entries);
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
    const uint64_t ifd = raw.addIfd(entries);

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
    raw.addIfd(entries);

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
    raw.addIfd(entries);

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
    raw.addIfd(entries);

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
    raw.addIfd(entries);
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
    EXPECT_TRUE(isDiag(cap.errors()[0], "memory.tif",
                       {"Failed to allocate memory", "read TIFF directory"}));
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
    EXPECT_TRUE(isDiag(cap.errors()[0], "memory.tif",
                       {"Failed to allocate memory", "read TIFF directory"}));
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
    raw.addIfd(entries); /* the stable sort keeps the duplicates in order */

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
    entries.push_back(
        RawTiff::entryRaw(TIFFTAG_XMLPACKET, TIFF_LONG, count, slot));
    raw.addIfd(entries);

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
    raw.addIfd(entries);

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
    raw.addIfd(entries);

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
