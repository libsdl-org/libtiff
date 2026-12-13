// Unit tests for _TIFFReadDirEntryCheckedRational() (tif_dirread.c).
//
// The function is an internal (unexported) symbol declared in tiffiop.h; the
// tests link it through the static libtiff archive with ordinary linkage.
//
// Contract pinned here: the entry's value field holds the file offset of two
// 32-bit words (classic TIFF) or the eight inline bytes (BigTIFF); the words
// are numerator then denominator, byte-swapped if TIFF_SWAB is set. The result
// is numerator / denominator in double precision, except that a zero
// numerator or zero denominator yields 0.0 with TIFFReadDirEntryErrOk (no
// error, no division by zero).

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "tiff_test_support.h"
#include "tiffiop.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

constexpr uint32_t kDataOffset = 64;

uint32_t bswap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) |
           (v << 24);
}

// Open a handle, with the 8 rational bytes placed at kDataOffset in the
// backing store (classic TIFF). The open mode selects the byte order: a file
// whose order differs from the host has TIFF_SWAB set on the handle.
struct Fixture
{
    MemoryTiff mem;
    ErrorCapture cap;
    TIFF *tif = nullptr;

    bool open(const char *mode)
    {
        tif = mem.open(mode, cap.options());
        return tif != nullptr;
    }

    ~Fixture()
    {
        if (tif)
        {
            TIFFClose(tif);
        }
    }

    // Store the numerator/denominator words as they would appear in the
    // file; when the handle swabs, they are stored byte-swapped.
    void putWords(uint32_t num, uint32_t den)
    {
        const bool swab = (tif->tif_flags & TIFF_SWAB) != 0;
        uint32_t w[2] = {swab ? bswap32(num) : num, swab ? bswap32(den) : den};
        if (mem.data().size() < kDataOffset + 8)
        {
            mem.data().resize(kDataOffset + 8);
        }
        std::memcpy(&mem.data()[kDataOffset], w, 8);
    }

    TIFFDirEntry classicEntry() const
    {
        const bool swab = (tif->tif_flags & TIFF_SWAB) != 0;
        TIFFDirEntry de;
        std::memset(&de, 0, sizeof(de));
        de.tdir_type = TIFF_RATIONAL;
        de.tdir_count = 1;
        de.tdir_offset.toff_long = swab ? bswap32(kDataOffset) : kDataOffset;
        return de;
    }

    TIFFDirEntry bigEntry(uint32_t num, uint32_t den) const
    {
        const bool swab = (tif->tif_flags & TIFF_SWAB) != 0;
        uint32_t w[2] = {swab ? bswap32(num) : num, swab ? bswap32(den) : den};
        TIFFDirEntry de;
        std::memset(&de, 0, sizeof(de));
        de.tdir_type = TIFF_RATIONAL;
        de.tdir_count = 1;
        std::memcpy(&de.tdir_offset, w, 8);
        return de;
    }
};

TEST(DirreadRational, NormalClassic)
{
    Fixture f;
    ASSERT_TRUE(f.open("w"));
    ASSERT_FALSE(f.tif->tif_flags & TIFF_SWAB);
    f.putWords(1, 2);
    TIFFDirEntry de = f.classicEntry();
    double v = -1.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 0.5);
}

TEST(DirreadRational, LargeAndImproperValues)
{
    Fixture f;
    ASSERT_TRUE(f.open("w"));
    f.putWords(0xFFFFFFFFu, 1);
    TIFFDirEntry de = f.classicEntry();
    double v = 0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 4294967295.0); // numerator treated as unsigned
    f.putWords(7, 2);
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 3.5);
}

TEST(DirreadRational, ZeroDenominatorIsZeroNotError)
{
    Fixture f;
    ASSERT_TRUE(f.open("w"));
    f.putWords(5, 0);
    TIFFDirEntry de = f.classicEntry();
    double v = -1.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_EQ(v, 0.0);
    EXPECT_TRUE(f.cap.errors().empty());
    EXPECT_TRUE(f.cap.warnings().empty());
}

TEST(DirreadRational, ZeroNumerator)
{
    Fixture f;
    ASSERT_TRUE(f.open("w"));
    f.putWords(0, 9);
    TIFFDirEntry de = f.classicEntry();
    double v = -1.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_EQ(v, 0.0);
}

TEST(DirreadRational, SwabbedFileDecodesSameValue)
{
    // Big-endian file on a little-endian host sets TIFF_SWAB; on a
    // big-endian host "wb" is native, so use "wl" there.
    const uint16_t probe = 1;
    const bool hostLittle = *reinterpret_cast<const uint8_t *>(&probe) == 1;
    Fixture f;
    ASSERT_TRUE(f.open(hostLittle ? "wb" : "wl"));
    ASSERT_TRUE(f.tif->tif_flags & TIFF_SWAB);
    f.putWords(1, 2);
    TIFFDirEntry de = f.classicEntry();
    double v = -1.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 0.5);

    f.putWords(22, 7);
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 22.0 / 7.0);
}

TEST(DirreadRational, ReadFailureReturnsIoAndLeavesOutput)
{
    Fixture f;
    ASSERT_TRUE(f.open("w"));
    f.putWords(1, 2);
    TIFFDirEntry de = f.classicEntry();
    de.tdir_offset.toff_long = 0x7FFFFFF0u; // far beyond end of file
    double v = 42.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrIo);
    EXPECT_EQ(v, 42.0);
}

TEST(DirreadRational, BigTiffInline)
{
    Fixture f;
    ASSERT_TRUE(f.open("w8"));
    ASSERT_TRUE(f.tif->tif_flags & TIFF_BIGTIFF);
    TIFFDirEntry de = f.bigEntry(3, 4);
    double v = -1.0;
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_DOUBLE_EQ(v, 0.75);
    de = f.bigEntry(3, 0);
    EXPECT_EQ(_TIFFReadDirEntryCheckedRational(f.tif, &de, &v),
              TIFFReadDirEntryErrOk);
    EXPECT_EQ(v, 0.0);
}

/* ------------------------------------------------------------------ */
/* Classifying strile lookup failures                                  */
/* ------------------------------------------------------------------ */

/*
 * A strile lookup that loads a lazy metadata page tells a seek or client
 * read failure, which a later lookup can get past, from an error in the
 * file, which every later lookup repeats.  Callers that remember failures
 * (the OJPEG scan search) remember only the second kind.
 */
constexpr uint32_t kLazyStrips = 2500;

/* Write a one-row-per-strip image with kLazyStrips strips: its offset and
 * byte-count arrays span several 4096-byte pages.  `mode` is the TIFFOpen()
 * mode, "w" for classic TIFF or "w8" for BigTIFF. */
void writeManyStrips(MemoryTiff &mem, const char *mode = "w")
{
    ErrorCapture cap;
    TIFF *tif = mem.open(mode, cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4u), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLazyStrips), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1u), 1);
    uint8_t row[4] = {1, 2, 3, 4};
    for (uint32_t i = 0; i < kLazyStrips; i++)
    {
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, i, row, sizeof row),
                  static_cast<tmsize_t>(sizeof row));
    }
    TIFFClose(tif);
    ASSERT_TRUE(cap.errors().empty());
}

TEST(StrileStatus, LazyReadFailureIsIoError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    TIFFStrileStatus status = TIFF_STRILE_DATA_ERROR;
    const uint64_t first = _TIFFGetStrileOffsetWithStatus(tif, 0, &status);
    EXPECT_EQ(status, TIFF_STRILE_OK);
    EXPECT_NE(first, 0u);

    /* Strile kLazyStrips - 1 is on another page, not yet loaded. */
    mem.failReadsAfter(0);
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_IO_ERROR);
    int err = 0;
    EXPECT_EQ(TIFFGetStrileOffsetWithErr(tif, kLazyStrips - 1, &err), 0u);
    EXPECT_EQ(err, 1);

    mem.resetFaults();
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips - 1, &status),
              first + uint64_t{4} * (kLazyStrips - 1));
    EXPECT_EQ(status, TIFF_STRILE_OK);
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              4u);
    EXPECT_EQ(status, TIFF_STRILE_OK);
    TIFFClose(tif);
}

TEST(StrileStatus, LazySeekFailureIsIoError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    mem.failSeeksAfter(0);
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_IO_ERROR);
    mem.resetFaults();
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              4u);
    EXPECT_EQ(status, TIFF_STRILE_OK);
    TIFFClose(tif);
}

/* A client may report an I/O error by returning zero or a short count, as
 * the native Windows backend returns zero: for a page within the file,
 * that is an I/O error too. */
void expectIncompleteLazyReadIsIoError(tmsize_t result)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    mem.failReadsAfter(0, result);
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_IO_ERROR);
    mem.resetFaults();
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              4u);
    EXPECT_EQ(status, TIFF_STRILE_OK);
    TIFFClose(tif);
}

TEST(StrileStatus, LazyZeroReadIsIoError)
{
    expectIncompleteLazyReadIsIoError(0);
}

TEST(StrileStatus, LazyShortReadIsIoError)
{
    expectIncompleteLazyReadIsIoError(2);
}

/* An array that runs past the end of the file gives a short read each
 * time: a data error, not an I/O error. */
TEST(StrileStatus, LazyArrayPastEndOfFileIsDataError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_FALSE(tif->tif_flags & TIFF_BIGTIFF);
    ASSERT_FALSE(tif->tif_flags & TIFF_SWAB);
    ASSERT_GT(tif->tif_dir.td_stripoffset_entry.tdir_count, 4u);
    tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long =
        static_cast<uint32_t>(mem.data().size() - 8);
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_DATA_ERROR);
    TIFFClose(tif);
}

/* A page beyond the range a seek can reach (2**63 - 1) is refused by the
 * library without calling the client: a data error, not an I/O error. */
TEST(StrileStatus, LazyPageBeyondSeekRangeIsDataError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem, "w8"));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(tif->tif_flags & TIFF_BIGTIFF);
    ASSERT_FALSE(tif->tif_flags & TIFF_SWAB);
    ASSERT_GT(tif->tif_dir.td_stripoffset_entry.tdir_count, 4u);
    tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long8 =
        static_cast<uint64_t>(INT64_MAX) - 4;
    const uint64_t seeksBefore = mem.seekCalls();
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_DATA_ERROR);
    EXPECT_EQ(mem.seekCalls(), seeksBefore);
    TIFFClose(tif);
}

/* The native size procedures return zero when the query fails.  An open
 * TIFF file is never empty, so that means the size is unknown, not that
 * the page lies past the end: the failure may still be retried. */
TEST(StrileStatus, LazyReadFailureWithUnknownSizeIsIoError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    mem.failReadsAfter(0, 0);
    mem.failSizeQueries();
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_IO_ERROR);
    mem.resetFaults();
    EXPECT_EQ(_TIFFGetStrileByteCountWithStatus(tif, kLazyStrips - 1, &status),
              4u);
    EXPECT_EQ(status, TIFF_STRILE_OK);
    TIFFClose(tif);
}

/* A page beyond the seek range fails every time, whether or not the file
 * size is known. */
TEST(StrileStatus, LazyPageBeyondSeekRangeIsDataErrorWithUnknownSize)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem, "w8"));
    ErrorCapture cap;
    TIFF *tif = mem.open("rO", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_TRUE(tif->tif_flags & TIFF_BIGTIFF);
    ASSERT_FALSE(tif->tif_flags & TIFF_SWAB);
    tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long8 =
        static_cast<uint64_t>(INT64_MAX) - 4;
    mem.failSizeQueries();
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips - 1, &status),
              0u);
    EXPECT_EQ(status, TIFF_STRILE_DATA_ERROR);
    mem.resetFaults();
    TIFFClose(tif);
}

TEST(StrileStatus, OutOfRangeStrileIsDataError)
{
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeManyStrips(mem));
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    TIFFStrileStatus status = TIFF_STRILE_OK;
    EXPECT_EQ(_TIFFGetStrileOffsetWithStatus(tif, kLazyStrips, &status), 0u);
    EXPECT_EQ(status, TIFF_STRILE_DATA_ERROR);
    TIFFClose(tif);
}

} // namespace
