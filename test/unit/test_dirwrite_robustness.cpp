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

/* For tif_flags/TIFF_POSTENCODE, td_customValues and the exported
 * _TIFFRewriteField(), under the batch's internal-header ruling. */
#include "tiffiop.h"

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

/* ===================================================================== */
/* Ported plain-C dirwrite programs (gtest consolidation batch 5).  The  */
/* tiffiop.h include is covered by the internal-header ruling: the       */
/* ported cases need struct definitions (tif_flags, td_customValues)     */
/* and the exported _TIFFRewriteField() only.                            */
/* ===================================================================== */

namespace
{

/* ported from test/test_dirwrite_asserts.c
 *
 * DoubleToRational/DoubleToSrational boundary paths.  The numerator and
 * denominator are checked by parsing the IFD by hand: reading the tag
 * back with TIFFGetField() is no use, since a rational with a zero
 * numerator or denominator is read as 0. */

/* Decode a 16- or 32-bit value stored in the byte order of the file. */
uint16_t rat16(bool bigEndian, const uint8_t *p)
{
    return bigEndian ? (uint16_t)((p[0] << 8) | p[1])
                     : (uint16_t)((p[1] << 8) | p[0]);
}

uint32_t rat32(bool bigEndian, const uint8_t *p)
{
    return bigEndian ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                        (uint32_t)p[2] << 8 | (uint32_t)p[3])
                     : ((uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
                        (uint32_t)p[1] << 8 | (uint32_t)p[0]);
}

/* Whether `tag` in the first IFD of the classic TIFF in `data` holds a
 * single (S)RATIONAL written as num/denom. */
::testing::AssertionResult firstIfdRationalIs(const std::vector<uint8_t> &data,
                                              uint16_t tag, uint16_t type,
                                              uint32_t num, uint32_t denom)
{
    if (data.size() < 8)
    {
        return ::testing::AssertionFailure() << "short header";
    }
    bool bigEndian;
    if (data[0] == 'I' && data[1] == 'I')
    {
        bigEndian = false;
    }
    else if (data[0] == 'M' && data[1] == 'M')
    {
        bigEndian = true;
    }
    else
    {
        return ::testing::AssertionFailure() << "bad byte-order mark";
    }
    if (rat16(bigEndian, &data[2]) != 42)
    {
        return ::testing::AssertionFailure() << "not a classic TIFF";
    }
    uint32_t offset = rat32(bigEndian, &data[4]);
    if (offset + 2 > data.size())
    {
        return ::testing::AssertionFailure() << "IFD offset out of range";
    }
    const uint16_t nentries = rat16(bigEndian, &data[offset]);
    for (uint16_t n = 0; n < nentries; n++)
    {
        const size_t entry = offset + 2 + (size_t)n * 12;
        if (entry + 12 > data.size())
        {
            return ::testing::AssertionFailure() << "truncated IFD";
        }
        if (rat16(bigEndian, &data[entry]) != tag)
        {
            continue;
        }
        /* A single (S)RATIONAL is 8 bytes, so it never fits in the entry
         * and the last word is always an offset. */
        if (rat16(bigEndian, &data[entry + 2]) != type ||
            rat32(bigEndian, &data[entry + 4]) != 1)
        {
            return ::testing::AssertionFailure()
                   << "tag " << tag << " is not a single rational";
        }
        const uint32_t valOff = rat32(bigEndian, &data[entry + 8]);
        if (valOff + 8 > data.size())
        {
            return ::testing::AssertionFailure() << "value out of range";
        }
        const uint32_t gotNum = rat32(bigEndian, &data[valOff]);
        const uint32_t gotDenom = rat32(bigEndian, &data[valOff + 4]);
        if (gotNum != num || gotDenom != denom)
        {
            return ::testing::AssertionFailure()
                   << "tag " << tag << " written as " << gotNum << "/"
                   << gotDenom << ", expected " << num << "/" << denom;
        }
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << "tag " << tag << " not found";
}

/* A one-pixel write handle with the basic tags set. */
TiffPtr makeRationalTiff(MemoryTiff &mem, ErrorCapture &cap)
{
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    EXPECT_NE(tif, nullptr);
    if (!tif)
    {
        return tif;
    }
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, (uint32_t)1), 1);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, (uint32_t)1), 1);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, (uint16_t)8), 1);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1), 1);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG,
                           (uint16_t)PLANARCONFIG_CONTIG),
              1);
    return tif;
}

} // namespace

TEST(RationalClamp, LargeResolutionSaturates)
{
    /* value > UINT32_MAX hits the large-value early return in
     * DoubleToRational: the largest numerator over a zero denominator. */
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = makeRationalTiff(mem, cap);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_XRESOLUTION, 1e14), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_YRESOLUTION, 1e14), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
    EXPECT_TRUE(firstIfdRationalIs(mem.data(), TIFFTAG_XRESOLUTION,
                                   TIFF_RATIONAL, 0xFFFFFFFFU, 0));
    EXPECT_TRUE(firstIfdRationalIs(mem.data(), TIFFTAG_YRESOLUTION,
                                   TIFF_RATIONAL, 0xFFFFFFFFU, 0));
}

TEST(RationalClamp, TinyResolutionSaturates)
{
    /* A value near zero hits the too-small early return: a zero numerator
     * over the largest denominator. */
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = makeRationalTiff(mem, cap);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_XRESOLUTION, 1e-20), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
    EXPECT_TRUE(firstIfdRationalIs(mem.data(), TIFFTAG_XRESOLUTION,
                                   TIFF_RATIONAL, 0, 0xFFFFFFFFU));
}

TEST(RationalClamp, LargeSrationalSaturates)
{
    /* value > INT32_MAX hits the large-value early return in
     * DoubleToSrational, via a custom TIFF_SRATIONAL field. */
    static const TIFFFieldInfo srfi = {
        65001,        1, 1, TIFF_SRATIONAL,
        FIELD_CUSTOM, 1, 0, const_cast<char *>("TestSRat")};
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = makeRationalTiff(mem, cap);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), &srfi, 1), 0);
        ASSERT_EQ(TIFFSetField(tif.get(), (uint32_t)65001, (double)3e9), 1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }
    EXPECT_TRUE(
        firstIfdRationalIs(mem.data(), 65001, TIFF_SRATIONAL, 0x7FFFFFFFU, 0));
}

TEST(RationalClamp, CustomTypeNotypeRejected)
{
    /* White-box probe: inject TIFF_NOTYPE into a registered custom
     * field's info pointer; TIFFWriteCustomDirectory() must fail without
     * touching the caller's offset (from the MR !1043 review). */
    static TIFFFieldInfo info = {
        65000,        1, 1, TIFF_LONG,
        FIELD_CUSTOM, 1, 0, const_cast<char *>("Probe")};
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), &info, 1), 0);
    ASSERT_EQ(TIFFSetField(tif.get(), (uint32_t)65000, (uint32_t)7), 1);
    const TIFFField *original = tif->tif_dir.td_customValues[0].info;
    TIFFField modified = *original;
    modified.field_type = TIFF_NOTYPE;
    tif->tif_dir.td_customValues[0].info = &modified;
    uint64_t offset = UINT64_MAX;
    const int rc = TIFFWriteCustomDirectory(tif.get(), &offset);
    tif->tif_dir.td_customValues[0].info = original;
    EXPECT_EQ(rc, 0);
    EXPECT_EQ(offset, UINT64_MAX);
}

/* ported from test/rewrite_tag.c: _TIFFRewriteField(). */

TEST(RewriteField, PackBitsStripRewrite)
{
    /* Writing a strip of a PackBits file opened "r+" rewrites it in
     * place through the rewrite path. */
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits codec not configured";
    }
    constexpr uint32_t kW = 10;
    constexpr int kL = 20;
    MemoryTiff mem;
    ErrorCapture cap;
    unsigned char buf[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kL), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        for (int i = 0; i < kL; i++)
        {
            ASSERT_NE(TIFFWriteEncodedStrip(t, (uint32_t)i, buf, 10), 0);
        }
    }
    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    buf[3] = 17;
    buf[6] = 12;
    ASSERT_NE(TIFFWriteEncodedStrip(tif.get(), 6, buf, 10), 0);
}

namespace
{

/* One _TIFFRewriteField() configuration: write a PackBits image, rewrite
 * the strip offsets and byte counts as TIFF_LONG8 values based at
 * `baseValue`, and read them back. */
void runRewriteField(const char *mode, uint32_t width, int length,
                     uint64_t baseValue)
{
    MemoryTiff mem;
    ErrorCapture cap;
    std::vector<unsigned char> buf(width, 0);
    {
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, width), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, length), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        for (int i = 0; i < length; i++)
        {
            ASSERT_NE(TIFFWriteScanline(t, buf.data(), (uint32_t)i, 0), -1);
        }
    }
    {
        TiffPtr tif = adopt(mem.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        uint64_t *rowoffset = nullptr;
        uint64_t *rowbytes = nullptr;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_STRIPOFFSETS, &rowoffset), 1);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_STRIPBYTECOUNTS, &rowbytes), 1);

        std::vector<uint64_t> updRowoffset((size_t)length);
        for (int i = 0; i < length; i++)
        {
            updRowoffset[(size_t)i] = baseValue + (uint32_t)i * width;
        }
        ASSERT_EQ(_TIFFRewriteField(t, TIFFTAG_STRIPOFFSETS, TIFF_LONG8, length,
                                    updRowoffset.data()),
                  1)
            << "can't rewrite StripOffsets";

        std::vector<uint64_t> updBytecount((size_t)length);
        for (int i = 0; i < length; i++)
        {
            updBytecount[(size_t)i] = 100 + (uint64_t)i * width;
        }
        ASSERT_EQ(_TIFFRewriteField(t, TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG8,
                                    length, updBytecount.data()),
                  1)
            << "can't rewrite StripByteCounts";
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    uint64_t *rowoffset = nullptr;
    uint64_t *rowbytes = nullptr;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_STRIPOFFSETS, &rowoffset), 1);
    for (int i = 0; i < length; i++)
    {
        ASSERT_EQ(rowoffset[i], baseValue + (uint32_t)i * width)
            << "StripOffsets[" << i << "]";
    }
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_STRIPBYTECOUNTS, &rowbytes), 1);
    for (int i = 0; i < length; i++)
    {
        ASSERT_EQ(rowbytes[i], 100 + (uint64_t)i * width)
            << "StripByteCounts[" << i << "]";
    }
}

} // namespace

TEST(RewriteField, OffsetsAndByteCountsAllConfigurations)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits codec not configured";
    }
    struct Config
    {
        const char *name;
        const char *mode;
        uint32_t width;
        int length;
        uint64_t baseValue;
    };
    /* The eight configurations of rewrite_tag.c: fairly normal use,
     * values fitting in the directory entry, values above 4 bytes
     * (BigTIFF only, offsets around 0x6000000000), and LONG
     * StripByteCounts forced by width 65536. */
    const Config kConfigs[] = {
        {"classic", "w4", 10, 10, 100},
        {"bigtiff", "w8", 10, 10, 100},
        {"classic fits in entry", "w4", 10, 1, 100},
        {"bigtiff fits in entry", "w8", 10, 1, 100},
        {"bigtiff large values", "w8", 10, 1000, 0x6000000000ULL},
        {"bigtiff large value in entry", "w8", 10, 1, 0x6000000000ULL},
        {"long bytecounts in entry", "w4", 65536, 1, 100},
        {"long bytecounts", "w4", 65536, 2, 100},
    };
    for (const Config &c : kConfigs)
    {
        SCOPED_TRACE(c.name);
        ASSERT_NO_FATAL_FAILURE(
            runRewriteField(c.mode, c.width, c.length, c.baseValue));
    }
}

/* ported from test/test_postencode_dir_switch.c
 *
 * A scanline write left pending on one directory is dropped when another
 * directory is read, instead of being finalized later with the codec
 * state of the new directory. */
TEST(PostencodeDirSwitch, PendingStripIsDroppedOnDirectorySwitch)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    constexpr int kW = 16;
    constexpr int kH = 16;
    MemoryTiff mem;
    ErrorCapture cap;
    unsigned char buf[kW * kH];

    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        for (int dir = 0; dir < 2; dir++)
        {
            memset(buf, 0x10 * (dir + 1), sizeof(buf));
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kW), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kH), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kH), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_LZW), 1);
            ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, buf, sizeof(buf)),
                      (tmsize_t)sizeof(buf));
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }
    }

    auto checkDir1 = [&](TIFF *t) -> ::testing::AssertionResult
    {
        unsigned char rd[kW * kH];
        if (TIFFReadEncodedStrip(t, 0, rd, sizeof(rd)) != (tmsize_t)sizeof(rd))
        {
            return ::testing::AssertionFailure()
                   << "TIFFReadEncodedStrip() of directory 1 failed";
        }
        for (size_t i = 0; i < sizeof(rd); i++)
        {
            if (rd[i] != 0x20)
            {
                return ::testing::AssertionFailure()
                       << "directory 1 byte " << i << " is " << (int)rd[i]
                       << ", expected 0x20";
            }
        }
        return ::testing::AssertionSuccess();
    };

    {
        TiffPtr tif = adopt(mem.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        /* The first scanline of directory 0 leaves the strip pending. */
        unsigned char line[kW];
        memset(line, 0x55, sizeof(line));
        ASSERT_EQ(TIFFWriteScanline(t, line, 0, 0), 1);
        ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
        /* The regression's core: the pending-encode flag must be gone. */
        EXPECT_EQ(t->tif_flags & TIFF_POSTENCODE, 0u)
            << "TIFF_POSTENCODE still set after TIFFSetDirectory()";
        ASSERT_TRUE(checkDir1(t));
        ASSERT_EQ(TIFFRewriteDirectory(t), 1);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    ASSERT_TRUE(checkDir1(tif.get()));
}

/* ported from test/test_write_seek_failure.c
 *
 * A failed SEEK_END in TIFFLinkDirectory() and when appending a custom
 * directory in TIFFWriteDirectorySec() must be reported without changing
 * the in-memory file, and a retry after the transient error succeeds. */

namespace
{

constexpr size_t kSeekFailBufferSize = 4096;

struct SeekFailFile
{
    uint8_t bytes[kSeekFailBufferSize];
    toff_t offset;
    toff_t size;
    /* Nonzero: fail the n-th SEEK_END call from now (1 = the next). */
    int failNextSeekToEnd;
    int observedSeekFailure;
    /* SEEK_END calls, failed ones included. */
    int seekToEndCalls;
};

tmsize_t seekFailRead(thandle_t handle, void *buffer, tmsize_t size)
{
    SeekFailFile *file = (SeekFailFile *)handle;
    if (size <= 0 || file->offset >= file->size)
    {
        return 0;
    }
    toff_t available = file->size - file->offset;
    if ((toff_t)size > available)
    {
        size = (tmsize_t)available;
    }
    memcpy(buffer, file->bytes + file->offset, (size_t)size);
    file->offset += (toff_t)size;
    return size;
}

tmsize_t seekFailWrite(thandle_t handle, void *buffer, tmsize_t size)
{
    SeekFailFile *file = (SeekFailFile *)handle;
    if (size < 0 || file->offset > (toff_t)kSeekFailBufferSize ||
        (toff_t)size > (toff_t)kSeekFailBufferSize - file->offset)
    {
        return 0;
    }
    memcpy(file->bytes + file->offset, buffer, (size_t)size);
    file->offset += (toff_t)size;
    if (file->offset > file->size)
    {
        file->size = file->offset;
    }
    return size;
}

toff_t seekFailSeek(thandle_t handle, toff_t offset, int whence)
{
    SeekFailFile *file = (SeekFailFile *)handle;
    toff_t base;
    if (whence == SEEK_END)
    {
        file->seekToEndCalls++;
        if (file->failNextSeekToEnd && --file->failNextSeekToEnd == 0)
        {
            file->observedSeekFailure = 1;
            return (toff_t)-1;
        }
    }
    if (whence == SEEK_SET)
    {
        base = 0;
    }
    else if (whence == SEEK_CUR)
    {
        base = file->offset;
    }
    else if (whence == SEEK_END)
    {
        base = file->size;
    }
    else
    {
        return (toff_t)-1;
    }
    if (offset > (toff_t)kSeekFailBufferSize ||
        base > (toff_t)kSeekFailBufferSize - offset)
    {
        return (toff_t)-1;
    }
    file->offset = base + offset;
    return file->offset;
}

int seekFailClose(thandle_t) { return 0; }

toff_t seekFailSize(thandle_t handle) { return ((SeekFailFile *)handle)->size; }

int seekFailMap(thandle_t, void **, toff_t *) { return 0; }

void seekFailUnmap(thandle_t, void *, toff_t) {}

TiffPtr openSeekFailFile(SeekFailFile &file, const char *name, const char *mode,
                         TIFFOpenOptions *opts = nullptr)
{
    return adopt(TIFFClientOpenExt(
        name, mode, (thandle_t)&file, seekFailRead, seekFailWrite, seekFailSeek,
        seekFailClose, seekFailSize, seekFailMap, seekFailUnmap, opts));
}

void setSeekFailFields(TIFF *tif)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1U), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1U), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1U), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
}

void runSeekFailureMainDirectory(const char *mode)
{
    SeekFailFile file = {{0}, 0, 0, 0, 0, 0};
    TiffPtr tif = openSeekFailFile(file, "seek-failure", mode);
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    ASSERT_NO_FATAL_FAILURE(setSeekFailFields(t));
    ASSERT_EQ(TIFFWriteDirectory(t), 1);
    ASSERT_NO_FATAL_FAILURE(setSeekFailFields(t));

    const toff_t sizeBeforeFailure = file.size;
    file.failNextSeekToEnd = 1;
    EXPECT_EQ(TIFFWriteDirectory(t), 0)
        << "TIFFWriteDirectory() ignored a failed seek";
    EXPECT_TRUE(file.observedSeekFailure);
    EXPECT_EQ(file.size, sizeBeforeFailure)
        << "the failed seek changed the output";

    EXPECT_EQ(TIFFWriteDirectory(t), 1)
        << "the TIFFWriteDirectory() retry failed";
}

void runSeekFailureCustomDirectory(const char *mode)
{
    SeekFailFile file = {{0}, 0, 0, 0, 0, 0};
    TiffPtr tif = openSeekFailFile(file, "seek-failure-custom", mode);
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    /* The pixel lets TIFFSetDirectory() read the main directory back. */
    uint8_t pixel = 0;
    ASSERT_NO_FATAL_FAILURE(setSeekFailFields(t));
    ASSERT_EQ(TIFFWriteScanline(t, &pixel, 0, 0), 1);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);

    ASSERT_EQ(TIFFCreateEXIFDirectory(t), 0);
    ASSERT_EQ(TIFFSetField(t, EXIFTAG_EXPOSURETIME, 0.5), 1);

    const toff_t sizeBeforeFailure = file.size;
    uint64_t diroff = 0;
    file.failNextSeekToEnd = 1;
    EXPECT_EQ(TIFFWriteCustomDirectory(t, &diroff), 0)
        << "TIFFWriteCustomDirectory() ignored a failed seek";
    EXPECT_TRUE(file.observedSeekFailure);
    EXPECT_EQ(file.size, sizeBeforeFailure)
        << "the failed seek changed the output";

    ASSERT_EQ(TIFFWriteCustomDirectory(t, &diroff), 1)
        << "the TIFFWriteCustomDirectory() retry failed";
    EXPECT_NE(diroff, 0u);

    /* Back to the main directory, so that TIFFClose() does not try to
     * rewrite the EXIF directory as one in the main IFD chain. */
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
}

} // namespace

TEST(WriteSeekFailure, MainDirectoryClassic)
{
    runSeekFailureMainDirectory("w");
}

TEST(WriteSeekFailure, MainDirectoryBigTiff)
{
    runSeekFailureMainDirectory("w8");
}

TEST(WriteSeekFailure, CustomDirectoryClassic)
{
    runSeekFailureCustomDirectory("w");
}

TEST(WriteSeekFailure, CustomDirectoryBigTiff)
{
    runSeekFailureCustomDirectory("w8");
}

/* ported from test/defer_strile_writing.c
 *
 * TIFFDeferStrileArrayWriting() and TIFFForceStrileArrayWriting() over
 * two directories, with the data written after both IFDs.  Every check
 * was an assert() in the C program and vanished under NDEBUG; they are
 * all real assertions here. */

namespace
{

void runDeferStrileWriting(const char *mode, bool tiled, int height)
{
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, height), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        if (tiled)
        {
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILEWIDTH, 16), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, 16), 1);
        }
        else
        {
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        }
        ASSERT_EQ(TIFFDeferStrileArrayWriting(t), 1);
        ASSERT_EQ(TIFFWriteCheck(t, tiled, "test"), 1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);

        /* A second, one-pixel directory. */
        TIFFFreeDirectory(t);
        TIFFCreateDirectory(t);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SUBFILETYPE, FILETYPE_PAGE), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        ASSERT_EQ(TIFFDeferStrileArrayWriting(t), 1);
        ASSERT_EQ(TIFFWriteCheck(t, 0, "test"), 1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);

        /* Force writing of the strile arrays of both directories. */
        ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
        ASSERT_EQ(TIFFForceStrileArrayWriting(t), 1);
        ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
        ASSERT_EQ(TIFFForceStrileArrayWriting(t), 1);

        /* Now write data on the first directory. */
        ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
        if (tiled)
        {
            for (int j = 0; j < (height + 15) / 16; j++)
            {
                unsigned char tilebuffer[256];
                memset(tilebuffer, (unsigned char)j, 256);
                ASSERT_EQ(TIFFWriteEncodedTile(t, (uint32_t)j, tilebuffer, 256),
                          256);
            }
        }
        else
        {
            for (int i = 0; i < height; i++)
            {
                unsigned char c = (unsigned char)i;
                ASSERT_EQ(TIFFWriteEncodedStrip(t, (uint32_t)i, &c, 1), 1);
                if (i == 1 && height > 100000)
                {
                    i = height - 2;
                }
            }
        }
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    if (tiled)
    {
        for (int j = 0; j < (height + 15) / 16; j++)
        {
            for (int retry = 0; retry < 2; retry++)
            {
                unsigned char tilebuffer[256];
                const unsigned char expected = (unsigned char)j;
                memset(tilebuffer, 0, 256);
                ASSERT_EQ(TIFFReadEncodedTile(t, (uint32_t)j, tilebuffer, 256),
                          256);
                ASSERT_EQ(tilebuffer[0], expected) << "tile " << j;
                ASSERT_EQ(tilebuffer[255], expected) << "tile " << j;
            }
        }
    }
    else
    {
        for (int j = 0; j < height; j++)
        {
            for (int retry = 0; retry < 2; retry++)
            {
                unsigned char c = 0;
                ASSERT_EQ(TIFFReadEncodedStrip(t, (uint32_t)j, &c, 1), 1);
                ASSERT_EQ(c, (unsigned char)j) << "line " << j;
            }
        }
    }
}

} // namespace

TEST(DeferStrileWriting, AllConfigurations)
{
    for (const bool tiled : {false, true})
    {
        SCOPED_TRACE(tiled ? "tiled" : "striped");
        struct Run
        {
            const char *mode;
            int height;
        };
        for (const Run &r : {Run{"w", 1}, {"w", 10}, {"w8", 1}, {"wD", 1}})
        {
            SCOPED_TRACE(std::string(r.mode) + " height " +
                         std::to_string(r.height));
            ASSERT_NO_FATAL_FAILURE(
                runDeferStrileWriting(r.mode, tiled, r.height));
        }
    }
}

/* ===================================================================== */
/* Regression tests for #970, #1003, #1001 and #979.                     */
/* ===================================================================== */

namespace
{

/* Whether any of `msgs` is a diagnostic of `module` containing `phrase`. */
bool anyDiag(const std::vector<std::string> &msgs, const std::string &module,
             const std::string &phrase)
{
    return std::any_of(
        msgs.begin(), msgs.end(), [&](const std::string &m)
        { return static_cast<bool>(isDiag(m, module, {phrase})); });
}

/* Write a kWidth x 2 image, one strip, to `mem` with the given mode. */
void writeTwoRowImage(MemoryTiff &mem, ErrorCapture &cap, const char *mode)
{
    TiffPtr tif = adopt(mem.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "rewrite", 2, 2));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, 0x5A, 2));
}

/* #970: _TIFFRewriteField() of a tag that is not in the directory must
 * report it, stop at the end of the directory and change nothing. */
class RewriteFieldAbsent : public ::testing::TestWithParam<const char *>
{
};

TEST_P(RewriteFieldAbsent, IsReportedAndLeavesTheFileUnchanged)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeTwoRowImage(mem, cap, GetParam()));
    const std::vector<uint8_t> before = mem.data();

    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint32_t value = 0xDEADBEEF;
    EXPECT_EQ(
        _TIFFRewriteField(tif.get(), TIFFTAG_COPYRIGHT, TIFF_LONG, 1, &value),
        0);
    EXPECT_TRUE(anyDiag(cap.errors(), "TIFFResetField", "Could not find tag"))
        << joined(cap.errors());
    EXPECT_FALSE(anyDiag(cap.errors(), "TIFFResetField", "Can not read"))
        << "the scan read past the directory:\n"
        << joined(cap.errors());
    tif.reset();
    EXPECT_EQ(mem.data(), before);
}

INSTANTIATE_TEST_SUITE_P(Formats, RewriteFieldAbsent,
                         ::testing::Values("w", "w8", "wb", "w8b"));

/* Little-endian 16- and 32-bit stores, for building a file by hand. */
void put16(std::vector<uint8_t> &f, size_t at, uint16_t v)
{
    f[at] = (uint8_t)(v & 0xff);
    f[at + 1] = (uint8_t)(v >> 8);
}

void put32(std::vector<uint8_t> &f, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++)
    {
        f[at + (size_t)i] = (uint8_t)(v >> (8 * i));
    }
}

TEST(RewriteFieldAbsent, TagNumberInDataAfterTheDirectoryIsNotMatched)
{
    /* #970: one 64-byte strip directly follows a six-entry IFD, and bytes
     * 8-9 of the strip hold the tag number of Copyright, which is not in
     * the IFD.  The scan used to run past the IFD into the strip, take
     * those bytes for a Copyright entry and patch the pixel data. */
    constexpr uint16_t kEntries = 6;
    constexpr uint32_t kIfd = 8;
    constexpr uint32_t kStrip = kIfd + 2 + kEntries * 12 + 4;
    constexpr uint32_t kW = 64;
    std::vector<uint8_t> f(kStrip + kW, 0);
    f[0] = 'I';
    f[1] = 'I';
    put16(f, 2, 42);
    put32(f, 4, kIfd);
    put16(f, kIfd, kEntries);
    const struct
    {
        uint16_t tag, type;
        uint32_t count, value;
    } entries[kEntries] = {{TIFFTAG_IMAGEWIDTH, TIFF_SHORT, 1, kW},
                           {TIFFTAG_IMAGELENGTH, TIFF_SHORT, 1, 1},
                           {TIFFTAG_BITSPERSAMPLE, TIFF_SHORT, 1, 8},
                           {TIFFTAG_STRIPOFFSETS, TIFF_LONG, 1, kStrip},
                           {TIFFTAG_ROWSPERSTRIP, TIFF_SHORT, 1, 1},
                           {TIFFTAG_STRIPBYTECOUNTS, TIFF_LONG, 1, kW}};
    for (size_t i = 0; i < kEntries; i++)
    {
        const size_t e = kIfd + 2 + i * 12;
        put16(f, e, entries[i].tag);
        put16(f, e + 2, entries[i].type);
        put32(f, e + 4, entries[i].count);
        put32(f, e + 8, entries[i].value);
    }
    for (uint32_t i = 0; i < kW; i++)
    {
        f[kStrip + i] = (uint8_t)(i * 4);
    }
    put16(f, kStrip + 8, TIFFTAG_COPYRIGHT);

    MemoryTiff mem;
    mem.data() = f;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint32_t value = 0xDEADBEEF;
    EXPECT_EQ(
        _TIFFRewriteField(tif.get(), TIFFTAG_COPYRIGHT, TIFF_LONG, 1, &value),
        0);
    EXPECT_TRUE(anyDiag(cap.errors(), "TIFFResetField", "Could not find tag"))
        << joined(cap.errors());
    tif.reset();
    EXPECT_EQ(mem.data(), f) << "bytes after the directory were patched";
}

/* #1003: a custom directory with no fields cannot be written, and the
 * error must say why instead of reporting an allocation failure. */
TEST(CustomDirectoryEmpty, IsRejectedWithAClearError)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_NO_FATAL_FAILURE(setImage(t, "main", 1, 1));
    ASSERT_NO_FATAL_FAILURE(writeFill(t, 0, 0x11, 1));
    ASSERT_EQ(TIFFWriteDirectory(t), 1);

    ASSERT_EQ(TIFFCreateEXIFDirectory(t), 0);
    uint64_t diroff = 0;
    EXPECT_EQ(TIFFWriteCustomDirectory(t, &diroff), 0);
    EXPECT_EQ(diroff, 0u);
    EXPECT_TRUE(anyDiag(cap.errors(), "TIFFWriteDirectorySec", "no entries"))
        << joined(cap.errors());
    EXPECT_FALSE(anyDiag(cap.errors(), "TIFFWriteDirectorySec", "memory"))
        << joined(cap.errors());

    /* Back to the main directory, so that TIFFClose() does not try to
     * write the EXIF directory as a main IFD. */
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
}

/* #1001: a failing SEEK_END in TIFFCheckpointDirectory() and
 * TIFFAppendToStrip(). */

/* Fields of a kWidth x 2 image with one row per strip. */
void setTwoStripFields(TIFF *tif)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif, "seek", 2, 1));
}

/* Reopen `file` for reading and check both strips of a two-strip image. */
void expectTwoStrips(SeekFailFile &file, uint8_t fill0, uint8_t fill1)
{
    file.offset = 0;
    file.failNextSeekToEnd = 0;
    ErrorCapture cap;
    TiffPtr tif = openSeekFailFile(file, "reread", "r", cap.options());
    ASSERT_NE(tif, nullptr) << joined(cap.errors());
    expectFill(tif.get(), 0, fill0, 1);
    expectFill(tif.get(), 1, fill1, 1);
}

/* The number of SEEK_END calls made by TIFFCheckpointDirectory() after
 * writing strip 0 of a two-strip image. */
int checkpointSeekToEndCalls(const char *mode)
{
    static SeekFailFile file;
    file = SeekFailFile{};
    ErrorCapture cap;
    TiffPtr tif = openSeekFailFile(file, "count", mode, cap.options());
    EXPECT_NE(tif, nullptr);
    if (!tif)
    {
        return 0;
    }
    setTwoStripFields(tif.get());
    writeFill(tif.get(), 0, 0x21, 1);
    const int before = file.seekToEndCalls;
    EXPECT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    return file.seekToEndCalls - before;
}

class SeekToEndFailure : public ::testing::TestWithParam<const char *>
{
};

TEST_P(SeekToEndFailure, CheckpointReportsTheFailedSeek)
{
    /* The last SEEK_END of TIFFCheckpointDirectory() is its own; the
     * earlier ones place and link the directory. */
    const int calls = checkpointSeekToEndCalls(GetParam());
    ASSERT_GE(calls, 1);

    static SeekFailFile file;
    file = SeekFailFile{};
    ErrorCapture cap;
    {
        TiffPtr tif = openSeekFailFile(file, "ckpt", GetParam(), cap.options());
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setTwoStripFields(t));
        ASSERT_NO_FATAL_FAILURE(writeFill(t, 0, 0x21, 1));
        file.failNextSeekToEnd = calls;
        EXPECT_EQ(TIFFCheckpointDirectory(t), 0)
            << "TIFFCheckpointDirectory() ignored a failed seek";
        EXPECT_TRUE(file.observedSeekFailure);
        EXPECT_TRUE(
            anyDiag(cap.errors(), "TIFFCheckpointDirectory", "Seek error"))
            << joined(cap.errors());

        /* Writing continues normally after the transient failure. */
        ASSERT_NO_FATAL_FAILURE(writeFill(t, 1, 0x22, 1));
    }
    ASSERT_NO_FATAL_FAILURE(expectTwoStrips(file, 0x21, 0x22));
}

TEST_P(SeekToEndFailure, NewStripReportsTheFailedSeekAndKeepsNoOffset)
{
    static SeekFailFile file;
    file = SeekFailFile{};
    ErrorCapture cap;
    {
        TiffPtr tif =
            openSeekFailFile(file, "append", GetParam(), cap.options());
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setTwoStripFields(t));

        uint8_t row[kWidth];
        memset(row, 0x31, sizeof(row));
        file.failNextSeekToEnd = 1;
        EXPECT_EQ(TIFFWriteEncodedStrip(t, 0, row, sizeof(row)), -1);
        EXPECT_TRUE(file.observedSeekFailure);
        EXPECT_TRUE(anyDiag(cap.errors(), "TIFFAppendToStrip", "Seek error"))
            << joined(cap.errors());
        EXPECT_FALSE(anyDiag(cap.errors(), "TIFFAppendToStrip", "Maximum"))
            << joined(cap.errors());
        EXPECT_EQ(TIFFGetStrileOffset(t, 0), 0u)
            << "the failed seek result was stored as the strip offset";

        /* The directory can still be written once both strips are. */
        ASSERT_NO_FATAL_FAILURE(writeFill(t, 0, 0x31, 1));
        ASSERT_NO_FATAL_FAILURE(writeFill(t, 1, 0x32, 1));
    }
    ASSERT_NO_FATAL_FAILURE(expectTwoStrips(file, 0x31, 0x32));
}

TEST_P(SeekToEndFailure, RelocatingAnInPlaceRewriteReportsTheFailedSeek)
{
    /* A strip rewritten in place ("r+") that outgrows its old space is
     * moved to the end of the file; the seek to the end fails. */
    static SeekFailFile file;
    file = SeekFailFile{};
    ErrorCapture cap;
    {
        TiffPtr tif =
            openSeekFailFile(file, "inplace", GetParam(), cap.options());
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "inplace", 2, 2));
        ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, 0x41, 2));
    }
    file.offset = 0;
    uint64_t oldOffset = 0;
    {
        TiffPtr tif = openSeekFailFile(file, "inplace", "r+", cap.options());
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        oldOffset = TIFFGetStrileOffset(t, 0);
        ASSERT_NE(oldOffset, 0u);

        uint8_t part[kWidth * 2];
        memset(part, 0x42, sizeof(part));
        /* Half the old size: rewritten in place. */
        ASSERT_EQ(TIFFWriteRawStrip(t, 0, part, kWidth), (tmsize_t)kWidth);
        EXPECT_EQ(TIFFGetStrileOffset(t, 0), oldOffset);

        /* Past the old size: the strip has to move. */
        file.failNextSeekToEnd = 1;
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, part, sizeof(part)), -1);
        EXPECT_TRUE(file.observedSeekFailure);
        EXPECT_TRUE(anyDiag(cap.errors(), "TIFFAppendToStrip", "Seek error"))
            << joined(cap.errors());
        EXPECT_EQ(TIFFGetStrileOffset(t, 0), oldOffset);
        EXPECT_EQ(TIFFGetStrileByteCount(t, 0), (uint64_t)kWidth);
    }

    file.offset = 0;
    TiffPtr tif = openSeekFailFile(file, "inplace", "r", cap.options());
    ASSERT_NE(tif, nullptr);
    /* The directory was written and the strip is where it was.  (The
     * reader replaces the short byte count with the expected one.) */
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), oldOffset);
}

INSTANTIATE_TEST_SUITE_P(Formats, SeekToEndFailure,
                         ::testing::Values("w", "w8"));

/* #1001: a strip moved to the end of the file is copied using its byte
 * count, which an "r+" file supplies.  The reader replaces bad byte counts
 * only for uncompressed images with more than two strips, or with one
 * strip, so a compressed two-tile file keeps whatever count it has. */
constexpr uint32_t kTileSide = 16;
constexpr tmsize_t kTileBytes = kTileSide * kTileSide;

/* Write a little-endian BigTIFF with two PackBits raw tiles, then store
 * tile1ByteCount as the byte count of tile 1, as a crafted file could. */
void writeTwoTileFile(MemoryTiff &mem, ErrorCapture &cap,
                      uint64_t tile1ByteCount)
{
    {
        TiffPtr tif = adopt(mem.open("w8l", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 2 * kTileSide));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kTileSide));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_TILEWIDTH, kTileSide));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_TILELENGTH, kTileSide));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1));
        ASSERT_TRUE(
            TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG));
        ASSERT_TRUE(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS));
        std::vector<uint8_t> tile((size_t)kTileBytes, 0x11);
        ASSERT_EQ(TIFFWriteRawTile(t, 0, tile.data(), kTileBytes), kTileBytes);
        std::fill(tile.begin(), tile.end(), 0x22);
        ASSERT_EQ(TIFFWriteRawTile(t, 1, tile.data(), kTileBytes), kTileBytes);
    }

    /* Point TileByteCounts at a new LONG8 array {kTileBytes, count}. */
    std::vector<uint8_t> &d = mem.data();
    auto get = [&d](size_t off, int n)
    {
        uint64_t v = 0;
        for (int i = n - 1; i >= 0; i--)
        {
            v = (v << 8) | d[off + (size_t)i];
        }
        return v;
    };
    auto put = [&d](size_t off, int n, uint64_t v)
    {
        for (int i = 0; i < n; i++, v >>= 8)
        {
            d[off + (size_t)i] = (uint8_t)v;
        }
    };
    ASSERT_GE(d.size(), 16u);
    const size_t ifd = (size_t)get(8, 8);
    ASSERT_LE(ifd + 8, d.size());
    const uint64_t n = get(ifd, 8);
    for (uint64_t i = 0; i < n; i++)
    {
        const size_t e = ifd + 8 + (size_t)i * 20;
        ASSERT_LE(e + 20, d.size());
        if (get(e, 2) == TIFFTAG_TILEBYTECOUNTS)
        {
            const size_t array = d.size();
            d.resize(array + 16);
            put(array, 8, (uint64_t)kTileBytes);
            put(array + 8, 8, tile1ByteCount);
            put(e + 2, 2, TIFF_LONG8);
            put(e + 4, 8, 2);
            put(e + 12, 8, array);
            return;
        }
    }
    FAIL() << "no TileByteCounts entry";
}

/* Rewrite tile 0 in place, then write tile 1, whose byte count from the
 * file is bogus.  Moving tile 1 must fail with the given error before
 * anything is changed or written. */
void expectTile1RelocationRejected(uint64_t tile1ByteCount, const char *phrase)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeTwoTileFile(mem, cap, tile1ByteCount));

    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr) << joined(cap.errors());
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFGetStrileByteCount(t, 1), tile1ByteCount);
    const uint64_t offset1 = TIFFGetStrileOffset(t, 1);

    std::vector<uint8_t> tile((size_t)kTileBytes, 0x33);
    ASSERT_EQ(TIFFWriteRawTile(t, 0, tile.data(), kTileBytes), kTileBytes)
        << joined(cap.errors());
    const size_t size = mem.data().size();
    EXPECT_EQ(TIFFWriteRawTile(t, 1, tile.data(), kTileBytes), -1);
    EXPECT_TRUE(anyDiag(cap.errors(), "TIFFAppendToStrip", phrase))
        << joined(cap.errors());
    EXPECT_EQ(mem.data().size(), size);
    EXPECT_EQ(TIFFGetStrileOffset(t, 1), offset1);
    EXPECT_EQ(TIFFGetStrileByteCount(t, 1), tile1ByteCount);
}

TEST(RelocateCorruptByteCount, SizeSumWrapsAroundAndBack)
{
    /* offsetWrite + count wraps around, and adding the tile's size takes
     * the sum back above offsetWrite. */
    expectTile1RelocationRejected(UINT64_MAX - 100,
                                  "Maximum TIFF file size exceeded");
}

TEST(RelocateCorruptByteCount, ByteCountPastEndOfFile)
{
    /* The count fits in the file size arithmetic but runs past the end of
     * the file.  Copying it read back the data just written, so the file
     * grew until the disk was full when the gap to the end of the file
     * was at least the 1 MiB copy buffer. */
    expectTile1RelocationRejected((uint64_t)1 << 40, "runs past the end");
}

/* #979: TIFFCheckpointDirectory() while a strip or tile is partly written.
 * The rest of the strip must not be appended after the checkpointed
 * directory, which would leave the directory inside the strip. */

constexpr uint32_t kCkptWidth = 64;
/* Enough incompressible rows for zlib to emit output mid-strip. */
constexpr uint32_t kCkptRows = 1024;

/* Row y of the test image: incompressible bytes, so that a codec flushes
 * output for every row. */
std::vector<uint8_t> ckptRow(uint32_t y)
{
    std::vector<uint8_t> row(kCkptWidth);
    uint32_t state = 0x9E3779B9u * (y + 1);
    for (auto &b : row)
    {
        state = state * 1664525u + 1013904223u;
        b = (uint8_t)(state >> 24);
    }
    return row;
}

/* Whether [offset, offset + count) of the current directory's strile
 * overlaps the directory itself. */
bool strileOverlapsDirectory(TIFF *tif, uint32_t strile)
{
    const uint64_t dir = TIFFCurrentDirOffset(tif);
    const uint64_t off = TIFFGetStrileOffset(tif, strile);
    const uint64_t count = TIFFGetStrileByteCount(tif, strile);
    return dir >= off && dir < off + count;
}

struct CkptCase
{
    const char *name;
    const char *mode;
    uint16_t compression;
};

void PrintTo(const CkptCase &c, std::ostream *os) { *os << c.name; }

class CheckpointMidStrip : public ::testing::TestWithParam<CkptCase>
{
};

TEST_P(CheckpointMidStrip, EveryRowSurvives)
{
    const CkptCase &c = GetParam();
    if (!TIFFIsCODECConfigured(c.compression))
    {
        GTEST_SKIP() << "codec not configured";
    }
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open(c.mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kCkptWidth), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kCkptRows), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC,
                               uint16_t{PHOTOMETRIC_MINISBLACK}),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kCkptRows), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, c.compression), 1);
        /* A small raw buffer, so that encoded rows reach the file before
         * the strip is complete. */
        ASSERT_EQ(TIFFWriteBufferSetup(t, nullptr, 4 * kCkptWidth), 1);
        int checkpoints = 0;
        uint64_t lastCount = 0;
        for (uint32_t y = 0; y < kCkptRows; y++)
        {
            std::vector<uint8_t> row = ckptRow(y);
            ASSERT_EQ(TIFFWriteScanline(t, row.data(), y, 0), 1) << y;
            /* Checkpoint each time more of the strip has reached the
             * file, a few times. */
            const uint64_t count = TIFFGetStrileByteCount(t, 0);
            if (checkpoints < 3 && count > lastCount && y + 1 < kCkptRows)
            {
                ASSERT_EQ(TIFFCheckpointDirectory(t), 1)
                    << joined(cap.errors());
                checkpoints++;
                lastCount = count;
            }
        }
        ASSERT_EQ(checkpoints, 3) << "the strip was not flushed mid-strip";
        ASSERT_EQ(TIFFWriteDirectory(t), 1) << joined(cap.errors());
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(strileOverlapsDirectory(tif.get(), 0));
    std::vector<uint8_t> row(kCkptWidth);
    for (uint32_t y = 0; y < kCkptRows; y++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), y, 0), 1) << y;
        EXPECT_EQ(row, ckptRow(y)) << "row " << y;
    }
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
}

INSTANTIATE_TEST_SUITE_P(
    Codecs, CheckpointMidStrip,
    ::testing::Values(CkptCase{"None", "w", COMPRESSION_NONE},
                      CkptCase{"NoneBigTiff", "w8", COMPRESSION_NONE},
                      CkptCase{"NoneBigEndian", "wb", COMPRESSION_NONE},
                      CkptCase{"PackBits", "w", COMPRESSION_PACKBITS},
                      CkptCase{"Lzw", "w", COMPRESSION_LZW},
                      CkptCase{"Deflate", "w", COMPRESSION_ADOBE_DEFLATE},
                      CkptCase{"DeflateBigTiff", "w8",
                               COMPRESSION_ADOBE_DEFLATE}),
    [](const ::testing::TestParamInfo<CkptCase> &info)
    { return std::string(info.param.name); });

TEST(CheckpointMidStrip, RawTileContinuedAfterCheckpoint)
{
    constexpr uint32_t kTile = 16;
    std::vector<uint8_t> data(kTile * kTile);
    for (size_t i = 0; i < data.size(); i++)
    {
        data[i] = (uint8_t)(i * 7 + 3);
    }
    const size_t half = data.size() / 2;
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kTile), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kTile), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC,
                               uint16_t{PHOTOMETRIC_MINISBLACK}),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILEWIDTH, kTile), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_TILELENGTH, kTile), 1);
        ASSERT_EQ(TIFFWriteRawTile(t, 0, data.data(), (tmsize_t)half),
                  (tmsize_t)half);
        ASSERT_EQ(TIFFCheckpointDirectory(t), 1) << joined(cap.errors());
        ASSERT_EQ(TIFFWriteRawTile(t, 0, data.data() + half,
                                   (tmsize_t)(data.size() - half)),
                  (tmsize_t)(data.size() - half));
        ASSERT_EQ(TIFFWriteDirectory(t), 1) << joined(cap.errors());
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(strileOverlapsDirectory(tif.get(), 0));
    ASSERT_EQ(TIFFGetStrileByteCount(tif.get(), 0), (uint64_t)data.size());
    std::vector<uint8_t> got(data.size());
    ASSERT_EQ(
        TIFFReadEncodedTile(tif.get(), 0, got.data(), (tmsize_t)got.size()),
        (tmsize_t)got.size());
    EXPECT_EQ(got, data);
}

TEST(CheckpointMidStrip, InPlaceRewriteContinuedAfterCheckpoint)
{
    /* "r+": the first part of a strip is rewritten in its old space, then
     * a checkpoint, then the rest.  The strip must be moved and stay
     * contiguous. */
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeTwoRowImage(mem, cap, "w"));
    uint8_t part0[kWidth];
    uint8_t part1[kWidth];
    memset(part0, 0x61, sizeof(part0));
    memset(part1, 0x62, sizeof(part1));
    {
        TiffPtr tif = adopt(mem.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFWriteRawStrip(t, 0, part0, kWidth), (tmsize_t)kWidth);
        ASSERT_EQ(TIFFCheckpointDirectory(t), 1) << joined(cap.errors());
        ASSERT_EQ(TIFFWriteRawStrip(t, 0, part1, kWidth), (tmsize_t)kWidth);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(strileOverlapsDirectory(tif.get(), 0));
    std::vector<uint8_t> got(kWidth * 2);
    ASSERT_EQ(
        TIFFReadEncodedStrip(tif.get(), 0, got.data(), (tmsize_t)got.size()),
        (tmsize_t)got.size());
    EXPECT_TRUE(std::all_of(got.begin(), got.begin() + kWidth,
                            [](uint8_t b) { return b == 0x61; }));
    EXPECT_TRUE(std::all_of(got.begin() + kWidth, got.end(),
                            [](uint8_t b) { return b == 0x62; }));
}

TEST(CheckpointMidStrip, StripContinuesAfterAFailedCheckpointSeek)
{
    /* #1001 with #979: when the checkpoint's seek to the end of the file
     * fails, the write position is unknown.  The strip in progress is
     * moved to the end of the file on the next append. */
    const int calls = checkpointSeekToEndCalls("w");
    ASSERT_GE(calls, 1);

    static SeekFailFile file;
    file = SeekFailFile{};
    ErrorCapture cap;
    {
        TiffPtr tif = openSeekFailFile(file, "ckpt-mid", "w", cap.options());
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setImage(t, "ckpt-mid", 4, 4));
        ASSERT_EQ(TIFFWriteBufferSetup(t, nullptr, kWidth), 1);
        uint8_t row[kWidth];
        for (uint32_t y = 0; y < 4; y++)
        {
            memset(row, 0x70 + (int)y, sizeof(row));
            ASSERT_EQ(TIFFWriteScanline(t, row, y, 0), 1);
            if (y == 1)
            {
                ASSERT_GT(TIFFGetStrileByteCount(t, 0), 0u);
                file.failNextSeekToEnd = calls;
                EXPECT_EQ(TIFFCheckpointDirectory(t), 0);
                EXPECT_TRUE(file.observedSeekFailure);
            }
        }
    }

    file.offset = 0;
    file.failNextSeekToEnd = 0;
    TiffPtr tif = openSeekFailFile(file, "ckpt-mid", "r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(strileOverlapsDirectory(tif.get(), 0));
    uint8_t row[kWidth];
    for (uint32_t y = 0; y < 4; y++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), row, y, 0), 1) << y;
        EXPECT_TRUE(std::all_of(row, row + kWidth,
                                [y](uint8_t b) { return b == 0x70 + y; }))
            << "row " << y;
    }
}

/* #1052: rewriting a strip in place ("r+") with several appends.  Once the
 * strip outgrows its old slot, TIFFAppendToStrip() moves it to the end of
 * the file.  Every later append used to move the whole strip again, because
 * the end of the old slot was still taken as the limit, so the bytes read
 * and the file size grew quadratically with the number of appends. */

/* An in-memory file that counts the bytes its read procedure returns. */
struct CountingFile
{
    std::vector<uint8_t> data;
    uint64_t pos = 0;
    uint64_t bytesRead = 0;
};

tmsize_t countingRead(thandle_t h, void *buf, tmsize_t size)
{
    auto *f = static_cast<CountingFile *>(h);
    if (size <= 0 || f->pos >= f->data.size())
    {
        return 0;
    }
    const uint64_t n =
        std::min<uint64_t>((uint64_t)size, f->data.size() - f->pos);
    memcpy(buf, f->data.data() + f->pos, (size_t)n);
    f->pos += n;
    f->bytesRead += n;
    return (tmsize_t)n;
}

tmsize_t countingWrite(thandle_t h, void *buf, tmsize_t size)
{
    auto *f = static_cast<CountingFile *>(h);
    if (size <= 0)
    {
        return 0;
    }
    if (f->pos + (uint64_t)size > f->data.size())
    {
        f->data.resize((size_t)(f->pos + (uint64_t)size));
    }
    memcpy(f->data.data() + f->pos, buf, (size_t)size);
    f->pos += (uint64_t)size;
    return size;
}

toff_t countingSeek(thandle_t h, toff_t off, int whence)
{
    auto *f = static_cast<CountingFile *>(h);
    switch (whence)
    {
        case SEEK_SET:
            f->pos = off;
            break;
        case SEEK_CUR:
            f->pos += off;
            break;
        case SEEK_END:
            f->pos = f->data.size() + off;
            break;
        default:
            return (toff_t)-1;
    }
    return f->pos;
}

int countingClose(thandle_t) { return 0; }

toff_t countingSize(thandle_t h)
{
    return static_cast<CountingFile *>(h)->data.size();
}

TIFF *openCountingFile(CountingFile &f, const char *mode)
{
    f.pos = 0;
    return TIFFClientOpen("counting.tif", mode, &f, countingRead, countingWrite,
                          countingSeek, countingClose, countingSize, nullptr,
                          nullptr);
}

struct AppendCost
{
    uint64_t bytesRead;
    uint64_t fileSize;
    uint64_t stripBytes;
};

/* Write a 64x2 strip of 128 bytes, reopen the file with "r+", append n
 * chunks of 64 bytes to strip 0, and report what that cost. */
AppendCost rewriteStripInAppends(int n)
{
    constexpr uint32_t kChunk = 64;
    std::vector<uint8_t> chunk(kChunk, 1);
    CountingFile f;
    {
        TiffPtr tif = adopt(openCountingFile(f, "w"));
        EXPECT_NE(tif, nullptr);
        if (!tif)
        {
            return {};
        }
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kChunk);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, 2);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 2);
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, chunk.data(), kChunk),
                  (tmsize_t)kChunk);
        EXPECT_EQ(TIFFWriteRawStrip(t, 0, chunk.data(), kChunk),
                  (tmsize_t)kChunk);
    }

    AppendCost cost{};
    TiffPtr tif = adopt(openCountingFile(f, "r+"));
    EXPECT_NE(tif, nullptr);
    if (!tif)
    {
        return {};
    }
    f.bytesRead = 0;
    for (int i = 0; i < n; i++)
    {
        EXPECT_EQ(TIFFWriteRawStrip(tif.get(), 0, chunk.data(), kChunk),
                  (tmsize_t)kChunk)
            << "append " << i;
    }
    cost.bytesRead = f.bytesRead;
    cost.stripBytes = TIFFGetStrileByteCount(tif.get(), 0);
    tif.reset();
    cost.fileSize = f.data.size();
    return cost;
}

TEST(AppendToStripRelocation, CostIsLinearInAppends)
{
    for (const int n : {10, 100, 1000})
    {
        SCOPED_TRACE(n);
        const AppendCost c = rewriteStripInAppends(n);
        EXPECT_EQ(c.stripBytes, (uint64_t)n * 64);
        /* The first append fits in the old 128-byte slot, the second
         * outgrows it and moves the 64 bytes written so far: one move,
         * whatever n is.  Allow for reading the 128-byte strip once more,
         * not once per append. */
        EXPECT_LE(c.bytesRead, 256u);
        /* The original file (header, 128-byte strip, directory) plus the
         * strip at the end of the file, a rewritten directory and a little
         * slack: not a copy of the strip per append. */
        EXPECT_LE(c.fileSize, c.stripBytes + 1024u);
    }
}

TEST(AppendToStripRelocation, RewrittenStripReadsBack)
{
    constexpr int kAppends = 50;
    CountingFile f;
    {
        TiffPtr tif = adopt(openCountingFile(f, "w"));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 64);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, 2);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 2);
        std::vector<uint8_t> zero(128, 0);
        ASSERT_EQ(TIFFWriteRawStrip(t, 0, zero.data(), 128), 128);
    }
    std::vector<uint8_t> expected;
    {
        TiffPtr tif = adopt(openCountingFile(f, "r+"));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < kAppends; i++)
        {
            std::vector<uint8_t> chunk(64, (uint8_t)(i + 1));
            ASSERT_EQ(TIFFWriteRawStrip(tif.get(), 0, chunk.data(), 64), 64);
            expected.insert(expected.end(), chunk.begin(), chunk.end());
        }
    }
    TiffPtr tif = adopt(openCountingFile(f, "r"));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFGetStrileByteCount(tif.get(), 0), expected.size());
    std::vector<uint8_t> got(expected.size());
    ASSERT_EQ(TIFFReadRawStrip(tif.get(), 0, got.data(), (tmsize_t)got.size()),
              (tmsize_t)got.size());
    EXPECT_EQ(got, expected);
}

} // namespace
