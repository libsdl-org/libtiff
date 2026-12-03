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

const UnlinkCase kUnlinkCases[] = {
    {"First", 1, {"ifd1", "ifd2"}},
    {"Middle", 2, {"ifd0", "ifd2"}},
    {"Last", 3, {"ifd0", "ifd1"}},
};

INSTANTIATE_TEST_SUITE_P(Directory, Unlink, ::testing::ValuesIn(kUnlinkCases),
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

} // namespace
