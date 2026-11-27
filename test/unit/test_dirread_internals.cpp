// Unit tests for the static range-check helpers in tif_dirread.c.
//
// This translation unit #includes libtiff/tif_dirread.c directly (compiled
// as C++) so the tests can call its static functions.  The pattern works
// because this object precedes the libtiff static archive on the link line
// and defines every symbol tif_dirread.c.o provides, so the linker never
// pulls that archive member (no duplicate symbols).  Caveats: tests must be
// linked statically against the archive, unity builds must stay disabled for
// this target, and the included file must remain compilable as C++.  See
// docs/superpowers/specs/2026-11-27-unit-tests-design.md.

#include "tif_dirread.c" // NOLINT(bugprone-suspicious-include)

#include <gtest/gtest.h>

#include <cstdint>

namespace
{

constexpr TIFFReadDirEntryErr kOk = TIFFReadDirEntryErrOk;
constexpr TIFFReadDirEntryErr kRange = TIFFReadDirEntryErrRange;

TEST(DirreadCheckRange, ByteSbyte)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(-128), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(-1), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(127), kOk);
}

TEST(DirreadCheckRange, ByteShort)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(255), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(256), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(UINT16_MAX), kRange);
}

TEST(DirreadCheckRange, ByteLong8)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(255), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(256), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(UINT64_MAX), kRange);
}

TEST(DirreadCheckRange, SbyteByte)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(127), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(128), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(255), kRange);
}

TEST(DirreadCheckRange, ShortLong)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(65535), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(65536), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(UINT32_MAX), kRange);
}

TEST(DirreadCheckRange, LongSlong8)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(-1), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(INT64_MIN), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8((int64_t)UINT32_MAX), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8((int64_t)UINT32_MAX + 1),
              kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(INT64_MAX), kRange);
}

} // namespace
