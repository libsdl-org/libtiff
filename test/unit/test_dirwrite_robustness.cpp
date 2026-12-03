/*
 * Black-box robustness tests for the directory write path (tif_dirwrite.c,
 * with the strip growth paths of tif_write.c): in-place rewrite versus
 * relocation of an already-written IFD, multi-directory integrity under
 * rewrite, TIFFCheckpointDirectory sequences, strip growth, and the
 * behaviour of the whole write path under injected I/O faults.
 *
 * These tests characterise the current behaviour of the public API.  Where
 * the behaviour is surprising it is recorded with a comment starting
 * "Surprise:" rather than asserting what might be preferable.
 *
 * The lifecycle basics (TIFFWriteDirectory starting a fresh directory,
 * TIFFRewriteDirectory moving a modified directory, checkpointing without
 * ending the directory, TIFFUnlinkDirectory, TIFFWriteCheck, deferred
 * strile writing) are pinned by test_directory.cpp; the open-mode basics
 * ("w" truncating, "a" adding a directory, "r+" rewriting on close) by
 * test_open.cpp.  This suite pins what neither does: *where* a rewritten
 * directory lands, what each intermediate file state can deliver, and what
 * survives a failing write or seek.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, whose
 * deterministic fault injection (failWritesAfter/failSeeksAfter) fails the
 * n-th client write or seek call; every handle is opened with an
 * ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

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

/* ===================================================================
 * Image helpers
 * =================================================================== */

/* Every image is 4 pixels wide, 8-bit grey, uncompressed. */
constexpr uint32_t kWidth = 4;

/* Set the tags of a kWidth x length 8-bit grey image. */
void setImage(TIFF *tif, const char *desc, uint32_t length,
              uint32_t rowsPerStrip)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}),
        1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, desc), 1);
}

/* Write one strip of `rows` rows, every byte equal to fill. */
void writeFill(TIFF *tif, uint32_t strip, uint8_t fill, uint32_t rows)
{
    std::vector<uint8_t> buf(size_t{kWidth} * rows, fill);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, strip, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()))
        << "strip " << strip;
}

/* Read the given strip of `rows` rows and check every byte equals fill. */
void expectFill(TIFF *tif, uint32_t strip, uint8_t fill, uint32_t rows)
{
    std::vector<uint8_t> buf(size_t{kWidth} * rows, 0xEE);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, strip, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()))
        << "strip " << strip;
    EXPECT_TRUE(std::all_of(buf.begin(), buf.end(),
                            [fill](uint8_t b) { return b == fill; }))
        << "strip " << strip;
}

/* The current directory's ImageDescription, or "<unset>". */
std::string desc(TIFF *tif)
{
    const char *value = nullptr;
    if (TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &value) != 1 ||
        value == nullptr)
    {
        return "<unset>";
    }
    return value;
}

/* Check every tag setImage() set, and the single-strip pixel data. */
void expectValidImage(TIFF *tif, const char *description, uint8_t fill,
                      uint32_t length, uint32_t rowsPerStrip)
{
    uint32_t u32 = 0;
    uint16_t u16 = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &u32), 1);
    EXPECT_EQ(u32, kWidth);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &u32), 1);
    EXPECT_EQ(u32, length);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &u16), 1);
    EXPECT_EQ(u16, 8u);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &u16), 1);
    EXPECT_EQ(u16, 1u);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &u16), 1);
    EXPECT_EQ(u16, uint16_t{PHOTOMETRIC_MINISBLACK});
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &u16), 1);
    EXPECT_EQ(u16, uint16_t{COMPRESSION_NONE});
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &u32), 1);
    EXPECT_EQ(u32, rowsPerStrip);
    EXPECT_EQ(desc(tif), description);
    ASSERT_NO_FATAL_FAILURE(expectFill(tif, 0, fill, length));
}

/* Write a one-IFD file: a single strip of 2 rows and a description. */
void writeBase(MemoryTiff &mt, const char *mode, const char *description,
               uint8_t fill)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), description, 2, 2));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, fill, 2));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

/* The descriptions of every main IFD, read in order from a fresh handle. */
std::vector<std::string> chainDescs(MemoryTiff &mt)
{
    std::vector<std::string> out;
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    EXPECT_NE(tif, nullptr);
    if (!tif)
    {
        return out;
    }
    do
    {
        out.push_back(desc(tif.get()));
    } while (TIFFReadDirectory(tif.get()));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    return out;
}

/* ===================================================================
 * Raw file access, for locating IFDs without the library
 * =================================================================== */

bool bigEndian(const std::vector<uint8_t> &d) { return d[0] == 'M'; }

uint64_t getN(const std::vector<uint8_t> &d, size_t off, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++)
    {
        const size_t idx = bigEndian(d) ? off + i : off + n - 1 - i;
        v = (v << 8) | d[idx];
    }
    return v;
}

bool isBig(const std::vector<uint8_t> &d) { return getN(d, 2, 2) == 43; }

/* The offset of the first IFD, from the file header. */
uint64_t headerDirOffset(const std::vector<uint8_t> &d)
{
    return isBig(d) ? getN(d, 8, 8) : getN(d, 4, 4);
}

size_t countSize(const std::vector<uint8_t> &d) { return isBig(d) ? 8 : 2; }
size_t entrySize(const std::vector<uint8_t> &d) { return isBig(d) ? 20 : 12; }
size_t linkSize(const std::vector<uint8_t> &d) { return isBig(d) ? 8 : 4; }

/* Follow the main IFD chain and return the offset of every IFD. */
std::vector<uint64_t> walkChain(const std::vector<uint8_t> &d)
{
    std::vector<uint64_t> offs;
    uint64_t off = headerDirOffset(d);
    while (off != 0 && offs.size() < 16)
    {
        offs.push_back(off);
        const uint64_t n = getN(d, static_cast<size_t>(off), countSize(d));
        const size_t link =
            static_cast<size_t>(off + countSize(d) + n * entrySize(d));
        off = getN(d, link, linkSize(d));
    }
    return offs;
}

/* ===================================================================
 * In-place rewrite versus relocation on "r+"
 *
 * TIFFWriteDirectory on a directory that was read from the file
 * overwrites it in place when the new directory (entries plus
 * out-of-line data) is no larger than what was read, and otherwise
 * falls through to the relocation path of TIFFRewriteDirectory.
 * =================================================================== */

/*
 * Description strings of controlled size.  With the NUL they are 15, 31
 * and 63 bytes: always larger than an entry's inline value field, so the
 * data is out-of-line and its size change is what drives the in-place /
 * relocate decision.
 */
const char kDescSmall[] = "description-14";                /* 15 bytes */
const char kDescSmallSwap[] = "DESCRIPTION-14";            /* 15 bytes */
const char kDescBase[] = "base-description-of-30-bytes-x"; /* 31 bytes */
const char kDescGrown[] =
    "grown-description-of-62-bytes-xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"; /* 63 */

class RewriteInPlace : public ::testing::TestWithParam<const char *>
{
};

TEST_P(RewriteInPlace, SameSizeChangeOverwritesInPlace)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeBase(mt, GetParam(), kDescSmall, 0x3C));
    const size_t sizeBefore = mt.data().size();
    const uint64_t dirBefore = headerDirOffset(mt.data());

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, kDescSmallSwap),
            1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    }

    /* Same-size change: the IFD is overwritten where it was. */
    EXPECT_EQ(mt.data().size(), sizeBefore);
    EXPECT_EQ(headerDirOffset(mt.data()), dirBefore);

    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_NO_FATAL_FAILURE(
        expectValidImage(rd.get(), kDescSmallSwap, 0x3C, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

TEST_P(RewriteInPlace, RewriteDirectoryRelocatesEvenWhenNothingGrew)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeBase(mt, GetParam(), kDescSmall, 0x3C));
    const size_t sizeBefore = mt.data().size();

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, kDescSmallSwap),
            1);
        ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    }

    /*
     * TIFFRewriteDirectory never reuses the old space, as its
     * documentation says: the directory moves past the old end of file
     * even for a same-size change, and the old space is orphaned.
     */
    EXPECT_GT(mt.data().size(), sizeBefore);
    EXPECT_GE(headerDirOffset(mt.data()), sizeBefore);

    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_NO_FATAL_FAILURE(
        expectValidImage(rd.get(), kDescSmallSwap, 0x3C, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

TEST_P(RewriteInPlace, GrownTagAtTheEndOfFileIsAbsorbedInPlace)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeBase(mt, GetParam(), kDescBase, 0x3C));
    const size_t sizeBefore = mt.data().size();
    const uint64_t dirBefore = headerDirOffset(mt.data());

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, kDescGrown),
                  1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    }

    /*
     * When the directory and its out-of-line data are the last thing in
     * the file, a grown tag does not relocate the IFD: the directory is
     * rewritten at its old offset and the growth simply extends the end
     * of the file.  (A directory which is not at the end relocates
     * instead; see MultiDirRewrite below.)
     */
    EXPECT_GT(mt.data().size(), sizeBefore);
    EXPECT_EQ(headerDirOffset(mt.data()), dirBefore);

    /* The file is still fully valid: every tag and the pixels. */
    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(rd.get()), 1u);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), kDescGrown, 0x3C, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

TEST_P(RewriteInPlace, ShrunkTagIsOverwrittenInPlace)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeBase(mt, GetParam(), kDescBase, 0x3C));
    const size_t sizeBefore = mt.data().size();
    const uint64_t dirBefore = headerDirOffset(mt.data());

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, kDescSmall),
                  1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    }

    /*
     * The smaller directory is rewritten inside its old footprint: the
     * file does not grow and the IFD does not move.  The bytes the old,
     * longer value used beyond the new data are orphaned in place, not
     * reclaimed.
     */
    EXPECT_EQ(mt.data().size(), sizeBefore);
    EXPECT_EQ(headerDirOffset(mt.data()), dirBefore);

    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), kDescSmall, 0x3C, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

INSTANTIATE_TEST_SUITE_P(
    DirWrite, RewriteInPlace, ::testing::Values("wl", "w8l"),
    [](const ::testing::TestParamInfo<const char *> &i)
    { return std::string(i.param[1] == '8' ? "BigTiff" : "Classic"); });

/* ===================================================================
 * Multi-directory integrity under rewrite
 * =================================================================== */

struct Page
{
    const char *desc;
    uint8_t fill;
};

const Page kPages[] = {{"page0", 0x11}, {"page1", 0x22}, {"page2", 0x33}};

void writePages(MemoryTiff &mt, const char *mode)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    for (const Page &p : kPages)
    {
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), p.desc, 2, 2));
        ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, p.fill, 2));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1) << p.desc;
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

class MultiDirRewrite : public ::testing::TestWithParam<const char *>
{
};

TEST_P(MultiDirRewrite, GrowingTheMiddleIfdKeepsItsNeighboursIntact)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writePages(mt, GetParam()));
    const std::vector<uint64_t> before = walkChain(mt.data());
    ASSERT_EQ(before.size(), 3u);
    const size_t sizeBefore = mt.data().size();

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, kDescGrown),
                  1);
        /* The growth forces TIFFWriteDirectory onto the relocation path. */
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
    }

    /* The chain keeps its order, with the middle directory rewritten. */
    EXPECT_EQ(chainDescs(mt),
              (std::vector<std::string>{"page0", kDescGrown, "page2"}));
    const std::vector<uint64_t> after = walkChain(mt.data());
    ASSERT_EQ(after.size(), 3u);
    EXPECT_EQ(after[0], before[0]);
    EXPECT_EQ(after[2], before[2]);
    EXPECT_GE(after[1], sizeBefore);

    /* Directories 0 and 2 still deliver their own tags and pixels. */
    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), "page0", 0x11, 2, 2));
    ASSERT_EQ(TIFFSetDirectory(rd.get(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectFill(rd.get(), 0, 0x22, 2));
    ASSERT_EQ(TIFFSetDirectory(rd.get(), 2), 1);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), "page2", 0x33, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

INSTANTIATE_TEST_SUITE_P(
    DirWrite, MultiDirRewrite, ::testing::Values("wl", "w8l"),
    [](const ::testing::TestParamInfo<const char *> &i)
    { return std::string(i.param[1] == '8' ? "BigTiff" : "Classic"); });

/* ===================================================================
 * TIFFCheckpointDirectory sequences
 * =================================================================== */

/* What a snapshot of the file delivers when reopened read-only. */
void expectSnapshotReads(const std::vector<uint8_t> &bytes,
                         uint32_t writtenStrips)
{
    MemoryTiff snap;
    snap.data() = bytes;
    ErrorCapture cap;
    auto rd = adopt(snap.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(rd.get()), 1u);
    EXPECT_EQ(desc(rd.get()), "checkpointed");
    ASSERT_EQ(TIFFNumberOfStrips(rd.get()), 4u);
    for (uint32_t s = 0; s < 4; s++)
    {
        if (s < writtenStrips)
        {
            EXPECT_GT(TIFFGetStrileByteCount(rd.get(), s), 0u) << "strip " << s;
            ASSERT_NO_FATAL_FAILURE(
                expectFill(rd.get(), s, static_cast<uint8_t>(0xA0 + s), 1));
        }
        else
        {
            /* Not written yet: present in the arrays, but empty. */
            EXPECT_EQ(TIFFGetStrileByteCount(rd.get(), s), 0u) << "strip " << s;
            EXPECT_EQ(TIFFGetStrileOffset(rd.get(), s), 0u) << "strip " << s;
        }
    }
    rd.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST(Checkpoint, EverySnapshotBetweenCheckpointsIsReadable)
{
    /* 4 rows in 4 strips of one row each. */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "checkpointed", 4, 1));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, 0xA0, 1));

    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    const uint64_t off1 = TIFFCurrentDirOffset(tif.get());
    EXPECT_NE(off1, 0u);
    ASSERT_NO_FATAL_FAILURE(expectSnapshotReads(mt.data(), 1));

    /* Writing continues in the same directory after the checkpoint. */
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 1, 0xA1, 1));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 2, 0xA2, 1));
    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    const uint64_t off2 = TIFFCurrentDirOffset(tif.get());
    ASSERT_NO_FATAL_FAILURE(expectSnapshotReads(mt.data(), 3));

    /*
     * The second checkpoint overwrites the first one's IFD in place: the
     * directory data did not grow (the strile arrays were sized for all
     * four strips from the start), so the IFD keeps its offset.
     */
    EXPECT_EQ(off2, off1);

    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 3, 0xA3, 1));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());

    /* The final file delivers everything, still as one directory. */
    ASSERT_NO_FATAL_FAILURE(expectSnapshotReads(mt.data(), 4));
    EXPECT_EQ(walkChain(mt.data()), (std::vector<uint64_t>{off1}));
}

/* ===================================================================
 * Strip growth (TIFFGrowStrips in tif_write.c)
 * =================================================================== */

TEST(StripGrowth, DeclaredHeightAllocatesEveryStripUpFront)
{
    /*
     * With ImageLength declared before the first write, the strile
     * arrays are complete from the start: no growth happens as the
     * scanlines arrive (TIFFGrowStrips only runs when a write reaches
     * past td_nstrips, which a declared height prevents).
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "declared", 4, 1));
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 4u);
    for (uint32_t row = 0; row < 4; row++)
    {
        std::vector<uint8_t> buf(kWidth, static_cast<uint8_t>(0xB0 + row));
        ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, 0), 1)
            << "row " << row;
    }
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());

    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_EQ(TIFFNumberOfStrips(rd.get()), 4u);
    for (uint32_t s = 0; s < 4; s++)
    {
        ASSERT_NO_FATAL_FAILURE(
            expectFill(rd.get(), s, static_cast<uint8_t>(0xB0 + s), 1));
    }
    EXPECT_TRUE(rcap.errors().empty()) << joined(rcap.errors());
}

TEST(StripGrowth, ScanlinesPastTheDeclaredHeightGrowTheImage)
{
    /*
     * With ImageLength declared as 1, each scanline past the end extends
     * the image (TIFFWriteScanline) and TIFFGrowStrips adds the strip:
     * the strip count follows the data.
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "grown", 1, 1));
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 1u);
    for (uint32_t row = 0; row < 4; row++)
    {
        std::vector<uint8_t> buf(kWidth, static_cast<uint8_t>(0xB0 + row));
        ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), row + 1) << "row " << row;
    }
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());

    /* The grown height and every strip reach the file. */
    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(rd.get(), TIFFTAG_IMAGELENGTH, &length), 1);
    EXPECT_EQ(length, 4u);
    ASSERT_EQ(TIFFNumberOfStrips(rd.get()), 4u);
    for (uint32_t s = 0; s < 4; s++)
    {
        ASSERT_NO_FATAL_FAILURE(
            expectFill(rd.get(), s, static_cast<uint8_t>(0xB0 + s), 1));
    }
    EXPECT_TRUE(rcap.errors().empty()) << joined(rcap.errors());
}

TEST(StripGrowth, AppendModeAddsTheNewDirectoryAtTheEnd)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeBase(mt, "wl", "page0", 0x11));
    const size_t sizeBefore = mt.data().size();
    const uint64_t dirBefore = headerDirOffset(mt.data());

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("a", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "appended", 2, 2));
        ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, 0x44, 2));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    }

    /* The new directory and its data land beyond the old end of file. */
    EXPECT_GT(mt.data().size(), sizeBefore);
    const std::vector<uint64_t> offs = walkChain(mt.data());
    ASSERT_EQ(offs.size(), 2u);
    EXPECT_EQ(offs[0], dirBefore);
    EXPECT_GE(offs[1], sizeBefore);
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"page0", "appended"}));

    /* The first directory is untouched, tags and pixels. */
    ErrorCapture cap;
    auto rd = adopt(mt.open("r", cap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), "page0", 0x11, 2, 2));
    ASSERT_EQ(TIFFSetDirectory(rd.get(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectValidImage(rd.get(), "appended", 0x44, 2, 2));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

/* ===================================================================
 * Write-fault sweep over the canonical write sequence
 *
 * The canonical sequence is: open for write, set the fields of a
 * 4x4 image in 4 one-row strips, write the 4 strips, TIFFWriteDirectory,
 * TIFFClose.  A clean run records how many client write and seek calls
 * the sequence takes; the sweep then re-runs it once per call index with
 * that call failing, and requires that the library surfaces the fault
 * (a failing return or a captured error diagnostic) without crashing.
 * =================================================================== */

struct SweepOutcome
{
    bool openFailed = false; /* open() returned nullptr */
    bool callFailed = false; /* some later TIFF call returned failure */
};

/* Run the canonical sequence, tolerating failures; close the handle. */
SweepOutcome runCanonical(MemoryTiff &mt, const char *mode, ErrorCapture &cap)
{
    SweepOutcome out;
    TIFF *tif = mt.open(mode, cap.options());
    if (tif == nullptr)
    {
        out.openFailed = true;
        return out;
    }
    /* TIFFSetField does no I/O; a failure here would be a real surprise. */
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{4}), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t{1}), 1);
    EXPECT_EQ(
        TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE}), 1);
    for (uint32_t s = 0; s < 4; s++)
    {
        std::vector<uint8_t> buf(kWidth, static_cast<uint8_t>(0xC0 + s));
        if (TIFFWriteEncodedStrip(tif, s, buf.data(),
                                  static_cast<tmsize_t>(buf.size())) !=
            static_cast<tmsize_t>(buf.size()))
        {
            out.callFailed = true;
        }
    }
    if (TIFFWriteDirectory(tif) != 1)
    {
        out.callFailed = true;
    }
    TIFFClose(tif);
    return out;
}

enum class FaultKind
{
    write,
    seek
};

struct SweepCase
{
    const char *name;
    const char *mode;
    FaultKind kind;
};

void PrintTo(const SweepCase &c, std::ostream *os) { *os << c.name; }

class FaultSweep : public ::testing::TestWithParam<SweepCase>
{
};

TEST_P(FaultSweep, EveryFaultIndexSurfacesAnErrorWithoutCrashing)
{
    const SweepCase &c = GetParam();

    /* The clean run, to size the sweep. */
    uint64_t cleanWrites;
    uint64_t cleanSeeks;
    {
        MemoryTiff mt;
        ErrorCapture cap;
        const SweepOutcome out = runCanonical(mt, c.mode, cap);
        EXPECT_FALSE(out.openFailed);
        EXPECT_FALSE(out.callFailed);
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
        cleanWrites = mt.writeCalls();
        cleanSeeks = mt.seekCalls();
        /*
         * Pin the traffic of the canonical sequence, so a refactoring
         * that changes the I/O pattern is noticed here and the sweep
         * below keeps covering every index.
         */
        if (std::string(c.mode) == "wl")
        {
            EXPECT_EQ(cleanWrites, 9u);
            EXPECT_EQ(cleanSeeks, 10u);
        }
        else
        {
            EXPECT_EQ(cleanWrites, 8u);
            EXPECT_EQ(cleanSeeks, 9u);
        }
    }

    const uint64_t count =
        c.kind == FaultKind::write ? cleanWrites : cleanSeeks;
    ASSERT_GT(count, 0u);
    for (uint64_t i = 0; i < count; i++)
    {
        SCOPED_TRACE(
            std::string(c.kind == FaultKind::write ? "write" : "seek") +
            " fault at call " + std::to_string(i));
        MemoryTiff mt;
        if (c.kind == FaultKind::write)
        {
            mt.failWritesAfter(i);
        }
        else
        {
            mt.failSeeksAfter(i);
        }
        ErrorCapture cap;
        const SweepOutcome out = runCanonical(mt, c.mode, cap);
        /* The fault surfaces as a failing call or an error diagnostic. */
        EXPECT_TRUE(out.openFailed || out.callFailed || !cap.errors().empty());
    }
}

INSTANTIATE_TEST_SUITE_P(
    DirWrite, FaultSweep,
    ::testing::Values(SweepCase{"ClassicWrite", "wl", FaultKind::write},
                      SweepCase{"ClassicSeek", "wl", FaultKind::seek},
                      SweepCase{"BigTiffWrite", "w8l", FaultKind::write},
                      SweepCase{"BigTiffSeek", "w8l", FaultKind::seek}),
    [](const ::testing::TestParamInfo<SweepCase> &i)
    { return std::string(i.param.name); });

/* ===================================================================
 * Faults during an "r+" grow-field rewrite
 * =================================================================== */

/* What a file left behind by a faulted rewrite can still deliver. */
enum class FileState
{
    original,     /* opens; still the original description and pixels */
    rewritten,    /* opens; the new description, pixels intact */
    corruptedTag, /* opens without diagnostics; pixels intact, but the
                     description is neither the old nor the new value */
    unreadable    /* no directory can be read any more */
};

void PrintTo(FileState s, std::ostream *os)
{
    switch (s)
    {
        case FileState::original:
            *os << "original";
            break;
        case FileState::rewritten:
            *os << "rewritten";
            break;
        case FileState::corruptedTag:
            *os << "corruptedTag";
            break;
        default:
            *os << "unreadable";
            break;
    }
}

FileState classify(const std::vector<uint8_t> &bytes)
{
    MemoryTiff snap;
    snap.data() = bytes;
    ErrorCapture cap;
    auto rd = adopt(snap.open("r", cap.options()));
    if (rd == nullptr)
    {
        return FileState::unreadable;
    }
    const std::string d = desc(rd.get());
    std::vector<uint8_t> buf(size_t{kWidth} * 2, 0xEE);
    const bool pixels =
        TIFFReadEncodedStrip(rd.get(), 0, buf.data(),
                             static_cast<tmsize_t>(buf.size())) ==
            static_cast<tmsize_t>(buf.size()) &&
        std::all_of(buf.begin(), buf.end(),
                    [](uint8_t b) { return b == 0x3C; });
    if (!pixels)
    {
        return FileState::unreadable;
    }
    if (d == kDescBase)
    {
        return FileState::original;
    }
    if (d == kDescGrown)
    {
        return FileState::rewritten;
    }
    return FileState::corruptedTag;
}

/*
 * Run the grow-field rewrite of `original` with the i-th write failing
 * (or cleanly, with faultIndex past the writes it takes), close the
 * handle, and return what the resulting file can still deliver.  The
 * rewrite is TIFFWriteDirectory or, with `relocate`, TIFFRewriteDirectory.
 */
FileState faultedRewrite(const std::vector<uint8_t> &original, bool relocate,
                         uint64_t faultIndex, uint64_t *writesTaken = nullptr)
{
    MemoryTiff mt;
    mt.data() = original;
    ErrorCapture cap;
    TIFF *tif = mt.open("r+", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return FileState::unreadable;
    }
    EXPECT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, kDescGrown), 1);
    mt.failWritesAfter(faultIndex);
    const int wrote =
        relocate ? TIFFRewriteDirectory(tif) : TIFFWriteDirectory(tif);
    TIFFClose(tif); /* must not crash on the faulted handle */
    mt.resetFaults();
    if (writesTaken != nullptr)
    {
        *writesTaken = mt.writeCalls();
    }
    if (wrote != 1) /* every faulted run is diagnosed */
    {
        EXPECT_FALSE(cap.errors().empty());
    }
    else
    {
        EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    }
    return classify(mt.data());
}

TEST(RewriteFault, FaultedInPlaceGrowCorruptsTheTagSilently)
{
    MemoryTiff base;
    ASSERT_NO_FATAL_FAILURE(writeBase(base, "wl", kDescBase, 0x3C));
    const std::vector<uint8_t> original = base.data();

    /*
     * The in-place grow (the directory is at the end of the file, see
     * GrownTagAtTheEndOfFileIsAbsorbedInPlace) takes two writes: the
     * out-of-line tag data, then the IFD entry block over the old one.
     */
    uint64_t cleanWrites = 0;
    EXPECT_EQ(faultedRewrite(original, false, 1000, &cleanWrites),
              FileState::rewritten);
    ASSERT_EQ(cleanWrites, 2u);

    /* A fault in the data write leaves the original file untouched. */
    EXPECT_EQ(faultedRewrite(original, false, 0), FileState::original);

    /*
     * Surprise (silent corruption window): the new, longer tag data is
     * written over the old data *before* the IFD entries are updated.  If
     * the entry write then fails, the old entries survive, still pointing
     * at the old offset with the old count -- which now holds the first
     * bytes of the new value.  The file reopens with no diagnostic at
     * all and delivers a truncated hybrid ImageDescription.
     */
    EXPECT_EQ(faultedRewrite(original, false, 1), FileState::corruptedTag);
}

TEST(RewriteFault, FaultedRelocationDestroysThePreviouslyValidFile)
{
    MemoryTiff base;
    ASSERT_NO_FATAL_FAILURE(writeBase(base, "wl", kDescBase, 0x3C));
    const std::vector<uint8_t> original = base.data();

    /*
     * The relocation path (TIFFRewriteDirectory) takes four writes:
     * zeroing the header's first-IFD pointer, the out-of-line tag data,
     * the IFD entry block at the end of the file, and the relink of the
     * header pointer.
     */
    uint64_t cleanWrites = 0;
    EXPECT_EQ(faultedRewrite(original, true, 1000, &cleanWrites),
              FileState::rewritten);
    ASSERT_EQ(cleanWrites, 4u);

    /* A fault in the unlink write leaves the original file untouched. */
    EXPECT_EQ(faultedRewrite(original, true, 0), FileState::original);

    /*
     * Surprise (data loss window): the directory pointer is zeroed first
     * and relinked only after the new directory is complete.  A fault on
     * any write in between leaves the header pointing at offset 0, and
     * the previously valid file no longer opens at all.
     */
    for (uint64_t i = 1; i < cleanWrites; i++)
    {
        SCOPED_TRACE("write fault at call " + std::to_string(i));
        EXPECT_EQ(faultedRewrite(original, true, i), FileState::unreadable);
    }
}

} // namespace
