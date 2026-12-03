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

} // namespace
