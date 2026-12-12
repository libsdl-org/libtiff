/*
 * Black-box tests for the directory lifecycle (tif_dir.c, tif_dirread.c,
 * tif_dirwrite.c, tif_open.c, tif_write.c, tif_flush.c):
 * TIFFReadDirectory, TIFFWriteDirectory, TIFFRewriteDirectory,
 * TIFFCheckpointDirectory, TIFFNumberOfDirectories, TIFFSetDirectory,
 * TIFFSetSubDirectory, TIFFCurrentDirectory, TIFFCurrentDirOffset,
 * TIFFLastDirectory, TIFFFreeDirectory, TIFFCreateDirectory,
 * TIFFUnlinkDirectory, TIFFWriteCheck, TIFFDeferStrileArrayWriting and
 * TIFFForceStrileArrayWriting.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every directory written carries a distinct ImageDescription ("ifd0",
 * "ifd1", ...) and a single strip filled with a distinct byte value, so that
 * a directory mix-up (wrong IFD selected, IFD lost from the chain, strip
 * offsets of one IFD attached to another) is detected exactly.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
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

/* A position in the captured diagnostics, to look only at newer ones. */
struct Mark
{
    size_t errors;
    size_t warnings;
};

Mark mark(ErrorCapture &cap)
{
    return {cap.errors().size(), cap.warnings().size()};
}

std::vector<std::string> errorsSince(ErrorCapture &cap, const Mark &m)
{
    return {cap.errors().begin() + static_cast<std::ptrdiff_t>(m.errors),
            cap.errors().end()};
}

size_t warningsSince(ErrorCapture &cap, const Mark &m)
{
    return cap.warnings().size() - m.warnings;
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

/* Every image is 4x2 pixels of 8-bit grey in one strip of 8 bytes. */
constexpr uint32_t kWidth = 4;
constexpr uint32_t kLength = 2;
constexpr size_t kStripBytes = size_t{kWidth} * kLength;

/* The distinct content of each main IFD written by writeChain(). */
struct Ifd
{
    const char *desc;
    uint8_t fill;
};

const Ifd kIfds[] = {{"ifd0", 0x10}, {"ifd1", 0x21}, {"ifd2", 0x32}};
constexpr tdir_t kNumIfds = 3;

/* Set the tags for a one-strip 8-bit grey image with a description. */
void setImage(TIFF *tif, const char *desc, uint32_t length = kLength,
              uint32_t rowsPerStrip = kLength)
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

/* Write one strip of kStripBytes bytes, all equal to fill. */
void writeFill(TIFF *tif, uint32_t strip, uint8_t fill)
{
    std::vector<uint8_t> buf(kStripBytes, fill);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, strip, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()))
        << "strip " << strip;
}

/* Write a complete directory (tags + strip) and finish it. */
void writeIfd(TIFF *tif, const Ifd &ifd)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif, ifd.desc));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif, 0, ifd.fill));
    ASSERT_EQ(TIFFWriteDirectory(tif), 1) << ifd.desc;
}

/* Write a file holding the kNumIfds main IFDs of kIfds. */
void writeChain(MemoryTiff &mt, const char *mode = "wl")
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    for (const Ifd &ifd : kIfds)
    {
        ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), ifd));
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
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

/* Read the given strip and check that every byte equals fill. */
void expectFill(TIFF *tif, uint32_t strip, uint8_t fill)
{
    std::vector<uint8_t> buf(kStripBytes, 0xEE);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, strip, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()))
        << "strip " << strip;
    EXPECT_TRUE(std::all_of(buf.begin(), buf.end(),
                            [fill](uint8_t b) { return b == fill; }))
        << "strip " << strip;
}

/* Check that the current directory is the given one, tags and pixels. */
void expectIfd(TIFF *tif, const Ifd &ifd)
{
    EXPECT_EQ(desc(tif), ifd.desc);
    ASSERT_NO_FATAL_FAILURE(expectFill(tif, 0, ifd.fill));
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
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
    return out;
}

/* ===================================================================
 * Raw file access, for locating and patching IFDs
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

void putN(std::vector<uint8_t> &d, size_t off, size_t n, uint64_t v)
{
    for (size_t i = 0; i < n; i++)
    {
        const size_t idx = bigEndian(d) ? off + n - 1 - i : off + i;
        d[idx] = static_cast<uint8_t>(v & 0xFF);
        v >>= 8;
    }
}

bool isBig(const std::vector<uint8_t> &d) { return getN(d, 2, 2) == 43; }

/* The offset of the first IFD, from the file header. */
uint64_t headerDirOffset(const std::vector<uint8_t> &d)
{
    return isBig(d) ? getN(d, 8, 8) : getN(d, 4, 4);
}

/* Layout of an IFD: sizes of the entry count, entry and link fields. */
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
 * Main IFD chain navigation, in every byte order and file format
 * =================================================================== */

class Chain : public ::testing::TestWithParam<const char *>
{
  protected:
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(writeChain(mt, GetParam()));
    }

    MemoryTiff mt;
};

TEST_P(Chain, NumberOfDirectoriesCountsEveryIfd)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), kNumIfds);
    /* Counting does not change the current directory. */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    EXPECT_EQ(desc(tif.get()), "ifd0");
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST_P(Chain, SetDirectorySelectsByIndex)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    /* Out of order, forwards and backwards. */
    for (tdir_t k : {tdir_t{2}, tdir_t{0}, tdir_t{1}, tdir_t{2}, tdir_t{1}})
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), k), 1) << "dir " << k;
        EXPECT_EQ(TIFFCurrentDirectory(tif.get()), k);
        ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[k]));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST_P(Chain, LastDirectoryIsTrueOnlyOnTheLast)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (tdir_t k = 0; k < kNumIfds; k++)
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), k), 1);
        EXPECT_EQ(TIFFLastDirectory(tif.get()), k == kNumIfds - 1 ? 1 : 0)
            << "dir " << k;
    }
    EXPECT_TRUE(cap.errors().empty());
}

TEST_P(Chain, ReadDirectoryWalksToTheEnd)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[0]));
    for (tdir_t k = 1; k < kNumIfds; k++)
    {
        ASSERT_EQ(TIFFReadDirectory(tif.get()), 1) << "dir " << k;
        EXPECT_EQ(TIFFCurrentDirectory(tif.get()), k);
        ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[k]));
    }
    /* At the end: 0, without diagnostics, and the last IFD stays current. */
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNumIfds - 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[kNumIfds - 1]));
}

TEST_P(Chain, SetDirectoryPastTheEndFails)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFSetDirectory(tif.get(), kNumIfds), 0);
    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(warningsSince(cap, m), 0u);
    /* The handle is still usable afterwards. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[0]));
}

TEST_P(Chain, CurrentDirOffsetMatchesTheFile)
{
    const std::vector<uint64_t> fileOffs = walkChain(mt.data());
    ASSERT_EQ(fileOffs.size(), size_t{kNumIfds});
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (tdir_t k = 0; k < kNumIfds; k++)
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), k), 1);
        EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), fileOffs[k]) << "dir " << k;
    }
    EXPECT_TRUE(cap.errors().empty());
}

TEST_P(Chain, CurrentDirOffsetRoundTripsThroughSetSubDirectory)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint64_t> offs;
    for (tdir_t k = 0; k < kNumIfds; k++)
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), k), 1);
        offs.push_back(TIFFCurrentDirOffset(tif.get()));
    }
    /* Visit in reverse order by offset. */
    for (tdir_t k = kNumIfds; k-- > 0;)
    {
        ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offs[k]), 1) << "dir " << k;
        EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), offs[k]);
        /* A main-chain IFD reached by offset reports its chain index. */
        EXPECT_EQ(TIFFCurrentDirectory(tif.get()), k);
        ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[k]));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(Directory, Chain,
                         ::testing::Values("wl", "wb", "w8l", "w8b"),
                         [](const ::testing::TestParamInfo<const char *> &i)
                         {
                             const std::string m = i.param;
                             return std::string(m.find('8') != std::string::npos
                                                    ? "BigTiff"
                                                    : "Classic") +
                                    (m.back() == 'b' ? "BigEndian"
                                                     : "LittleEndian");
                         });

/* ===================================================================
 * TIFFWriteDirectory / TIFFCreateDirectory / TIFFFreeDirectory
 * =================================================================== */

TEST(WriteDirectory, StartsAFreshDirectory)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "ifd0"));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ARTIST, "artist0"), 1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, kIfds[0].fill));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

    /* Nothing set on the finished IFD carries over. */
    const char *s = nullptr;
    uint32_t u32 = 0;
    uint16_t u16 = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ARTIST, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &u32), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 0);
    /* Defaulted fields are back to their defaults. */
    ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 1);
    EXPECT_EQ(u16, 1u);
    /* The new directory is not on file yet. */
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), 0u);

    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[1]));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"ifd0", "ifd1"}));
    /* The Artist of the first IFD did not leak into the second. */
    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    ASSERT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &s), 1);
    EXPECT_STREQ(s, "artist0");
    ASSERT_NO_FATAL_FAILURE(expectIfd(rd.get(), kIfds[0]));
    ASSERT_EQ(TIFFSetDirectory(rd.get(), 1), 1);
    EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &s), 0);
    ASSERT_NO_FATAL_FAILURE(expectIfd(rd.get(), kIfds[1]));
    EXPECT_TRUE(rcap.errors().empty());
}

TEST(WriteDirectory, QueriesOnWriteHandle)
{
    /*
     * The documentation warns that the query functions are not reliable
     * until a directory is written and read back.  On a new file they
     * count the directories written so far.
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), static_cast<tdir_t>(-1));
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 0u);
    EXPECT_EQ(TIFFLastDirectory(tif.get()), 1);
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), 0u);
    for (tdir_t k = 0; k < 2; k++)
    {
        ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[k]));
        /* The number of the directory just written, not the new one. */
        EXPECT_EQ(TIFFCurrentDirectory(tif.get()), k);
        EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), k + 1);
        EXPECT_EQ(TIFFLastDirectory(tif.get()), 1);
        EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), 0u);
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(WriteDirectory, CloseAfterWriteDirectoryAddsNoEmptyIfd)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    EXPECT_EQ(chainDescs(mt),
              (std::vector<std::string>{"ifd0", "ifd1", "ifd2"}));
}

TEST(CreateDirectory, DiscardsUnwrittenTags)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "discarded"));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ARTIST, "discarded"), 1);

    /* Surprise: TIFFCreateDirectory returns 0 on success. */
    EXPECT_EQ(TIFFCreateDirectory(tif.get()), 0);

    const char *s = nullptr;
    uint32_t u32 = 0;
    uint16_t u16 = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ARTIST, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &u32), 0);
    ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 1);
    EXPECT_EQ(u16, 1u);
    ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_COMPRESSION, &u16), 1);
    EXPECT_EQ(u16, uint16_t{COMPRESSION_NONE});

    /* Only the directory written after the reset reaches the file. */
    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[0]));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"ifd0"}));
}

TEST(CreateDirectory, AfterWritingStartedReportsAnError)
{
    /*
     * Surprise: once writing has started (here, by TIFFWriteCheck), the
     * write-protection of the image layout survives TIFFCreateDirectory,
     * whose own setting of the default Compression is then rejected with an
     * error.
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "discarded"));
    ASSERT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFCreateDirectory(tif.get()), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(
        isDiag(errs[0], "TIFFSetField", {"\"Compression\"", "while writing"}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(desc(tif.get()), "<unset>");

    /*
     * The handle is left in the "writing" state: the image layout of the
     * new directory cannot be set (a suspected bug; TIFFWriteDirectory
     * clears that state, TIFFCreateDirectory does not).
     */
    const Mark m2 = mark(cap);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 0);
    const auto errs2 = errorsSince(cap, m2);
    ASSERT_EQ(errs2.size(), 1u) << joined(errs2);
    EXPECT_TRUE(
        isDiag(errs2[0], "TIFFSetField", {"\"ImageWidth\"", "while writing"}));
    /* Tags outside the image layout can still be set. */
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, "ifd0"), 1);
    EXPECT_EQ(desc(tif.get()), "ifd0");
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

TEST(FreeDirectory, ClearsSetFieldsButNotTheMainDirectoryValues)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "freed"));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ARTIST, "freed"), 1);

    TIFFFreeDirectory(tif.get());

    /* Every field is reported unset, custom or not... */
    const char *s = nullptr;
    uint32_t u32 = 0;
    uint16_t u16 = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ARTIST, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &u32), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 0);
    /*
     * ...but, as documented, "the main part of the directory is not
     * touched": TIFFGetFieldDefaulted falls back to the stale stored value
     * (8) rather than the default (1).
     */
    ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 1);
    EXPECT_EQ(u16, 8u);

    /* TIFFCreateDirectory then restores the defaults. */
    EXPECT_EQ(TIFFCreateDirectory(tif.get()), 0);
    ASSERT_EQ(TIFFGetFieldDefaulted(tif.get(), TIFFTAG_BITSPERSAMPLE, &u16), 1);
    EXPECT_EQ(u16, 1u);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &s), 0);
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_ARTIST, &s), 0);

    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[0]));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"ifd0"}));
}

TEST(FreeDirectory, ThenCreateDirectoryAfterWriteDirectory)
{
    /* The sequence used by test/defer_strile_writing.c between IFDs. */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[0]));
    TIFFFreeDirectory(tif.get());
    EXPECT_EQ(TIFFCreateDirectory(tif.get()), 0);
    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kIfds[1]));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"ifd0", "ifd1"}));
}

/* ===================================================================
 * TIFFCheckpointDirectory
 * =================================================================== */

TEST(CheckpointDirectory, PersistsWithoutEndingTheDirectory)
{
    /* 4 rows in two strips of 2 rows. */
    constexpr uint32_t kRows = 4;
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "checkpointed", kRows, 2));
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, 0x44));

    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    const uint64_t checkpointOff = TIFFCurrentDirOffset(tif.get());
    EXPECT_NE(checkpointOff, 0u);
    /* The directory's tags are still in memory. */
    EXPECT_EQ(desc(tif.get()), "checkpointed");

    {
        /* A second handle over a snapshot of the file can read it. */
        MemoryTiff snap;
        snap.data() = mt.data();
        ErrorCapture scap;
        auto rd = adopt(snap.open("r", scap.options()));
        ASSERT_NE(rd, nullptr);
        EXPECT_EQ(TIFFNumberOfDirectories(rd.get()), 1u);
        EXPECT_EQ(desc(rd.get()), "checkpointed");
        EXPECT_EQ(TIFFNumberOfStrips(rd.get()), 2u);
        ASSERT_NO_FATAL_FAILURE(expectFill(rd.get(), 0, 0x44));
        /* The strip not yet written has no data. */
        EXPECT_EQ(TIFFGetStrileByteCount(rd.get(), 1), 0u);
        const char *artist = nullptr;
        EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &artist), 0);
        rd.reset();
        EXPECT_TRUE(scap.errors().empty());
        EXPECT_TRUE(scap.warnings().empty());
    }

    /* Writing continues in the same directory. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ARTIST, "after checkpoint"), 1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 1, 0x55));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(rd.get()), 1u);
    EXPECT_EQ(desc(rd.get()), "checkpointed");
    const char *artist = nullptr;
    ASSERT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "after checkpoint");
    ASSERT_NO_FATAL_FAILURE(expectFill(rd.get(), 0, 0x44));
    ASSERT_NO_FATAL_FAILURE(expectFill(rd.get(), 1, 0x55));
    /*
     * The final directory grew (Artist added), so it was rewritten
     * elsewhere rather than in place over the checkpoint.
     */
    EXPECT_NE(TIFFCurrentDirOffset(rd.get()), checkpointOff);
    EXPECT_TRUE(rcap.errors().empty());
    EXPECT_TRUE(rcap.warnings().empty());
}

/* ===================================================================
 * TIFFRewriteDirectory
 * =================================================================== */

class Rewrite : public ::testing::TestWithParam<const char *>
{
};

TEST_P(Rewrite, MovesTheModifiedDirectoryToTheEnd)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt, GetParam()));
    const std::vector<uint64_t> before = walkChain(mt.data());
    ASSERT_EQ(before.size(), size_t{kNumIfds});
    const size_t sizeBefore = mt.data().size();

    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
        EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), before[1]);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, "ifd1-rewritten"),
            1);
        ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }

    /* Same chain length, the new value visible, the others intact. */
    EXPECT_EQ(chainDescs(mt),
              (std::vector<std::string>{"ifd0", "ifd1-rewritten", "ifd2"}));
    const std::vector<uint64_t> after = walkChain(mt.data());
    ASSERT_EQ(after.size(), size_t{kNumIfds});
    EXPECT_EQ(after[0], before[0]);
    EXPECT_EQ(after[2], before[2]);
    /* The rewritten IFD was placed beyond the old end of file. */
    EXPECT_GE(after[1], sizeBefore);

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), kNumIfds);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[0]));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    EXPECT_EQ(desc(tif.get()), "ifd1-rewritten");
    /* The image data of the rewritten IFD is still attached to it. */
    ASSERT_NO_FATAL_FAILURE(expectFill(tif.get(), 0, kIfds[1].fill));
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), after[1]);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[2]));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(Directory, Rewrite, ::testing::Values("wl", "w8b"),
                         [](const ::testing::TestParamInfo<const char *> &i)
                         {
                             return std::string(i.param[1] == '8'
                                                    ? "BigTiffBigEndian"
                                                    : "ClassicLittleEndian");
                         });

/* ===================================================================
 * TIFFUnlinkDirectory
 * =================================================================== */

struct UnlinkCase
{
    const char *label;
    tdir_t dirn; /* 1-based */
    std::vector<std::string> remaining;
};

class Unlink : public ::testing::TestWithParam<UnlinkCase>
{
};

TEST_P(Unlink, RemovesTheOneBasedDirectory)
{
    const UnlinkCase &c = GetParam();
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFUnlinkDirectory(tif.get(), c.dirn), 1);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }
    EXPECT_EQ(chainDescs(mt), c.remaining);

    /* The remaining IFDs keep their own image data. */
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), kNumIfds - 1);
    for (tdir_t k = 0; k < kNumIfds - 1; k++)
    {
        ASSERT_EQ(TIFFSetDirectory(tif.get(), k), 1);
        const Ifd &expected = kIfds[k < c.dirn - 1 ? k : k + 1];
        ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), expected));
    }
    EXPECT_TRUE(cap.errors().empty());
}

std::vector<UnlinkCase> unlinkCases()
{
    return {
        {"First", 1, {"ifd1", "ifd2"}},
        {"Middle", 2, {"ifd0", "ifd2"}},
        {"Last", 3, {"ifd0", "ifd1"}},
    };
}

INSTANTIATE_TEST_SUITE_P(Directory, Unlink, ::testing::ValuesIn(unlinkCases()),
                         [](const ::testing::TestParamInfo<UnlinkCase> &i)
                         { return std::string(i.param.label); });

/*
 * Unlink a directory that cannot be unlinked; the file is unchanged.  Some
 * error must carry every one of `phrases` (see isDiag() on why only
 * discriminating phrases are checked).
 */
void expectUnlinkFails(tdir_t dirn, const char *mode,
                       std::initializer_list<const char *> phrases)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    const std::vector<uint8_t> original = mt.data();
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFUnlinkDirectory(tif.get(), dirn), 0);
        const auto errs = errorsSince(cap, m);
        bool found = false;
        for (const auto &e : errs)
        {
            bool all = true;
            for (const char *p : phrases)
            {
                if (e.find(p) == std::string::npos)
                {
                    all = false;
                }
            }
            found = found || all;
        }
        EXPECT_TRUE(found) << "dirn " << dirn << "\n" << joined(errs);
        EXPECT_EQ(warningsSince(cap, m), 0u);
        tif.reset();
    }
    EXPECT_EQ(mt.data(), original);
}

TEST(UnlinkDirectory, ZeroIsRejected)
{
    ASSERT_NO_FATAL_FAILURE(
        expectUnlinkFails(0, "r+", {"first directory", "number 1"}));
}

TEST(UnlinkDirectory, OnePastTheEndFails)
{
    /*
     * Surprise: for the directory just past the end, the walk reaches the
     * terminating zero link (offset 0) and the only diagnostic is a
     * misleading IFD-loop error, not "does not exist" as for indices
     * further out.
     */
    ASSERT_NO_FATAL_FAILURE(expectUnlinkFails(
        kNumIfds + 1, "r+",
        {"TIFFAdvanceDirectory", "offset 0x0 (0)", "IFD loop"}));
}

TEST(UnlinkDirectory, FarPastTheEndFails)
{
    ASSERT_NO_FATAL_FAILURE(expectUnlinkFails(
        kNumIfds + 2, "r+", {"Directory 5", "does not exist"}));
}

TEST(UnlinkDirectory, ReadOnlyHandleFails)
{
    ASSERT_NO_FATAL_FAILURE(expectUnlinkFails(2, "r", {"unlink", "read-only"}));
}

/* ===================================================================
 * TIFFWriteCheck
 * =================================================================== */

TEST(WriteCheck, FailsOnReadOnlyHandle)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u);
    /* The module name given by the caller prefixes the message. */
    EXPECT_TRUE(isDiag(errs[0], "probe", {"not open for writing"}));
}

TEST(WriteCheck, FailsForTilesOnStrippedImage)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "ifd0"));
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 1, "probe"), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_TRUE(isDiag(errs[0], "probe", {"tiles", "striped image"}));
    /* The failed check does not prevent a correct one. */
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, kIfds[0].fill));
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
}

TEST(WriteCheck, FailsForStripsOnTiledImage)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, uint32_t{16}), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, uint32_t{16}), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_TRUE(isDiag(errs[0], "probe", {"scanlines", "tiled image"}));
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 1, "probe"), 1);
    std::vector<uint8_t> tile(16 * 16, 0xA5);
    ASSERT_EQ(TIFFWriteEncodedTile(tif.get(), 0, tile.data(),
                                   static_cast<tmsize_t>(tile.size())),
              static_cast<tmsize_t>(tile.size()));
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty());

    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    EXPECT_EQ(TIFFIsTiled(rd.get()), 1);
    std::vector<uint8_t> back(tile.size(), 0);
    ASSERT_EQ(TIFFReadEncodedTile(rd.get(), 0, back.data(),
                                  static_cast<tmsize_t>(back.size())),
              static_cast<tmsize_t>(back.size()));
    EXPECT_EQ(back, tile);
    EXPECT_TRUE(rcap.errors().empty()) << joined(rcap.errors());
}

TEST(WriteCheck, FailsWithoutImageWidth)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u);
    EXPECT_TRUE(isDiag(errs[0], "probe", {"\"ImageWidth\""}));
    tif.reset();
}

TEST(WriteCheck, PassesOnPreparedWriteHandle)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), "ifd0"));
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    /* Repeating the check is harmless. */
    EXPECT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, kIfds[0].fill));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"ifd0"}));
}

/* ===================================================================
 * TIFFDeferStrileArrayWriting / TIFFForceStrileArrayWriting
 * =================================================================== */

/* The (type, count, value) of a tag in the first IFD of a classic file. */
struct RawEntry
{
    bool found;
    uint32_t type;
    uint64_t count;
    uint64_t value;
};

RawEntry rawEntry(const std::vector<uint8_t> &d, uint16_t tag)
{
    const size_t ifd = static_cast<size_t>(headerDirOffset(d));
    const uint64_t n = getN(d, ifd, countSize(d));
    for (uint64_t i = 0; i < n; i++)
    {
        const size_t e =
            ifd + countSize(d) + static_cast<size_t>(i) * entrySize(d);
        if (getN(d, e, 2) == tag)
        {
            const size_t cs = isBig(d) ? 8 : 4;
            return {true, static_cast<uint32_t>(getN(d, e + 2, 2)),
                    getN(d, e + 4, cs), getN(d, e + 4 + cs, cs)};
        }
    }
    return {false, 0, 0, 0};
}

/* 4x4 pixels in four strips of one row: the strile arrays are out-of-line. */
constexpr uint32_t kDeferRows = 4;

void setDeferImage(TIFF *tif)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif, "deferred", kDeferRows, 1));
}

void writeDeferStrips(TIFF *tif)
{
    for (uint32_t s = 0; s < kDeferRows; s++)
    {
        std::vector<uint8_t> row(kWidth, static_cast<uint8_t>(0x60 + s));
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, s, row.data(),
                                        static_cast<tmsize_t>(row.size())),
                  static_cast<tmsize_t>(row.size()));
    }
}

void expectDeferStrips(MemoryTiff &mt)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(desc(tif.get()), "deferred");
    ASSERT_EQ(TIFFNumberOfStrips(tif.get()), kDeferRows);
    for (uint32_t s = 0; s < kDeferRows; s++)
    {
        std::vector<uint8_t> row(kWidth, 0xEE);
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), s, row.data(),
                                       static_cast<tmsize_t>(row.size())),
                  static_cast<tmsize_t>(row.size()));
        EXPECT_TRUE(std::all_of(row.begin(), row.end(),
                                [s](uint8_t b) { return b == 0x60 + s; }))
            << "strip " << s;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(DeferStrileArrayWriting, DocumentedSequenceWritesArraysLate)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 1);
    ASSERT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

    /* The arrays are placeholders (type = count = value = 0) on file. */
    const RawEntry placeholder = rawEntry(mt.data(), TIFFTAG_STRIPOFFSETS);
    ASSERT_TRUE(placeholder.found);
    EXPECT_EQ(placeholder.type, 0u);
    EXPECT_EQ(placeholder.count, 0u);
    EXPECT_EQ(placeholder.value, 0u);
    const uint64_t ifdOff = headerDirOffset(mt.data());

    /* Come back to the directory, force the arrays, then write data. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_EQ(TIFFForceStrileArrayWriting(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());

    /* The IFD did not move; its arrays now exist and lie after it. */
    EXPECT_EQ(headerDirOffset(mt.data()), ifdOff);
    for (uint16_t tag :
         {uint16_t{TIFFTAG_STRIPOFFSETS}, uint16_t{TIFFTAG_STRIPBYTECOUNTS}})
    {
        const RawEntry e = rawEntry(mt.data(), tag);
        ASSERT_TRUE(e.found) << "tag " << tag;
        EXPECT_NE(e.type, 0u) << "tag " << tag;
        EXPECT_EQ(e.count, uint64_t{kDeferRows}) << "tag " << tag;
        EXPECT_GT(e.value, ifdOff) << "tag " << tag;
    }
    ASSERT_NO_FATAL_FAILURE(expectDeferStrips(mt));
}

TEST(DeferStrileArrayWriting, DataWrittenBeforeWriteDirectoryIsLost)
{
    /*
     * Surprise (silent data loss): deferring, writing the strips and only
     * then writing the directory, coming back and forcing, as the
     * documented sequence allows "potentially" in between, succeeds with no
     * diagnostic at all, but the strip locations are lost.  TIFFWriteDirectory
     * writes placeholders and frees the in-memory arrays; re-reading the
     * directory loads the placeholders as zero offsets and byte counts, and
     * TIFFForceStrileArrayWriting writes those zeros.  The pixel data is
     * unreachable.  The documented sequence writes the data after
     * TIFFForceStrileArrayWriting (see the test above).
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    /* The data written before the directory left only placeholders. */
    EXPECT_EQ(rawEntry(mt.data(), TIFFTAG_STRIPOFFSETS).type, 0u);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), 0u);
    EXPECT_EQ(TIFFForceStrileArrayWriting(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty());

    const RawEntry e = rawEntry(mt.data(), TIFFTAG_STRIPOFFSETS);
    ASSERT_TRUE(e.found);
    EXPECT_NE(e.type, 0u);
    EXPECT_EQ(e.count, uint64_t{kDeferRows});

    ErrorCapture rcap;
    auto rd = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(rd, nullptr);
    for (uint32_t s = 0; s < kDeferRows; s++)
    {
        EXPECT_EQ(TIFFGetStrileOffset(rd.get(), s), 0u) << "strip " << s;
        EXPECT_EQ(TIFFGetStrileByteCount(rd.get(), s), 0u) << "strip " << s;
        /*
         * Surprise: an uncompressed strip read with an explicit size takes
         * a fast path that does not check the zero byte count, and
         * returns the bytes at offset 0 -- the start of the file header.
         */
        std::vector<uint8_t> row(kWidth, 0xEE);
        EXPECT_EQ(TIFFReadEncodedStrip(rd.get(), s, row.data(),
                                       static_cast<tmsize_t>(row.size())),
                  static_cast<tmsize_t>(row.size()));
        EXPECT_TRUE(std::equal(row.begin(), row.end(), mt.data().begin()))
            << "strip " << s;
    }
    EXPECT_TRUE(rcap.errors().empty()) << joined(rcap.errors());
    EXPECT_TRUE(rcap.warnings().empty());
}

/*
 * Writes an image with deferred strile arrays and closes it without
 * TIFFForceStrileArrayWriting, leaving placeholder entries on file.
 */
void writePlaceholderStrileFile(MemoryTiff &mt)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * With deferred strile loading the placeholder entries are not examined
 * at open.  Surprise: they are not examined later either -- the open
 * drops the malformed entries with warnings, and the strile arrays then
 * read as zeros with no diagnostic at all.  The same file is rejected
 * when opened without deferred loading (see below).
 */
void expectDeferredPlaceholderOpen(MemoryTiff &mt, const char *mode)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(
        anyContains(cap.warnings(), "Invalid data type for tag StripOffsets"))
        << joined(cap.warnings());
    EXPECT_TRUE(anyContains(cap.warnings(),
                            "Invalid data type for tag StripByteCounts"))
        << joined(cap.warnings());
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), 0u);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), 0u);
    EXPECT_TRUE(errorsSince(cap, m).empty()) << joined(cap.errors());
    EXPECT_EQ(cap.warnings().size(), m.warnings) << joined(cap.warnings());
}

TEST(DeferStrileArrayWriting, CloseWithoutForceLeavesUnreadableFile)
{
    /*
     * Writing and closing without TIFFForceStrileArrayWriting succeeds
     * silently, but leaves the placeholder entries in the file, which then
     * cannot be opened (or, with deferred loading, silently reads zeros).
     */
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writePlaceholderStrileFile(mt));
    EXPECT_EQ(rawEntry(mt.data(), TIFFTAG_STRIPOFFSETS).type, 0u);
    EXPECT_EQ(rawEntry(mt.data(), TIFFTAG_STRIPBYTECOUNTS).type, 0u);

#ifdef TIFFTEST_DEFER_STRILE_LOAD
    /* Built with defer-strile-load, every open defers the validation. */
    ASSERT_NO_FATAL_FAILURE(expectDeferredPlaceholderOpen(mt, "r"));
#else
    ErrorCapture cap;
    TIFF *tif = mt.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    EXPECT_TRUE(cap.errorsContain("Incompatible type for \"StripOffsets\""))
        << joined(cap.errors());
    EXPECT_TRUE(anyContains(cap.warnings(), "Invalid data type for tag"))
        << joined(cap.warnings());
#endif
}

TEST(DeferStrileArrayWriting, DeferredOpenAcceptsPlaceholderFile)
{
    /*
     * The 'D' open flag requests deferred strile loading at runtime, so
     * the deferred behaviour is covered in every configuration.
     */
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writePlaceholderStrileFile(mt));
    ASSERT_NO_FATAL_FAILURE(expectDeferredPlaceholderOpen(mt, "rD"));
}

TEST(DeferStrileArrayWriting, FailsAfterDirectoryWritten)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 0);
    EXPECT_TRUE(
        anyContains(errorsSince(cap, m), "Directory has already been written"));
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    ASSERT_NO_FATAL_FAILURE(expectDeferStrips(mt));
}

TEST(DeferStrileArrayWriting, FailsOnReadOnlyHandle)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "read-only"));
    const Mark m2 = mark(cap);
    EXPECT_EQ(TIFFForceStrileArrayWriting(tif.get()), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap, m2), "read-only"));
}

TEST(ForceStrileArrayWriting, FailsBeforeDirectoryWritten)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_EQ(TIFFDeferStrileArrayWriting(tif.get()), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFForceStrileArrayWriting(tif.get()), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFForceStrileArrayWriting",
                       {"not yet been written"}));

    /* The failure does not disturb the rest of the documented sequence. */
    ASSERT_EQ(TIFFWriteCheck(tif.get(), 0, "probe"), 1);
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_EQ(TIFFForceStrileArrayWriting(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty());
    ASSERT_NO_FATAL_FAILURE(expectDeferStrips(mt));
}

TEST(ForceStrileArrayWriting, FailsWithoutDefer)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setDeferImage(tif.get()));
    ASSERT_NO_FATAL_FAILURE(writeDeferStrips(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFForceStrileArrayWriting(tif.get()), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "Function not called together with "
                            "TIFFDeferStrileArrayWriting()"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    ASSERT_NO_FATAL_FAILURE(expectDeferStrips(mt));
}

/* ===================================================================
 * SubIFDs and TIFFSetSubDirectory
 * =================================================================== */

const Ifd kMain0 = {"main0", 0x70};
const Ifd kChild = {"child", 0x81};
const Ifd kMain1 = {"main1", 0x92};

/*
 * Write main0 (with a SubIFD tag), its single child, then main1.
 *
 * Setting TIFFTAG_SUBIFD with a count of n and a placeholder offset array
 * makes the next n TIFFWriteDirectory() calls write SubIFDs of that IFD,
 * patching their offsets into its SubIFD tag; the call after those starts
 * the main chain again (see doc/multi_page.rst).
 */
void writeWithSubIfd(MemoryTiff &mt)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), kMain0.desc));
    uint64_t placeholder[1] = {0};
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBIFD, uint16_t{1}, placeholder),
              1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, kMain0.fill));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), kChild.desc));
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE,
                           uint32_t{FILETYPE_REDUCEDIMAGE}),
              1);
    ASSERT_NO_FATAL_FAILURE(writeFill(tif.get(), 0, kChild.fill));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_NO_FATAL_FAILURE(writeIfd(tif.get(), kMain1));
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The single SubIFD offset of the current directory. */
uint64_t subIfdOffset(TIFF *tif)
{
    uint16_t count = 0;
    uint64_t *offs = nullptr;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_SUBIFD, &count, &offs), 1);
    EXPECT_EQ(count, 1u);
    return count == 1 && offs != nullptr ? offs[0] : 0;
}

TEST(SubDirectory, SubIfdIsOutsideTheMainChain)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeWithSubIfd(mt));
    EXPECT_EQ(chainDescs(mt), (std::vector<std::string>{"main0", "main1"}));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 2u);
    EXPECT_TRUE(cap.errors().empty());
}

TEST(SubDirectory, SetSubDirectoryReadsTheChild)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeWithSubIfd(mt));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kMain0));
    const uint64_t off = subIfdOffset(tif.get());
    ASSERT_NE(off, 0u);
    ASSERT_LT(off, mt.data().size());

    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), off), 1);
    EXPECT_EQ(TIFFCurrentDirOffset(tif.get()), off);
    /*
     * The documentation calls the directory number in a SubIFD chain
     * arbitrary; a SubIFD reached from the first main IFD reports 0, the
     * same number as its parent.
     */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kChild));
    uint32_t subfiletype = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SUBFILETYPE, &subfiletype), 1);
    EXPECT_EQ(subfiletype, uint32_t{FILETYPE_REDUCEDIMAGE});
    /* The child is not chained: it is the last of its chain. */
    EXPECT_EQ(TIFFLastDirectory(tif.get()), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    EXPECT_TRUE(errorsSince(cap, m).empty());
    EXPECT_EQ(desc(tif.get()), kChild.desc);

    /* TIFFSetDirectory returns to the main chain. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 1u);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kMain1));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kMain0));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* The value TIFFCurrentDirectory() reports when no directory is current. */
constexpr tdir_t kNoDir = static_cast<tdir_t>(-1);

TEST(SubDirectory, BogusOffsetFails)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    /* Offset 10 lies inside the first strip's pixel data. */
    EXPECT_EQ(TIFFSetSubDirectory(tif.get(), 10), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory",
                       {"Sanity check on directory count"}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadDirectory", {"offset 10"}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    /*
     * Surprise: no directory is current any more, yet the tags of the
     * previous one are still reported.
     */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNoDir);
    EXPECT_EQ(desc(tif.get()), "ifd0");
    /* The main chain can still be reached afterwards. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[2]));
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

TEST(SubDirectory, OffsetPastEndOfFileFails)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint64_t off = mt.data().size() + 1000;
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFSetSubDirectory(tif.get(), off), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory",
                       {"Can not read TIFF directory count"}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadDirectory",
                       {"offset " + std::to_string(off)}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNoDir);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[1]));
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

/* ===================================================================
 * Corrupted IFD entry count
 * =================================================================== */

class CorruptCount : public ::testing::TestWithParam<const char *>
{
};

TEST_P(CorruptCount, SecondDirectoryFailsCleanly)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt, GetParam()));
    std::vector<uint8_t> &d = mt.data();
    const std::vector<uint64_t> offs = walkChain(d);
    ASSERT_EQ(offs.size(), size_t{kNumIfds});
    /* An entry count whose entries would run far past the end of file. */
    putN(d, static_cast<size_t>(offs[1]), countSize(d), 0xFFFF);
    const std::string failedAt = "offset " + std::to_string(offs[1]);
    const char *sanity = "Sanity check on directory count";
    const char *badLink = "directory link";

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[0]));

    /* The count stops at the corrupted IFD, whose link cannot be read. */
    Mark m = mark(cap);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFAdvanceDirectory", {badLink}));

    m = mark(cap);
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory", {sanity}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadDirectory", {failedAt}));
    /* The first directory stays current. */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    EXPECT_EQ(desc(tif.get()), "ifd0");

    m = mark(cap);
    EXPECT_EQ(TIFFSetDirectory(tif.get(), 1), 0);
    errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory", {sanity}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadDirectory", {failedAt}));

    /* The third IFD is unreachable: its link is in the corrupted one. */
    m = mark(cap);
    EXPECT_EQ(TIFFSetDirectory(tif.get(), 2), 0);
    errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFAdvanceDirectory", {badLink}));
    EXPECT_TRUE(cap.warnings().empty());

    /* The intact first directory is still reachable. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectIfd(tif.get(), kIfds[0]));
}

TEST_P(CorruptCount, FirstDirectoryFailsOpen)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeChain(mt, GetParam()));
    std::vector<uint8_t> &d = mt.data();
    const uint64_t off = headerDirOffset(d);
    putN(d, static_cast<size_t>(off), countSize(d), 0xFFFF);

    ErrorCapture cap;
    TIFF *tif = mt.open("r", cap.options());
    EXPECT_EQ(tif, nullptr);
    if (tif)
    {
        TIFFClose(tif);
    }
    ASSERT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
    EXPECT_TRUE(isDiag(cap.errors()[0], "TIFFFetchDirectory",
                       {"Sanity check on directory count"}));
    EXPECT_TRUE(isDiag(cap.errors()[1], "TIFFReadDirectory",
                       {"offset " + std::to_string(off)}));
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(
    Directory, CorruptCount, ::testing::Values("wl", "wb"),
    [](const ::testing::TestParamInfo<const char *> &i)
    { return std::string(i.param[1] == 'b' ? "BigEndian" : "LittleEndian"); });

/* ===================================================================== */
/* Ported plain-C directory programs (gtest consolidation batch 5).      */
/* ===================================================================== */

/* The four open modes of test_directory.c and test_IFD_enlargement.c. */
struct OpenMode
{
    const char *name;
    const char *mode;
};

const OpenMode kOpenModes[] = {
    {"ClassicLE", "wl"},
    {"ClassicBE", "wb"},
    {"BigTiffLE", "w8l"},
    {"BigTiffBE", "w8b"},
};

void PrintTo(const OpenMode &m, std::ostream *os) { *os << m.name; }

constexpr int kNumDirs = 10;
constexpr uint16_t kPageSpp = 3;

/*
 * ported from test/test_directory.c
 *
 * Writes the basic tags for a 1x1 RGB image to the current directory, a
 * PageName of "<i> th. IFD" identifying it, and one scanline.  With
 * corrupted set, ImageWidth is left out, making the IFD invalid.
 */
void writePage(TIFF *tif, int i, bool corrupted = false)
{
    unsigned char buf[kPageSpp] = {0, 127, 255};
    char pageName[128];
    ASSERT_NE(tif, nullptr);
    if (!corrupted)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1), 1);
    }
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, kPageSpp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    snprintf(pageName, sizeof(pageName), "%d th. IFD", i);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PAGENAME, pageName), 1);
    const int ret = TIFFWriteScanline(tif, buf, 0, 0);
    if (!corrupted)
    {
        ASSERT_NE(ret, -1) << "can't write image data";
    }
}

/* Whether the IFD identification number in the PageName tag matches. */
::testing::AssertionResult isRequestedDirectory(TIFF *tif, int requested)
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

/* The directory-walk variants of get_dir_offsets(). */
enum class DirWalk
{
    ReadDirectory,
    SetDirectory,
    SetDirectoryReverse,
};

class DirectoryModes : public ::testing::TestWithParam<OpenMode>
{
  protected:
    /* The matching append mode ('w' replaced by 'a'). */
    std::string appendMode() const
    {
        std::string m = GetParam().mode;
        m[0] = 'a';
        return m;
    }

    /* Fills a new IFD and appends it by opening and closing the file. */
    void writeDirectoryToClosedFile(MemoryTiff &mem, int i)
    {
        TiffPtr tif = adopt(mem.open(appendMode().c_str(), cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }

    /* Opens the file and counts its directories, checking curdir. */
    void countDirectories(MemoryTiff &mem, int *count)
    {
        *count = 0;
        TiffPtr tif = adopt(mem.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        do
        {
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)*count);
            (*count)++;
        } while (TIFFReadDirectory(tif.get()));
    }

    /* Gets the directory offsets, walking the chain three different ways
     * (this tests the faster-TIFFSetDirectory optimization). */
    void getDirOffsets(MemoryTiff &mem, uint64_t offsets[kNumDirs],
                       DirWalk walk)
    {
        TiffPtr tif = adopt(mem.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < kNumDirs; i++)
        {
            const tdir_t dirn = walk == DirWalk::SetDirectoryReverse
                                    ? (tdir_t)(kNumDirs - i - 1)
                                    : (tdir_t)i;
            if (walk != DirWalk::ReadDirectory)
            {
                ASSERT_TRUE(TIFFSetDirectory(tif.get(), dirn) ||
                            dirn >= kNumDirs - 1)
                    << "can't set directory " << dirn;
            }
            offsets[dirn] = TIFFCurrentDirOffset(tif.get());
            ASSERT_TRUE(isRequestedDirectory(tif.get(), (int)dirn));
            if (walk == DirWalk::ReadDirectory)
            {
                ASSERT_TRUE(TIFFReadDirectory(tif.get()) || i >= kNumDirs - 1)
                    << "can't read directory " << i;
            }
        }
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

/* ported from test/test_directory.c (test_curdircount_setting) */
TEST_P(DirectoryModes, CurDirCountSetting)
{
    tdir_t expected = (tdir_t)-1;
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            expected = (tdir_t)i;
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expected);
        }
    }

    /* Trap in TIFFLinkDirectory() where tif_lastdiroff is set but
     * tif_curdircount is not (merge request !634). */
    tdir_t numdir;
    {
        TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        TIFFRewriteDirectory(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        TIFFCreateDirectory(tif.get());
        TIFFWriteDirectory(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
        numdir = TIFFNumberOfDirectories(tif.get());
    }

    /* iswrittentofile=0 for TIFFSetSubDirectory(0): the re-read IFD is
     * re-written as a new IFD and tif_curdir and tif_curdircount are
     * updated (an IFD loop was wrongly assumed before the fix). */
    TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
    ASSERT_NE(tif, nullptr);
    TIFFSetSubDirectory(tif.get(), 0);
    TIFFWriteDirectory(tif.get());
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), numdir);

    /* Unlink all directories. */
    numdir = TIFFNumberOfDirectories(tif.get());
    for (int i = (int)numdir; 0 < i; i--)
    {
        TIFFUnlinkDirectory(tif.get(), (tdir_t)i);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)-1);
    }
}

/* ported from test/test_directory.c (test_lastdir_offset) */
TEST_P(DirectoryModes, LastDirOffset)
{
    /* First file: all directories written on one open handle, taking the
     * lastdir optimization. */
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < kNumDirs; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        }
    }

    /* Second file: closed after each directory, avoiding it. */
    MemoryTiff memNonOpt;
    {
        TiffPtr tif = adopt(memNonOpt.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
    }
    for (int i = 0; i < kNumDirs; i++)
    {
        ASSERT_NO_FATAL_FAILURE(writeDirectoryToClosedFile(memNonOpt, i));
    }

    int count = 0;
    ASSERT_NO_FATAL_FAILURE(countDirectories(mem_, &count));
    EXPECT_EQ(count, kNumDirs);
    ASSERT_NO_FATAL_FAILURE(countDirectories(memNonOpt, &count));
    EXPECT_EQ(count, kNumDirs);

    /* Both files have the same directory offsets, whichever way the chain
     * is walked. */
    uint64_t base[kNumDirs];
    uint64_t comparison[kNumDirs];
    ASSERT_NO_FATAL_FAILURE(getDirOffsets(mem_, base, DirWalk::ReadDirectory));
    for (MemoryTiff *mem : {&mem_, &memNonOpt})
    {
        for (DirWalk walk : {DirWalk::ReadDirectory, DirWalk::SetDirectory,
                             DirWalk::SetDirectoryReverse})
        {
            ASSERT_NO_FATAL_FAILURE(getDirOffsets(*mem, comparison, walk));
            for (int i = 0; i < kNumDirs; i++)
            {
                EXPECT_EQ(base[i], comparison[i]) << "directory " << i;
            }
        }
    }
}

/* ported from test/test_directory.c (test_rewrite_lastdir_offset) */
TEST_P(DirectoryModes, RewriteLastDirOffset)
{
    TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
    ASSERT_NE(tif, nullptr);
    for (int i = 0; i < kNumDirs; i++)
    {
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    }

    /* Rewriting a directory moves it; TIFFSetDirectory() must see the
     * new offset (the IFD loop directory list is maintained). */
    for (const int dirn : {4, 0})
    {
        TIFFSetDirectory(tif.get(), (tdir_t)dirn);
        ASSERT_TRUE(isRequestedDirectory(tif.get(), dirn));
        const uint64_t off1 = TIFFCurrentDirOffset(tif.get());
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), dirn));
        ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)dirn), 1);
        const uint64_t off2 = TIFFCurrentDirOffset(tif.get());
        ASSERT_TRUE(isRequestedDirectory(tif.get(), dirn));
        EXPECT_NE(off1, off2)
            << "rewritten directory " << dirn
            << " was not correctly accessed by TIFFSetDirectory()";
    }
    tif.reset();

    int count = 0;
    ASSERT_NO_FATAL_FAILURE(countDirectories(mem_, &count));
    EXPECT_EQ(count, kNumDirs);
}

/* ported from test/test_directory.c (test_arbitrary_directrory_loading) */
TEST_P(DirectoryModes, ArbitraryDirectoryLoading)
{
    uint64_t offsetsBase[kNumDirs];
    tdir_t expectedCurdir = (tdir_t)-1;
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFFSetDirectory(tif.get(), 0);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
        for (int i = 0; i < kNumDirs; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            expectedCurdir = (tdir_t)i;
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            if (i >= 2 && i <= 4)
            {
                /* At i == 3 and 4, invalidate the directory first:
                 * TIFFSetSubDirectory(0) fails. */
                if (i == 3 || i == 4)
                {
                    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), 0), 0);
                }
                /* Jump back to the just-written directory (at i == 4 the
                 * invalidation happens after the jump). */
                if (i == 3)
                {
                    ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)i), 1);
                }
                else if (i == 4)
                {
                    ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)i), 1);
                    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), 0), 0);
                }
                else
                {
                    ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)i), 1);
                }
                ASSERT_TRUE(isRequestedDirectory(tif.get(), i));
                /* Reset to the next directory to go on writing. */
                TIFFCreateDirectory(tif.get());
            }
        }
    }

    {
        TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(
            getDirOffsets(mem_, offsetsBase, DirWalk::ReadDirectory));

        /* Setting past the last directory fails. */
        ASSERT_EQ(TIFFSetDirectory(tif.get(), kNumDirs - 1), 1);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), kNumDirs + 1), 0)
            << "end of IFD chain not detected";
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)(kNumDirs - 1));

        /* Fast TIFFSetDirectory() using the IFD loop directory list:
         * populate the list, then walk in reverse order, with a read past
         * the end in between. */
        for (int i = 0; i < kNumDirs; i++)
        {
            ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)i), 1);
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)i);
        }
        TIFFReadDirectory(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)(kNumDirs - 1));
        for (int i = kNumDirs - 1; i >= 0; i--)
        {
            ASSERT_EQ(TIFFSetDirectory(tif.get(), (tdir_t)i), 1);
            ASSERT_TRUE(isRequestedDirectory(tif.get(), i));
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)i);
        }

        /* A directory number one past the end. */
        ASSERT_EQ(TIFFSetDirectory(tif.get(), kNumDirs), 0);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    }

    TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
    ASSERT_NE(tif, nullptr);

    /* Step through directories just using TIFFSetSubDirectory(). */
    for (int i = kNumDirs - 1; i >= 0; i--)
    {
        ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offsetsBase[i]), 1);
        ASSERT_TRUE(isRequestedDirectory(tif.get(), i));
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)i);
    }

    /* Unlink number 3 (TIFFUnlinkDirectory() starts at 1, so this deletes
     * dirnum 2) and move to the unlinked IFD: tif_curdir becomes 0
     * because the offset is no longer in the IFD loop list, which
     * indicates a SubIFD chain. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
    const uint64_t off2 = TIFFCurrentDirOffset(tif.get());
    ASSERT_EQ(TIFFUnlinkDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), off2), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 2));
    /* Back on the main chain, directory 3 is original number 4. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 3u);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 4));
    /* Backwards jump. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 3));

    /* Second unlink: original dirnums 2 and 3 now missing. */
    ASSERT_EQ(TIFFUnlinkDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 4));

    /* The twice-unlinked directory loads like a SubIFD; reading on from it
     * follows its still-chained successor with curdir incrementing. */
    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offsetsBase[2]), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_EQ(TIFFReadDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 1u);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 3));

    /* Load the unlinked directory like a SubIFD, then go back to the main
     * chain with TIFFSetDirectory(), twice to the same directory. */
    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offsetsBase[2]), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 3u);
    /* Two original IFDs are missing, so this is original number 5. */
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 5));

    /* Another sequence. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 3), 1);
    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offsetsBase[2]), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 2));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 3), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 5));

    /* Third unlink removes the first directory; TIFFSetDirectory(0) must
     * not load the unlinked one. */
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 3u);
    ASSERT_EQ(TIFFUnlinkDirectory(tif.get(), 1), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)-1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 1));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 5));

    /* TIFFUnlinkDirectory(0) is not allowed: dirnum starts at 1. */
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
    ASSERT_EQ(TIFFUnlinkDirectory(tif.get(), 0), 0);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
}

/* ported from test/test_directory.c (test_SubIFD_directrory_handling) */
TEST_P(DirectoryModes, SubIfdHandling)
{
    constexpr uint16_t kNumSubIfds = 4;
    uint16_t numSubIfds = kNumSubIfds;
    toff_t subIfdOffsets[kNumSubIfds] = {0};
    int blnWriteSubIfd = 0;
    int iIfd = 0;
    int iSubIfd = 0;

    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < kNumDirs; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(
                tif.get(), blnWriteSubIfd ? 200 + iSubIfd++ : iIfd++));
            if (blnWriteSubIfd)
            {
                ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE,
                                       FILETYPE_REDUCEDIMAGE),
                          1);
            }
            const int expected = blnWriteSubIfd ? 0 : iIfd - 1;
            if (i == 1)
            {
                /* The next numSubIfds directories written become SubIFDs
                 * of this one. */
                blnWriteSubIfd = 1;
                ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBIFD, numSubIfds,
                                       subIfdOffsets),
                          1);
            }
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)expected);
            if (iSubIfd >= numSubIfds)
            {
                blnWriteSubIfd = 0;
            }
        }
    }

    TiffPtr tif = adopt(mem_.open("r+", cap_.options()));
    ASSERT_NE(tif, nullptr);
    const tdir_t numberOfMainIfds = TIFFNumberOfDirectories(tif.get());
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_EQ(numberOfMainIfds, (tdir_t)(kNumDirs - kNumSubIfds));

    tdir_t currentDirNumber = TIFFCurrentDirectory(tif.get());
    int blnRead = 0;
    int expectedDirNumber = 1;
    do
    {
        void *ptr;
        if (TIFFGetField(tif.get(), TIFFTAG_SUBIFD, &numSubIfds, &ptr))
        {
            memcpy(subIfdOffsets, ptr, numSubIfds * sizeof(subIfdOffsets[0]));
            /* Forwards, then in reverse order; curdir is 0 for the first
             * SubIFD read and increments along a concatenated chain. */
            for (int i = 0; i < numSubIfds; i++)
            {
                ASSERT_EQ(TIFFSetSubDirectory(tif.get(), subIfdOffsets[i]), 1);
                ASSERT_TRUE(isRequestedDirectory(tif.get(), 200 + i));
                ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
                int n = 0;
                tdir_t subdirnum = 1;
                while (TIFFReadDirectory(tif.get()))
                {
                    ASSERT_TRUE(isRequestedDirectory(tif.get(), 201 + i + n++));
                    /* Fails in 4.6.0 when SubIFD chaining is enabled. */
                    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), subdirnum);
                    subdirnum++;
                }
            }
            /* Activate the main IFD to reset the SubIFD loop list. */
            TIFFSetDirectory(tif.get(), 0);
            for (int i = numSubIfds - 1; i >= 0; i--)
            {
                ASSERT_EQ(TIFFSetSubDirectory(tif.get(), subIfdOffsets[i]), 1);
                ASSERT_TRUE(isRequestedDirectory(tif.get(), 200 + i));
                int n = 0;
                tdir_t subdirnum = 1;
                ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
                while (TIFFReadDirectory(tif.get()))
                {
                    ASSERT_TRUE(isRequestedDirectory(tif.get(), 201 + i + n++));
                    /* Fails in 4.6.0 when SubIFD chaining is enabled. */
                    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), subdirnum);
                    subdirnum++;
                }
            }
            ASSERT_EQ(TIFFSetDirectory(tif.get(), currentDirNumber), 1);
        }
        blnRead = TIFFReadDirectory(tif.get());
        currentDirNumber = TIFFCurrentDirectory(tif.get());
        if (blnRead)
        {
            ASSERT_EQ(currentDirNumber, (tdir_t)expectedDirNumber);
            ASSERT_TRUE(isRequestedDirectory(tif.get(), expectedDirNumber++));
        }
    } while (blnRead);

    /* Arbitrary directory loading with SubIFDs. */
    ASSERT_EQ(TIFFSetSubDirectory(tif.get(), subIfdOffsets[1]), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 201));
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);

    /* TIFFCheckpointDirectory() with SubIFDs.  SubIFDs cannot be
     * re-written to another location (TIFFRewriteDirectory() does not
     * support them); overwriting works. */
    tdir_t expectedCurdir = TIFFNumberOfDirectories(tif.get());
    TIFFCreateDirectory(tif.get());
    ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)expectedCurdir));
    numSubIfds = 1;
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_SUBIFD, numSubIfds, subIfdOffsets), 1);
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    /* Fails in 4.6.0. */
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
    ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), 700));
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE), 1);
    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    /* The next four checks fail in 4.6.0. */
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    expectedCurdir++;
    ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)expectedCurdir));
    ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
}

/* ported from test/test_directory.c (test_SetSubDirectory_failure)
 *
 * If TIFFSetSubDirectory() fails due to a TIFFReadDirectory() error,
 * subsequent TIFFSetDirectory() calls must recover a consistent state
 * (issue #618, merge request !543). */
TEST_P(DirectoryModes, SetSubDirectoryFailure)
{
    uint16_t numSubIfds = 1;
    toff_t subIfdOffsets[1] = {0};
    {
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), 300));
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SUBIFD, numSubIfds, subIfdOffsets),
            1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        /* The SubIFD is corrupted (no ImageWidth): "scanline size is
         * zero" errors are captured. */
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), 310, true));
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE),
            1);
        ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    }

    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 300));
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);

    void *ptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SUBIFD, &numSubIfds, &ptr), 1);
    memcpy(subIfdOffsets, ptr, numSubIfds * sizeof(subIfdOffsets[0]));
    if (!TIFFSetSubDirectory(tif.get(), subIfdOffsets[0]))
    {
        /* Setting back to the main directory would fail if absolute
         * seeking were not forced independent of TIFFReadDirectory()
         * success. */
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1)
            << "failed to reset from invalid SubIFD back to the main "
               "directory";
        ASSERT_TRUE(isRequestedDirectory(tif.get(), 300));
    }
    else
    {
        ASSERT_TRUE(isRequestedDirectory(tif.get(), 310));
    }
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
}

/* Adds an EXIF IFD with an identifying SubSecTimeOriginal to the file. */
void writeExifDirectory(TIFF *tif, int i, uint64_t *dirOffsetExif)
{
    char aux[128];
    ASSERT_EQ(TIFFCreateEXIFDirectory(tif), 0);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_EXIFVERSION, "0231"), 1);
    snprintf(aux, sizeof(aux), "EXIF-%d-EXIF", i);
    ASSERT_EQ(TIFFSetField(tif, EXIFTAG_SUBSECTIMEORIGINAL, aux), 1);
    ASSERT_EQ(TIFFWriteCustomDirectory(tif, dirOffsetExif), 1);
}

/* ported from test/test_directory.c (test_current_dirnum_incrementing)
 *
 * Up to 4.6.0 there are cases where tif_curdir is set inconsistently or
 * incorrectly, depending on the previous history. */
class DirNumIncrementing : public ::testing::TestWithParam<OpenMode>
{
  protected:
    void run(int testcase)
    {
        tdir_t expectedCurdir = (tdir_t)-1;
        tdir_t lastdir;
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);

        /* Standard case for writing sequential IFDs. */
        for (int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            expectedCurdir = (tdir_t)i;
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
        }

        /* Standard case for sequential reading up to the end. */
        expectedCurdir = 0;
        ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
        while (TIFFReadDirectory(tif.get()))
        {
            expectedCurdir++;
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
        }
        /* The last read (next offset 0) does not increment tif_curdir. */
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);

        /* Overwrite then rewrite IFD 0 and IFD 1: tif_curdir stays at
         * that IFD number. */
        expectedCurdir = 0;
        for (unsigned int i = 9; i < 11; i++)
        {
            ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
        }
        expectedCurdir = 1;
        for (unsigned int i = 8; i < 13; i += 4)
        {
            ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)i));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
        }

        /* Set IFD 0 and append new IFDs, with the handle state depending
         * on the testcase: kept open, reopened for writing (truncating),
         * or reopened for appending. */
        if (testcase == 0)
        {
            expectedCurdir = TIFFNumberOfDirectories(tif.get());
        }
        else if (testcase == 1)
        {
            tif.reset();
            tif = adopt(mem_.open(GetParam().mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            expectedCurdir = 0;
        }
        else if (testcase == 2)
        {
            expectedCurdir = TIFFNumberOfDirectories(tif.get());
            tif.reset();
            std::string strAux = GetParam().mode;
            strAux[0] = 'a';
            tif = adopt(mem_.open(strAux.c_str(), cap_.options()));
            ASSERT_NE(tif, nullptr);
        }
        for (unsigned int setdir = 0; setdir < 3; setdir += 2)
        {
            for (unsigned int i = 0; i < 2; i++)
            {
                if (testcase == 0)
                {
                    ASSERT_EQ(TIFFSetDirectory(tif.get(), setdir), 1);
                    TIFFCreateDirectory(tif.get());
                }
                ASSERT_NO_FATAL_FAILURE(
                    writePage(tif.get(), (int)expectedCurdir));
                ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
                /* Fails in 4.6.0, except for the TIFFOpen("w") case. */
                ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
                expectedCurdir++;
            }
        }

        /* Several TIFFCheckpointDirectory() sequences on a fresh IFD. */
        if (testcase == 0)
        {
            lastdir = TIFFNumberOfDirectories(tif.get()) - 1;
            expectedCurdir = lastdir + 1;
            TIFFSetDirectory(tif.get(), lastdir);
            TIFFCreateDirectory(tif.get());
        }
        else if (testcase == 1)
        {
            tif.reset();
            tif = adopt(mem_.open(GetParam().mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            expectedCurdir = 0;
        }
        ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)expectedCurdir));
        for (unsigned int i = 0; i < 2; i++)
        {
            ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
            /* Fails in 4.6.0 only in the second loop. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            if (i == 1)
            {
                TIFFSetField(tif.get(), TIFFTAG_PAGENAME, "6.th IFD rewritten");
            }
            ASSERT_EQ(TIFFCheckpointDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
        }

        /* TIFFRewriteDirectory() forces the IFD to another location and
         * sets up a new, empty IFD. */
        if (testcase == 0 || testcase == 2)
        {
            lastdir = TIFFNumberOfDirectories(tif.get()) - 1;
        }
        else
        {
            lastdir = expectedCurdir;
        }
        TIFFSetDirectory(tif.get(), lastdir);
        TIFFCreateDirectory(tif.get());
        expectedCurdir = lastdir + 1;
        for (unsigned int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)expectedCurdir));
            ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0 only in the second loop. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
            ASSERT_EQ(TIFFRewriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            expectedCurdir++;
            ASSERT_EQ(TIFFSetDirectory(tif.get(), 0u), 1);
            TIFFCreateDirectory(tif.get());
        }

        /* Custom-directory (EXIF) testing: writing one invalidates the
         * directory number. */
        if (testcase == 0 || testcase == 1)
        {
            lastdir = TIFFNumberOfDirectories(tif.get()) - 1;
        }
        else
        {
            lastdir = expectedCurdir - 1;
        }
        TIFFSetDirectory(tif.get(), lastdir);
        TIFFCreateDirectory(tif.get());
        expectedCurdir = lastdir + 1;
        uint64_t offsetExifBase[2];
        for (unsigned int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), (int)expectedCurdir));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0 only in the second loop. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            ASSERT_NO_FATAL_FAILURE(
                writeExifDirectory(tif.get(), (int)i, &offsetExifBase[i]));
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)-1);
            ASSERT_EQ(TIFFSetDirectory(tif.get(), expectedCurdir), 1);
            ASSERT_EQ(
                TIFFSetField(tif.get(), TIFFTAG_EXIFIFD, offsetExifBase[i]), 1);
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            expectedCurdir++;
            ASSERT_EQ(TIFFSetDirectory(tif.get(), 0u), 1);
            TIFFCreateDirectory(tif.get());
        }
        for (unsigned int i = 0; i < 2; i++)
        {
            ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), offsetExifBase[i]), 1);
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        }

        /* Failures of TIFFReadDirectory() and TIFFSetDirectory() on a
         * corrupted IFD 2: curdir is still incremented because parts of
         * the corrupt IFD are read in. */
        uint64_t offsetBase[4];
        tif.reset();
        tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        expectedCurdir = 0;
        for (int i = 0; i < 3; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writePage(tif.get(), i, i == 2));
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            offsetBase[i] = TIFFCurrentDirOffset(tif.get());
            ASSERT_EQ(TIFFCurrentDirectory(tif.get()), expectedCurdir);
            expectedCurdir++;
        }
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0u), 1);
        offsetBase[0] = TIFFCurrentDirOffset(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 1u), 1);
        offsetBase[1] = TIFFCurrentDirOffset(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 1u);
        ASSERT_EQ(TIFFReadDirectory(tif.get()), 0)
            << "TIFFReadDirectory() for the corrupt IFD 2 was expected to "
               "fail";
        offsetBase[2] = TIFFCurrentDirOffset(tif.get());
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0u), 1);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 2), 0)
            << "TIFFSetDirectory(2) was expected to fail";
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);
        ASSERT_EQ(TIFFSetDirectory(tif.get(), 0u), 1);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
        ASSERT_EQ(TIFFSetSubDirectory(tif.get(), offsetBase[2]), 0)
            << "TIFFSetSubDirectory() on the corrupt IFD was expected to "
               "fail";
        /* Fails in 4.6.0. */
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 2u);

        /* On a non-valid IFD offset, tif_curdir becomes "unknown". */
        ASSERT_EQ(TIFFSetSubDirectory(tif.get(), 10), 0);
        /* Fails in 4.6.0. */
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)-1);
        TIFFSetSubDirectory(tif.get(), offsetBase[0]);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), 0u);

        /* TIFFSetSubDirectory(0) invalidates the active IFD. */
        TIFFSetSubDirectory(tif.get(), 0);
        ASSERT_EQ(TIFFCurrentDirectory(tif.get()), (tdir_t)-1);

        /* IFD index incrementing when fetching the directory fails.  The
         * file is patched by writing bytes directly, so this part handles
         * only little-endian classic TIFF. */
        if (!(TIFFIsBigEndian(tif.get()) || TIFFIsBigTIFF(tif.get())))
        {
            TIFF *t = tif.get();
            TIFFSeekProc seekProc = TIFFGetSeekProc(t);
            TIFFReadWriteProc readProc = TIFFGetReadProc(t);
            TIFFReadWriteProc writeProc = TIFFGetWriteProc(t);

            /* Patch the next-IFD offset of IFD 2 (which is 0) with the
             * offset of its own tail, creating an IFD 3 with no elements
             * at the end of the file. */
            (void)seekProc(TIFFClientdata(t), offsetBase[2], 0);
            uint16_t cnt = 0;
            (void)readProc(TIFFClientdata(t), &cnt, 2);
            if (TIFFIsByteSwapped(t))
            {
                TIFFSwabShort(&cnt);
            }
            const uint64_t ss = (uint64_t)seekProc(
                TIFFClientdata(t), offsetBase[2] + (uint64_t)cnt * 12 + 2, 0);
            uint32_t wt = (uint32_t)ss;
            if (TIFFIsByteSwapped(t))
            {
                TIFFSwabLong(&wt);
            }
            (void)writeProc(TIFFClientdata(t), &wt, 4);

            /* TIFFNumberOfDirectories() omits the invalid fourth IFD. */
            (void)TIFFNumberOfDirectories(t);
            TIFFSetDirectory(t, 0);
            ASSERT_EQ(TIFFCurrentDirectory(t), 0u);
            ASSERT_EQ(TIFFSetDirectory(t, 3), 0)
                << "TIFFSetDirectory(3) for the dangling IFD was expected "
                   "to fail";
            /* Fails in 4.6.0: the invalid IFD 3 was not read in, so
             * curdir is the non-existing directory marker. */
            ASSERT_EQ(TIFFCurrentDirectory(t), (tdir_t)-1);

            /* Point IFD 3 into the middle of the file, where it has a
             * non-valid dircount of 0. */
            (void)seekProc(TIFFClientdata(t),
                           offsetBase[2] + (uint64_t)cnt * 12 + 2, 0);
            wt = (uint32_t)(offsetBase[1] + 8);
            if (TIFFIsByteSwapped(t))
            {
                TIFFSwabLong(&wt);
            }
            (void)writeProc(TIFFClientdata(t), &wt, 4);

            (void)TIFFNumberOfDirectories(t);
            TIFFSetDirectory(t, 0);
            ASSERT_EQ(TIFFCurrentDirectory(t), 0u);
            ASSERT_EQ(TIFFSetDirectory(t, 3), 0)
                << "TIFFSetDirectory(3) for the zero-count IFD was "
                   "expected to fail";
            /* Fails in 4.6.0. */
            ASSERT_EQ(TIFFCurrentDirectory(t), (tdir_t)-1);
        }
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_P(DirNumIncrementing, KeepHandleOpen) { run(0); }

TEST_P(DirNumIncrementing, ReopenTruncating) { run(1); }

TEST_P(DirNumIncrementing, ReopenAppending) { run(2); }

/* ported from test/test_directory.c (test_solitary_custom_directory)
 *
 * Writing and reading a custom directory only (solitary) without having
 * touched a normal directory (issue #643: with the "h" open option the
 * default directory was not initialized, so TIFFSetField()/TIFFGetField()
 * within TIFFReadCustomDirectory() failed or crashed). */
TEST_P(DirectoryModes, SolitaryCustomDirectory)
{
    {
        /* A dummy file without an IFD. */
        TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFFSetField(tif.get(), TIFFTAG_DOCUMENTNAME, "DocName");
    }

    uint64_t offsetExif = 0;
    {
        /* "h" reads the TIFF header only and does not load the first
         * directory. */
        TiffPtr tif = adopt(mem_.open("r+h", cap_.options()));
        ASSERT_NE(tif, nullptr);
        /* This TIFFSetField() failed or crashed before the fix. */
        TIFFSetField(tif.get(), TIFFTAG_DOCUMENTNAME, "DocName");
        ASSERT_NO_FATAL_FAILURE(writeExifDirectory(tif.get(), 0, &offsetExif));
    }

    TiffPtr tif = adopt(mem_.open("rh", cap_.options()));
    ASSERT_NE(tif, nullptr);
    /* This read caused a segfault with "h" before the fix. */
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), offsetExif), 1);
}

INSTANTIATE_TEST_SUITE_P(OpenModes, DirectoryModes,
                         ::testing::ValuesIn(kOpenModes),
                         [](const ::testing::TestParamInfo<OpenMode> &info)
                         { return std::string(info.param.name); });
INSTANTIATE_TEST_SUITE_P(OpenModes, DirNumIncrementing,
                         ::testing::ValuesIn(kOpenModes),
                         [](const ::testing::TestParamInfo<OpenMode> &info)
                         { return std::string(info.param.name); });

/* ===================================================================== */
/* ported from test/test_IFD_enlargement.c                               */
/*                                                                       */
/* TIFFWriteDirectory() must re-write an already written IFD to a        */
/* different location when it has grown (more tags or more data), and    */
/* overwrite it in place when it has not.                                */
/* ===================================================================== */

constexpr uint16_t kEnlargeSpp = 3;
constexpr uint16_t kEnlargeBps = 8;

/* Writes pixel data as scanlines or tiles, capturing the last line. */
void writeImageData(TIFF *tif, uint16_t width, uint16_t length, bool tiled,
                    unsigned int pixval, unsigned char *lastLine,
                    size_t lastLineMax)
{
    size_t bufLen;
    constexpr unsigned int bpsmod = 1u << kEnlargeBps;
    if (tiled)
    {
        int tlwidth = 0;
        int tllength = 0;
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tlwidth), 1);
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILELENGTH, &tllength), 1);
        bufLen = (size_t)TIFFTileSize(tif);
    }
    else
    {
        bufLen = (((size_t)width * kEnlargeSpp * kEnlargeBps) + 7) / 8;
    }
    std::vector<unsigned char> line(bufLen);
    line[0] = (unsigned char)((pixval * 100) % bpsmod);
    line[1] = (unsigned char)(127 % bpsmod);
    line[2] = (unsigned char)(255 % bpsmod);
    for (size_t x = kEnlargeSpp; x + 2 < bufLen; x += kEnlargeSpp)
    {
        line[x] = (unsigned char)(10 % bpsmod);
        line[x + 1] = (unsigned char)((x * 40) % bpsmod);
        line[x + 2] = (unsigned char)((x * 70) % bpsmod);
    }
    if (tiled)
    {
        const uint32_t numtiles = TIFFNumberOfTiles(tif);
        for (uint32_t i = 0; i < numtiles; i++)
        {
            ASSERT_NE(TIFFWriteEncodedTile(tif, i, line.data(), 0), -1);
            if (lastLine != nullptr && i == numtiles - 1)
            {
                memcpy(lastLine, line.data(), std::min(bufLen, lastLineMax));
            }
            line[0] = (unsigned char)(((unsigned int)line[0] + 35) % bpsmod);
        }
    }
    else
    {
        for (int i = 0; i < length; i++)
        {
            ASSERT_NE(TIFFWriteScanline(tif, line.data(), (uint32_t)i, 0), -1);
            if (lastLine != nullptr && i == length - 1)
            {
                memcpy(lastLine, line.data(), std::min(bufLen, lastLineMax));
            }
            line[0] = (unsigned char)(((unsigned int)line[0] + 30) % bpsmod);
        }
    }
}

/* Fills the active IFD (strips or 16x16 tiles) and optionally the image
 * data. */
void writeEnlargementPage(TIFF *tif, uint16_t width, uint16_t length,
                          bool tiled, int ifdPageNum, bool writeData,
                          unsigned char *lastLine, size_t lastLineMax)
{
    char pageName[128];
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, kEnlargeBps), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, kEnlargeSpp), 1);
    if (tiled)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILEWIDTH, 16), 1);
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_TILELENGTH, 16), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1), 1);
    }
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    snprintf(pageName, sizeof(pageName), "%d th. IFD", ifdPageNum);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PAGENAME, pageName), 1);
    if (writeData)
    {
        ASSERT_NO_FATAL_FAILURE(writeImageData(tif, width, length, tiled,
                                               (unsigned)ifdPageNum, lastLine,
                                               lastLineMax));
    }
}

class IfdEnlargement : public ::testing::TestWithParam<OpenMode>
{
  protected:
    static constexpr int kMaxIfds = 4;

    void run(bool strileWriting, int numIFDs, uint16_t width, uint16_t length,
             bool tiled)
    {
        ASSERT_LE(numIFDs, kMaxIfds);
        MemoryTiff mem;
        ErrorCapture cap;
        uint64_t offsetBase[kMaxIfds] = {0};
        uint64_t offsetNew[kMaxIfds] = {0};
        unsigned char bufLine[kMaxIfds + 1][1024];
        char xmldata[20];
        const char xmldata0[] = "XMLb";
        const char xmldata1[] = "XML data package";
        const char xmldata2[] = "XML data package even longer";

        TiffPtr tif = adopt(mem.open(GetParam().mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        for (int i = 0; i < numIFDs; i++)
        {
            ASSERT_NO_FATAL_FAILURE(
                writeEnlargementPage(t, width, length, tiled, i, !strileWriting,
                                     &bufLine[i][0], sizeof(bufLine[i])));
            /* xmldata is 9 bytes (17 for BigTIFF): too large for the
             * entry itself and able to cover two strile offsets when the
             * XmlPacket contents are reduced. */
            if (TIFFIsBigTIFF(t))
            {
                strcpy(xmldata, "XML-ABCDEABCDEFGH");
            }
            else
            {
                strcpy(xmldata, "XML-ABCDE");
            }
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_XMLPACKET,
                                   (uint32_t)strlen(xmldata), xmldata),
                      1);
            if (strileWriting)
            {
                ASSERT_EQ(TIFFDeferStrileArrayWriting(t), 1);
                ASSERT_EQ(TIFFWriteCheck(t, tiled, nullptr), 1);
            }
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }

        /* IFD offsets before the image data is written. */
        for (int i = numIFDs - 1; i >= 0; i--)
        {
            TIFFSetDirectory(t, (tdir_t)i);
            offsetBase[i] = TIFFCurrentDirOffset(t);
        }
        if (strileWriting)
        {
            for (int i = 0; i < numIFDs; i++)
            {
                /* The first TIFFForceStrileArrayWriting() prepares the
                 * flags and memory, the second (after the data) fills the
                 * array with the final offsets. */
                TIFFSetDirectory(t, (tdir_t)i);
                ASSERT_EQ(TIFFForceStrileArrayWriting(t), 1);
                ASSERT_NO_FATAL_FAILURE(
                    writeImageData(t, width, length, tiled, (unsigned)(5 * i),
                                   &bufLine[i][0], sizeof(bufLine[i])));
                ASSERT_EQ(TIFFFlushData(t), 1);
                ASSERT_EQ(TIFFForceStrileArrayWriting(t), 1);
            }
        }
        /* The IFD offsets must not have changed. */
        for (int i = numIFDs - 1; i >= 0; i--)
        {
            TIFFSetDirectory(t, (tdir_t)i);
            ASSERT_EQ(TIFFCurrentDirOffset(t), offsetBase[i])
                << "unexpected change of offset of IFD " << i;
        }

        /* Over-writing with fewer bytes leaves some bytes of the larger
         * previous IFD unused but keeps the offset, except where the
         * strile arrays now land in the IFD space. */
        TIFFSetDirectory(t, 0);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_XMLPACKET, (uint32_t)strlen(xmldata0),
                               xmldata0),
                  1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
        TIFFSetDirectory(t, 0);
        const uint64_t off0AfterShrink = TIFFCurrentDirOffset(t);
        if (!strileWriting)
        {
            EXPECT_EQ(offsetBase[0], off0AfterShrink)
                << "directory 0 moved on a shrinking overwrite";
        }
        else
        {
            const bool manyStriles =
                numIFDs > 1 &&
                (tiled ? TIFFNumberOfTiles(t) > 2 : TIFFNumberOfStrips(t) > 2);
            if (manyStriles)
            {
                EXPECT_NE(offsetBase[0], off0AfterShrink)
                    << "directory 0 did not move although the strile "
                       "array no longer fits";
            }
            else
            {
                EXPECT_EQ(offsetBase[0], off0AfterShrink)
                    << "directory 0 moved although the strile array fits";
            }
        }

        /* Enlarging IFD 0 re-writes it elsewhere. */
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_XMLPACKET, (uint32_t)strlen(xmldata1),
                               xmldata1),
                  1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
        ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
        offsetNew[0] = TIFFCurrentDirOffset(t);
        EXPECT_NE(offsetBase[0], offsetNew[0])
            << "directory 0 did not move on an enlarging rewrite";

        if (numIFDs > 1)
        {
            /* Enlarge IFD 1 by adding a new tag. */
            ASSERT_EQ(TIFFReadDirectory(t), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION,
                                   "WGS 84 / UTM zone 1N|WGS 84|"),
                      1);
            const uint64_t before = TIFFCurrentDirOffset(t);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
            TIFFSetDirectory(t, 1);
            offsetNew[1] = TIFFCurrentDirOffset(t);
            EXPECT_NE(before, offsetNew[1])
                << "directory 1 did not move on an enlarging rewrite";
        }

        /* Overwriting the old, invalidated IFD 0 works, except with
         * strile-array writing where the striles now land in the IFD
         * space (unless the file has one IFD, or few striles that fit
         * where the XmlPacket shrank). */
        ASSERT_EQ(TIFFSetSubDirectory(t, offsetBase[0]), 1);
        const uint32_t numStriles =
            tiled ? TIFFNumberOfTiles(t) : TIFFNumberOfStrips(t);
        const bool overwriteWorks =
            !strileWriting || numIFDs <= 1 || (tiled && numStriles <= 1);
        if (overwriteWorks)
        {
            ASSERT_EQ(TIFFWriteDirectory(t), 1)
                << "overwriting the invalidated directory failed";
        }
        else
        {
            const int ret = TIFFWriteDirectory(t);
            if (numStriles > 2)
            {
                EXPECT_EQ(ret, 0) << "was expected to fail but succeeded";
            }
        }

        /* Re-writing (enlarging) the already invalidated IFD 0 fails. */
        ASSERT_EQ(TIFFSetSubDirectory(t, offsetBase[0]), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_XMLPACKET, (uint32_t)strlen(xmldata1),
                               xmldata1),
                  1);
        EXPECT_EQ(TIFFWriteDirectory(t), 0)
            << "re-writing an invalidated directory was expected to fail";

        /* With a valid IFD: re-read it with TIFFSetSubDirectory() and
         * re-write it (overwritten when at EOF, i.e. numIFDs == 1). */
        ASSERT_EQ(TIFFSetSubDirectory(t, offsetNew[0]), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_XMLPACKET, (uint32_t)strlen(xmldata2),
                               xmldata2),
                  1);
        const uint64_t before = TIFFCurrentDirOffset(t);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
        TIFFSetDirectory(t, 0);
        offsetNew[0] = TIFFCurrentDirOffset(t);
        if (numIFDs > 1)
        {
            EXPECT_NE(before, offsetNew[0])
                << "directory 0 did not move on an enlarging rewrite";
        }

        /* Reopen and check directories and the last image line. */
        tif.reset();
        tif = adopt(mem.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        t = tif.get();
        for (int i = 0; i < numIFDs; i++)
        {
            ASSERT_EQ(TIFFSetDirectory(t, (tdir_t)i), 1);
            if (i < 2)
            {
                EXPECT_EQ(TIFFCurrentDirOffset(t), offsetNew[i])
                    << "directory " << i << " moved unexpectedly";
            }
            ASSERT_TRUE(isRequestedDirectory(t, i));
            tmsize_t bytesRead;
            if (tiled)
            {
                const uint32_t numtiles = TIFFNumberOfTiles(t);
                ASSERT_LE(TIFFTileSize64(t), sizeof(bufLine[kMaxIfds]));
                bytesRead = TIFFReadEncodedTile(
                    t, numtiles - 1, &bufLine[kMaxIfds][0], sizeof(bufLine[0]));
            }
            else
            {
                ASSERT_LE(TIFFScanlineSize64(t), sizeof(bufLine[kMaxIfds]));
                bytesRead = TIFFReadScanline(t, &bufLine[kMaxIfds][0],
                                             (uint32_t)(length - 1), 0);
            }
            ASSERT_GT(bytesRead, 0) << "reading IFD " << i << " last line";
            for (tmsize_t k = 0; k < bytesRead; k++)
            {
                ASSERT_EQ(bufLine[kMaxIfds][k], bufLine[i][k])
                    << "IFD " << i << " last line byte " << k;
            }
        }
    }
};

TEST_P(IfdEnlargement, Striped)
{
    for (const bool strileWriting : {false, true})
    {
        SCOPED_TRACE(strileWriting ? "strile-array writing" : "plain");
        for (const auto &[numIFDs, width, length] : {std::tuple{1, 1, 2},
                                                     {1, 6, 12},
                                                     {2, 1, 2},
                                                     {2, 6, 12},
                                                     {3, 1, 2},
                                                     {3, 6, 12},
                                                     {3, 40, 22},
                                                     {1, 20, 10},
                                                     {2, 20, 10},
                                                     {3, 20, 10}})
        {
            SCOPED_TRACE("numIFDs=" + std::to_string(numIFDs) + " " +
                         std::to_string(width) + "x" + std::to_string(length));
            ASSERT_NO_FATAL_FAILURE(run(strileWriting, numIFDs, (uint16_t)width,
                                        (uint16_t)length, false));
        }
    }
}

TEST_P(IfdEnlargement, Tiled)
{
    for (const bool strileWriting : {false, true})
    {
        SCOPED_TRACE(strileWriting ? "strile-array writing" : "plain");
        for (const auto &[numIFDs, width, length] : {std::tuple{1, 1, 2},
                                                     {1, 6, 12},
                                                     {2, 1, 2},
                                                     {2, 6, 12},
                                                     {3, 1, 2},
                                                     {3, 6, 12},
                                                     {3, 40, 22},
                                                     {1, 20, 10},
                                                     {2, 20, 10},
                                                     {3, 20, 10}})
        {
            SCOPED_TRACE("numIFDs=" + std::to_string(numIFDs) + " " +
                         std::to_string(width) + "x" + std::to_string(length));
            ASSERT_NO_FATAL_FAILURE(run(strileWriting, numIFDs, (uint16_t)width,
                                        (uint16_t)length, true));
        }
    }
}

INSTANTIATE_TEST_SUITE_P(OpenModes, IfdEnlargement,
                         ::testing::ValuesIn(kOpenModes),
                         [](const ::testing::TestParamInfo<OpenMode> &info)
                         { return std::string(info.param.name); });

/* ported from test/test_IFD_enlargement.c (test_EXIF_enlargement):
 * custom IFDs are overwritten when they have not grown and re-written to
 * another location when they have. */
void runExifEnlargement(const char *mode)
{
    constexpr uint16_t kW = 1;
    constexpr uint16_t kL = 2;
    MemoryTiff mem;
    ErrorCapture cap;
    uint64_t offsetExifBase[2];
    uint64_t offsetExifNew[2];
    char aux[128];

    TiffPtr tif = adopt(mem.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    for (int i = 0; i < 2; i++)
    {
        ASSERT_NO_FATAL_FAILURE(
            writeEnlargementPage(t, kW, kL, false, i, true, nullptr, 0));
        /* A dummy EXIFIFD value reserves space in the IFD. */
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, (uint64_t)0), 1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
        ASSERT_NO_FATAL_FAILURE(writeExifDirectory(t, i, &offsetExifBase[i]));
        ASSERT_EQ(TIFFSetDirectory(t, (tdir_t)i), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, offsetExifBase[i]), 1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
    }

    /* Over-writing the EXIF directory with fewer bytes keeps its
     * offset. */
    char *pAscii0 = nullptr;
    char *pAscii1 = nullptr;
    ASSERT_EQ(TIFFReadEXIFDirectory(t, offsetExifBase[0]), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_EXIFVERSION, &pAscii0), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_SUBSECTIMEORIGINAL, &pAscii1), 1);
    snprintf(aux, sizeof(aux), "EXIF-%d-XX", 0);
    ASSERT_EQ(TIFFSetField(t, EXIFTAG_SUBSECTIMEORIGINAL, aux), 1);
    ASSERT_EQ(TIFFWriteCustomDirectory(t, &offsetExifNew[0]), 1);
    ASSERT_EQ(offsetExifBase[0], offsetExifNew[0])
        << "EXIF IFD 0 moved on a shrinking overwrite";
    ASSERT_EQ(TIFFReadEXIFDirectory(t, offsetExifNew[0]), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_SUBSECTIMEORIGINAL, &pAscii1), 1);
    EXPECT_STREQ(pAscii1, aux);

    /* EXIF IFD 1 is at EOF, so even an enlargement overwrites it. */
    ASSERT_EQ(TIFFReadEXIFDirectory(t, offsetExifBase[1]), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_EXIFVERSION, &pAscii0), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_SUBSECTIMEORIGINAL, &pAscii1), 1);
    ASSERT_EQ(TIFFSetField(t, EXIFTAG_FLASH, 44), 1);
    ASSERT_EQ(TIFFWriteCustomDirectory(t, &offsetExifNew[1]), 1);
    EXPECT_EQ(offsetExifBase[1], offsetExifNew[1])
        << "EXIF IFD 1 at EOF moved on an enlarging rewrite";

    /* Enlarging EXIF IFD 0 re-writes it; the offset in the main IFD then
     * needs an update. */
    ASSERT_EQ(TIFFReadEXIFDirectory(t, offsetExifBase[0]), 1);
    ASSERT_EQ(
        TIFFSetField(t, EXIFTAG_SPECTRALSENSITIVITY, "EXIF-0-enlargement-EXIF"),
        1);
    ASSERT_EQ(TIFFWriteCustomDirectory(t, &offsetExifNew[0]), 1);
    ASSERT_NE(offsetExifBase[0], offsetExifNew[0])
        << "EXIF IFD 0 did not move on an enlarging rewrite";
    ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, offsetExifNew[0]), 1);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);

    ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
    ASSERT_TRUE(isRequestedDirectory(t, 1));
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    ASSERT_TRUE(isRequestedDirectory(t, 0));
}

TEST(IfdEnlargementCustom, ExifClassic) { runExifEnlargement("w"); }

TEST(IfdEnlargementCustom, ExifBigTiff) { runExifEnlargement("w8"); }

/* ported from test/test_IFD_enlargement.c (test_SubIFD_enlargement):
 * SubIFDs can be overwritten but not re-written to another location,
 * because TIFFWriteDirectory() cannot know which main IFD held the SubIFD
 * offset. */
void runSubIfdEnlargement(const char *mode)
{
    constexpr uint16_t kW = 1;
    constexpr uint16_t kL = 2;
    constexpr int kDirs = 2;
    constexpr int kSubIfds = 3;
    uint16_t numSubIfds = kSubIfds;
    toff_t subIfdOffsets[kSubIfds] = {0};
    int blnWriteSubIfd = 0;
    int iIfd = 0;
    int iSubIfd = 0;
    uint64_t offsetBase[kDirs];
    MemoryTiff mem;
    ErrorCapture cap;

    {
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        for (int i = 0; i < kDirs + kSubIfds; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writeEnlargementPage(
                tif.get(), kW, kL, false,
                blnWriteSubIfd ? 200 + iSubIfd++ : iIfd++, true, nullptr, 0));
            if (blnWriteSubIfd)
            {
                ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE,
                                       FILETYPE_REDUCEDIMAGE),
                          1);
            }
            if (i == 0)
            {
                blnWriteSubIfd = 1;
                ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBIFD, numSubIfds,
                                       subIfdOffsets),
                          1);
            }
            ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
            if (iSubIfd >= numSubIfds)
            {
                blnWriteSubIfd = 0;
            }
        }
    }

    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFNumberOfDirectories(t), (tdir_t)kDirs);
    TIFFSetDirectory(t, 1);
    offsetBase[1] = TIFFCurrentDirOffset(t);
    TIFFSetDirectory(t, 0);
    offsetBase[0] = TIFFCurrentDirOffset(t);

    void *ptr;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_SUBIFD, &numSubIfds, &ptr), 1);
    memcpy(subIfdOffsets, ptr, numSubIfds * sizeof(subIfdOffsets[0]));

    /* Overwrite a SubIFD with a smaller text. */
    ASSERT_EQ(TIFFSetSubDirectory(t, subIfdOffsets[0]), 1);
    ASSERT_TRUE(isRequestedDirectory(t, 200));
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PAGENAME, "99 th. X"), 1);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);

    /* Enlarging a SubIFD fails. */
    ASSERT_EQ(TIFFSetSubDirectory(t, subIfdOffsets[1]), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PAGENAME,
                           "Long Pagename to trigger re-writing"),
              1);
    EXPECT_EQ(TIFFWriteDirectory(t), 0)
        << "re-writing a SubIFD was expected to fail";

    /* The main IFDs are untouched. */
    ASSERT_EQ(TIFFSetDirectory(t, 1), 1);
    ASSERT_TRUE(isRequestedDirectory(t, 1));
    EXPECT_EQ(offsetBase[1], TIFFCurrentDirOffset(t));
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    ASSERT_TRUE(isRequestedDirectory(t, 0));
    EXPECT_EQ(offsetBase[0], TIFFCurrentDirOffset(t));

    /* The SubIFDs hold the overwritten and original names. */
    for (int i = 0; i < kSubIfds; i++)
    {
        ASSERT_EQ(TIFFSetSubDirectory(t, subIfdOffsets[i]), 1);
        ASSERT_TRUE(isRequestedDirectory(t, i == 0 ? 99 : 200 + i));
    }
}

TEST(IfdEnlargementCustom, SubIfdClassic) { runSubIfdEnlargement("w"); }

TEST(IfdEnlargementCustom, SubIfdBigTiff) { runSubIfdEnlargement("w8"); }

/* ported from test/test_IFD_enlargement.c (test_CheckpointDirectory):
 * a checkpointed IFD is overwritten when it has not grown and written to
 * another location when it has. */
void runCheckpointEnlargement(const char *mode)
{
    constexpr uint16_t kW = 1;
    constexpr uint16_t kL = 2;
    MemoryTiff mem;
    ErrorCapture cap;
    uint64_t offsetBase[2];
    uint64_t offsetNew[2];
    char aux[128];

    {
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        for (int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(
                writeEnlargementPage(t, kW, kL, false, i, true, nullptr, 0));
            ASSERT_EQ(TIFFCheckpointDirectory(t), 1);
            offsetBase[i] = offsetNew[i] = TIFFCurrentDirOffset(t);
            if (i == 1)
            {
                /* Provoke the checkpointed IFD to be re-written by
                 * TIFFWriteDirectory(). */
                snprintf(aux, sizeof(aux), "%d th. IMG", i);
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION, aux), 1);
            }
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
            /* The first IFD is overwritten (same offset); the second is
             * re-written (different offset). */
            ASSERT_EQ(TIFFSetDirectory(t, (tdir_t)i), 1);
            const uint64_t off = TIFFCurrentDirOffset(t);
            if (i == 0)
            {
                EXPECT_EQ(off, offsetBase[i]);
            }
            else
            {
                EXPECT_NE(off, offsetBase[i]);
            }
            offsetNew[i] = off;
            TIFFCreateDirectory(t);
        }
    }

    {
        TiffPtr tif = adopt(mem.open("r+", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        /* The first IFD is read.  Change something and checkpoint it
         * several times. */
        snprintf(aux, sizeof(aux), "%d th. IFD", 9);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PAGENAME, aux), 1);
        ASSERT_EQ(TIFFCheckpointDirectory(t), 1);
        EXPECT_EQ(TIFFCurrentDirOffset(t), offsetBase[0]);
        /* An additional tag provokes a re-write. */
        snprintf(aux, sizeof(aux), "%d th. IMG YYY", 9);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION, aux), 1);
        ASSERT_EQ(TIFFCheckpointDirectory(t), 1);
        EXPECT_NE(TIFFCurrentDirOffset(t), offsetBase[0]);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);
    }

    TiffPtr tif = adopt(mem.open("r+", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 1));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_TRUE(isRequestedDirectory(tif.get(), 9));
}

TEST(IfdEnlargementCustom, CheckpointClassic) { runCheckpointEnlargement("w"); }

TEST(IfdEnlargementCustom, CheckpointBigTiff)
{
    runCheckpointEnlargement("w8");
}

/* ported from test/test_IFD_enlargement.c (test_OddDataSizes):
 * the IFD write pointer always advances to even addresses, leaving 1-byte
 * gaps in the data space for data outside IFD entries. */
TEST(IfdEnlargementCustom, OddDataSizes)
{
    constexpr uint16_t kW = 1;
    constexpr uint16_t kL = 2;
    MemoryTiff mem;
    ErrorCapture cap;

    TiffPtr tif = adopt(mem.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    /* A 15-byte field (14 bytes + NUL).  Set before the other tags,
     * otherwise its data lands at EOF, where no gap is inserted. */
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION, "123456789ABCDE"), 1);
    ASSERT_NO_FATAL_FAILURE(
        writeEnlargementPage(t, kW, kL, false, 0, true, nullptr, 0));
    ASSERT_EQ(TIFFWriteDirectory(t), 1);
    /* More data so that IFD 0 does not end at EOF. */
    ASSERT_NO_FATAL_FAILURE(
        writeEnlargementPage(t, kW, kL, false, 1, true, nullptr, 0));

    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    const uint64_t offsetBase = TIFFCurrentDirOffset(t);

    /* A 16-byte field still fits: the 1-byte gap is used, and the IFD is
     * overwritten in place. */
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION, "123456789ABCDEF"), 1);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    EXPECT_EQ(TIFFCurrentDirOffset(t), offsetBase)
        << "IFD was re-written although the odd-size gap could be used";

    /* A 17-byte field no longer fits: the IFD is re-written. */
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEDESCRIPTION, "123456789ABCDEFX"), 1);
    ASSERT_EQ(TIFFWriteDirectory(t), 1);
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    EXPECT_NE(TIFFCurrentDirOffset(t), offsetBase)
        << "IFD was not re-written although it grew";
}

} // namespace
