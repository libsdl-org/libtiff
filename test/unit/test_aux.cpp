// Unit tests for the checked arithmetic and clamping helpers in tif_aux.c.
// These are characterization tests of existing behaviour.

#include "tiff_test_support.h"
#include "tiffiop.h"
#include <climits>
#include <gtest/gtest.h>

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace
{

using tifftest::GlobalDiagnostics;
using tifftest::isDiag;

// Hide a size argument's value from the compiler.  The checked allocators
// carry allocation-size attributes, so GCC diagnoses deliberately invalid
// constant sizes (-Walloc-size-larger-than) in the tests that pass them.
tmsize_t opaque(tmsize_t v)
{
    volatile tmsize_t hidden = v;
    return hidden;
}

// A writable in-memory TIFF whose diagnostics are captured.  The TIFF
// handle is only used by the functions under test for error reporting.
class AuxTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        tif_ = mem_.open("w", capture_.options());
        ASSERT_NE(tif_, nullptr);
    }

    void TearDown() override
    {
        if (tif_)
        {
            TIFFClose(tif_);
        }
    }

    tifftest::ErrorCapture capture_;
    tifftest::MemoryTiff mem_;
    TIFF *tif_ = nullptr;
};

} // namespace

/* ---- _TIFFMultiply32 ------------------------------------------------- */

TEST_F(AuxTest, Multiply32Normal)
{
    EXPECT_EQ(_TIFFMultiply32(tif_, 6, 7, "mod"), 42u);
    EXPECT_EQ(_TIFFMultiply32(tif_, 0, 12345, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply32(tif_, 12345, 0, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply32(tif_, UINT32_MAX, 1, "mod"), UINT32_MAX);
    EXPECT_EQ(_TIFFMultiply32(tif_, 65536, 65535, "mod"), 0xFFFF0000u);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Multiply32Overflow)
{
    EXPECT_EQ(_TIFFMultiply32(tif_, 65536, 65536, "Mult32Module"), 0u);
    EXPECT_TRUE(capture_.errorsContain("Mult32Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFMultiply32(tif_, UINT32_MAX, 2, "Mult32Module"), 0u);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST(AuxNullTiff, Multiply32NullTiffNoCrash)
{
    // With no TIFF handle the overflow diagnostic goes to the process
    // global handler: capture it there.
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFMultiply32(nullptr, 3, 4, "mod"), 12u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_EQ(_TIFFMultiply32(nullptr, UINT32_MAX, 2, "mod"), 0u);
    ASSERT_EQ(GlobalDiagnostics::errors().size(), 1u);
    EXPECT_TRUE(
        isDiag(GlobalDiagnostics::errors()[0], "mod", {"Integer overflow"}));
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFMultiply64 ------------------------------------------------- */

TEST_F(AuxTest, Multiply64Normal)
{
    EXPECT_EQ(_TIFFMultiply64(tif_, 6, 7, "mod"), 42u);
    EXPECT_EQ(_TIFFMultiply64(tif_, 0, UINT64_MAX, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_MAX, 1, "mod"), UINT64_MAX);
    EXPECT_EQ(
        _TIFFMultiply64(tif_, UINT64_C(1) << 32, UINT64_C(1) << 31, "mod"),
        UINT64_C(1) << 63);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Multiply64Overflow)
{
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_C(1) << 32, UINT64_C(1) << 32,
                              "Mult64Module"),
              0u);
    EXPECT_TRUE(capture_.errorsContain("Mult64Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_MAX, 2, "Mult64Module"), 0u);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST(AuxNullTiff, Multiply64NullTiffNoCrash)
{
    // As for _TIFFMultiply32: the diagnostic goes to the global handler.
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFMultiply64(nullptr, 3, 4, "mod"), 12u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_EQ(_TIFFMultiply64(nullptr, UINT64_MAX, 2, "mod"), 0u);
    ASSERT_EQ(GlobalDiagnostics::errors().size(), 1u);
    EXPECT_TRUE(
        isDiag(GlobalDiagnostics::errors()[0], "mod", {"Integer overflow"}));
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFAdd64 ------------------------------------------------------ */

TEST_F(AuxTest, Add64Normal)
{
    EXPECT_EQ(_TIFFAdd64(tif_, 1, 2, "mod"), 3u);
    EXPECT_EQ(_TIFFAdd64(tif_, 0, 0, "mod"), 0u);
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 0, "mod"), UINT64_MAX);
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX - 5, 5, "mod"), UINT64_MAX);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Add64OverflowReportsError)
{
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 1, "Add64Module"), 0u);
    EXPECT_TRUE(capture_.errorsContain("Add64Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
}

TEST_F(AuxTest, Add64OverflowNullWhereIsSilent)
{
    // With a NULL module string no error is reported, but the result is
    // still 0.
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 1, nullptr), 0u);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST(AuxNullTiff, Add64NullTiffIsSilent)
{
    // Unlike the multiply functions, a NULL tif suppresses the error.
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFAdd64(nullptr, 1, 2, "mod"), 3u);
    EXPECT_EQ(_TIFFAdd64(nullptr, UINT64_MAX, 1, "mod"), 0u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFClampDoubleToFloat ----------------------------------------- */

TEST(AuxClamp, DoubleToFloatInRange)
{
    EXPECT_EQ(_TIFFClampDoubleToFloat(0.0), 0.0f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(1.5), 1.5f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-2.25), -2.25f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(static_cast<double>(FLT_MAX)), FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-static_cast<double>(FLT_MAX)), -FLT_MAX);
}

TEST(AuxClamp, DoubleToFloatOutOfRange)
{
    EXPECT_EQ(_TIFFClampDoubleToFloat(1e300), FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-1e300), -FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(static_cast<double>(FLT_MAX) * 2.0),
              FLT_MAX);
    // Infinities are clamped to the finite extremes.
    EXPECT_EQ(_TIFFClampDoubleToFloat(std::numeric_limits<double>::infinity()),
              FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-std::numeric_limits<double>::infinity()),
              -FLT_MAX);
}

TEST(AuxClamp, DoubleToFloatNaNPropagates)
{
    // NaN fails both range comparisons and passes through the cast.
    EXPECT_TRUE(std::isnan(
        _TIFFClampDoubleToFloat(std::numeric_limits<double>::quiet_NaN())));
}

/* ---- _TIFFClampDoubleToUInt32 ---------------------------------------- */

TEST(AuxClamp, DoubleToUInt32InRange)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(0.0), 0u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(12345.0), 12345u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(3.99), 3u); // truncates
    EXPECT_EQ(_TIFFClampDoubleToUInt32(4294967295.0), UINT32_MAX);
}

TEST(AuxClamp, DoubleToUInt32Negative)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(-1.0), 0u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(-1e300), 0u);
    EXPECT_EQ(
        _TIFFClampDoubleToUInt32(-std::numeric_limits<double>::infinity()), 0u);
}

TEST(AuxClamp, DoubleToUInt32TooLarge)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(4294967296.0), UINT32_MAX);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(1e300), UINT32_MAX);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(std::numeric_limits<double>::infinity()),
              UINT32_MAX);
}

TEST(AuxClamp, DoubleToUInt32NaNIsMax)
{
    EXPECT_EQ(
        _TIFFClampDoubleToUInt32(std::numeric_limits<double>::quiet_NaN()),
        UINT32_MAX);
}

/* ---- _TIFFMultiplySSize ---------------------------------------------- */

TEST_F(AuxTest, MultiplySSizeNormal)
{
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 6, 7, "mod"), 42);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, TIFF_TMSIZE_T_MAX, 1, "mod"),
              TIFF_TMSIZE_T_MAX);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 1, TIFF_TMSIZE_T_MAX, "mod"),
              TIFF_TMSIZE_T_MAX);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, MultiplySSizeZeroAndNegativeRejected)
{
    /* A zero operand is rejected silently, as by _TIFFMultiply32/64():
     * it is usually a size that has already failed and been reported
     * (issue #1011).  Only negative operands are reported. */
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 0, 5, "SSizeMod"), 0);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 5, 0, "SSizeMod"), 0);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 0, 0, "SSizeMod"), 0);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 0, -1, "SSizeMod"), 0);
    EXPECT_TRUE(capture_.errors().empty());
    EXPECT_EQ(_TIFFMultiplySSize(tif_, -1, 5, "SSizeMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Invalid argument"));
    EXPECT_TRUE(capture_.errorsContain("SSizeMod"));
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 5, -1, "SSizeMod"), 0);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST_F(AuxTest, MultiplySSizeChainedFailureReportsOnce)
{
    /* An overflow fed into a second multiplication is reported once,
     * not again as an invalid argument (issue #1011). */
    const tmsize_t first =
        _TIFFMultiplySSize(tif_, TIFF_TMSIZE_T_MAX, 2, "SSizeMod");
    EXPECT_EQ(first, 0);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, first, 4, "SSizeMod"), 0);
    ASSERT_EQ(capture_.errors().size(), 1u);
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
}

TEST_F(AuxTest, MultiplySSizeOverflow)
{
    EXPECT_EQ(_TIFFMultiplySSize(tif_, TIFF_TMSIZE_T_MAX, 2, "SSizeMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFMultiplySSize(tif_, 2, TIFF_TMSIZE_T_MAX, "SSizeMod"), 0);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST_F(AuxTest, MultiplySSizeNullWhereIsSilent)
{
    EXPECT_EQ(_TIFFMultiplySSize(tif_, -1, 5, nullptr), 0);
    EXPECT_EQ(_TIFFMultiplySSize(tif_, TIFF_TMSIZE_T_MAX, 2, nullptr), 0);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST(AuxNullTiff, MultiplySSizeNullTiffIsSilent)
{
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFMultiplySSize(nullptr, 3, 4, "mod"), 12);
    EXPECT_EQ(_TIFFMultiplySSize(nullptr, 0, 4, "mod"), 0);
    EXPECT_EQ(_TIFFMultiplySSize(nullptr, TIFF_TMSIZE_T_MAX, 2, "mod"), 0);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFAddSSize --------------------------------------------------- */

TEST_F(AuxTest, AddSSizeNormal)
{
    EXPECT_EQ(_TIFFAddSSize(tif_, 1, 2, "mod"), 3);
    EXPECT_EQ(_TIFFAddSSize(tif_, 0, 0, "mod"), 0);
    EXPECT_EQ(_TIFFAddSSize(tif_, TIFF_TMSIZE_T_MAX, 0, "mod"),
              TIFF_TMSIZE_T_MAX);
    EXPECT_EQ(_TIFFAddSSize(tif_, TIFF_TMSIZE_T_MAX - 5, 5, "mod"),
              TIFF_TMSIZE_T_MAX);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, AddSSizeNegativeRejected)
{
    EXPECT_EQ(_TIFFAddSSize(tif_, -1, 2, "AddSMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Invalid argument"));
    EXPECT_TRUE(capture_.errorsContain("AddSMod"));
    EXPECT_EQ(_TIFFAddSSize(tif_, 2, -1, "AddSMod"), 0);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST_F(AuxTest, AddSSizeOverflow)
{
    EXPECT_EQ(_TIFFAddSSize(tif_, TIFF_TMSIZE_T_MAX, 1, "AddSMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(capture_.errors().size(), 1u);
}

TEST_F(AuxTest, AddSSizeNullWhereIsSilent)
{
    EXPECT_EQ(_TIFFAddSSize(tif_, -1, 2, nullptr), 0);
    EXPECT_EQ(_TIFFAddSSize(tif_, TIFF_TMSIZE_T_MAX, 1, nullptr), 0);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST(AuxNullTiff, AddSSizeNullTiffIsSilent)
{
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFAddSSize(nullptr, 1, 2, "mod"), 3);
    EXPECT_EQ(_TIFFAddSSize(nullptr, -1, 2, "mod"), 0);
    EXPECT_EQ(_TIFFAddSSize(nullptr, TIFF_TMSIZE_T_MAX, 1, "mod"), 0);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFCastUInt64ToSSize / ToUInt32 ------------------------------- */

TEST_F(AuxTest, CastUInt64ToSSize)
{
    EXPECT_EQ(_TIFFCastUInt64ToSSize(tif_, 0, "mod"), 0);
    EXPECT_EQ(_TIFFCastUInt64ToSSize(tif_, 12345, "mod"), 12345);
    EXPECT_EQ(_TIFFCastUInt64ToSSize(
                  tif_, static_cast<uint64_t>(TIFF_TMSIZE_T_MAX), "mod"),
              TIFF_TMSIZE_T_MAX);
    EXPECT_TRUE(capture_.errors().empty());

    EXPECT_EQ(
        _TIFFCastUInt64ToSSize(
            tif_, static_cast<uint64_t>(TIFF_TMSIZE_T_MAX) + 1, "CastMod"),
        0);
    EXPECT_TRUE(capture_.errorsContain("CastMod"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFCastUInt64ToSSize(tif_, UINT64_MAX, nullptr), 0);
    EXPECT_EQ(capture_.errors().size(), 1u);
}

TEST(AuxNullTiff, CastUInt64ToSSizeNullTiffIsSilent)
{
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFCastUInt64ToSSize(nullptr, 7, "mod"), 7);
    EXPECT_EQ(_TIFFCastUInt64ToSSize(nullptr, UINT64_MAX, "mod"), 0);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

TEST_F(AuxTest, CastUInt64ToUInt32)
{
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(tif_, 0, "mod"), 0u);
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(tif_, UINT32_MAX, "mod"), UINT32_MAX);
    EXPECT_TRUE(capture_.errors().empty());

    EXPECT_EQ(_TIFFCastUInt64ToUInt32(tif_, UINT64_C(1) << 32, "Cast32Mod"),
              0u);
    EXPECT_TRUE(capture_.errorsContain("Cast32Mod"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(tif_, UINT64_MAX, nullptr), 0u);
    EXPECT_EQ(capture_.errors().size(), 1u);
}

TEST(AuxNullTiff, CastUInt64ToUInt32NullTiffIsSilent)
{
    GlobalDiagnostics diag;
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(nullptr, 7, "mod"), 7u);
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(nullptr, UINT64_MAX, "mod"), 0u);
    EXPECT_TRUE(GlobalDiagnostics::errors().empty());
    EXPECT_TRUE(GlobalDiagnostics::warnings().empty());
}

/* ---- _TIFFComputeRowOffset ------------------------------------------- */

TEST_F(AuxTest, ComputeRowOffset)
{
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, 100, 3, "mod"), 300);
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, 1, 1, "mod"), 1);
    // Row zero returns zero without validating the stride.
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, 100, 0, "mod"), 0);
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, -5, 0, "mod"), 0);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, ComputeRowOffsetRejected)
{
    /* A zero stride (an already-failed scanline size) is rejected
     * silently, as by _TIFFMultiplySSize() (issue #1011). */
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, 0, 3, "RowMod"), 0);
    EXPECT_TRUE(capture_.errors().empty());
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, -1, 3, "RowMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Invalid argument"));
    EXPECT_EQ(_TIFFComputeRowOffset(tif_, TIFF_TMSIZE_T_MAX, 2, "RowMod"), 0);
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(capture_.errors().size(), 2u);
}

/* ---- _TIFFComputeBitOffset ------------------------------------------- */

TEST_F(AuxTest, ComputeBitOffset)
{
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, 10, 3, 8, "mod"), 240u);
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, 1, 1, 1, "mod"), 1u);
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, 0, 3, 8, "mod"), 0u);
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, UINT32_MAX, 4, 16, "mod"),
              static_cast<uint64_t>(UINT32_MAX) * 4 * 16);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, ComputeBitOffsetZeroFactors)
{
    // Zero samples-per-pixel or bits-per-sample gives zero, silently.
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, 10, 0, 8, "mod"), 0u);
    EXPECT_EQ(_TIFFComputeBitOffset(tif_, 10, 3, 0, "mod"), 0u);
    EXPECT_TRUE(capture_.errors().empty());
}

/* ---- _TIFFComputeRowSize64 ------------------------------------------- */

TEST_F(AuxTest, ComputeRowSize64)
{
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 8, 1, 1, "mod"), 1u);
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 9, 1, 1, "mod"), 2u); // rounds up
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 10, 3, 8, "mod"), 30u);
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 3, 3, 4, "mod"), 5u); // 36 bits
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, UINT32_MAX, 4, 16, "mod"),
              static_cast<uint64_t>(UINT32_MAX) * 8);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, ComputeRowSize64ZeroGeometry)
{
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 0, 3, 8, "mod"), 0u);
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 10, 0, 8, "mod"), 0u);
    EXPECT_EQ(_TIFFComputeRowSize64(tif_, 10, 3, 0, "mod"), 0u);
    EXPECT_TRUE(capture_.errors().empty());
}

/* ---- _TIFFSeekOK ----------------------------------------------------- */

TEST_F(AuxTest, SeekOKWithinAndBeyondBuffer)
{
    mem_.data().assign(100, 0);
    EXPECT_NE(_TIFFSeekOK(tif_, 0), 0);
    EXPECT_NE(_TIFFSeekOK(tif_, 50), 0);
    EXPECT_NE(_TIFFSeekOK(tif_, 100), 0);
    // The in-memory client allows seeking past the end.
    EXPECT_NE(_TIFFSeekOK(tif_, 1000000), 0);
}

TEST_F(AuxTest, SeekOKHugeOffsetRejected)
{
    const toff_t limit = UINT64_MAX / 2;
    EXPECT_NE(_TIFFSeekOK(tif_, limit), 0);
    EXPECT_EQ(_TIFFSeekOK(tif_, limit + 1), 0);
    EXPECT_EQ(_TIFFSeekOK(tif_, UINT64_MAX), 0);
}

/* ---- _TIFFCheckMalloc / _TIFFCheckRealloc ---------------------------- */

TEST_F(AuxTest, CheckMallocNormal)
{
    void *p = _TIFFCheckMalloc(tif_, 10, 4, "test buffer");
    ASSERT_NE(p, nullptr);
    memset(p, 0xA5, 40);
    _TIFFfreeExt(tif_, p);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, CheckMallocZeroRejected)
{
    EXPECT_EQ(_TIFFCheckMalloc(tif_, 0, 4, "zero count"), nullptr);
    EXPECT_TRUE(capture_.errorsContain("Failed to allocate memory for zero"));
    EXPECT_EQ(_TIFFCheckMalloc(tif_, 4, 0, "zero size"), nullptr);
    EXPECT_EQ(_TIFFCheckMalloc(tif_, opaque(-1), 4, "negative"), nullptr);
    EXPECT_EQ(capture_.errors().size(), 3u);
}

TEST_F(AuxTest, CheckMallocOverflowRejected)
{
    EXPECT_EQ(
        _TIFFCheckMalloc(tif_, opaque(TIFF_TMSIZE_T_MAX), 2, "huge array"),
        nullptr);
    EXPECT_TRUE(capture_.errorsContain("Failed to allocate memory for huge"));
    // Only the allocation diagnostic is emitted, not the arithmetic one.
    EXPECT_FALSE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(capture_.errors().size(), 1u);
}

TEST_F(AuxTest, CheckReallocGrowsAndPreserves)
{
    auto *p = static_cast<unsigned char *>(
        _TIFFCheckRealloc(tif_, nullptr, 4, 1, "buf"));
    ASSERT_NE(p, nullptr);
    for (int i = 0; i < 4; i++)
    {
        p[i] = static_cast<unsigned char>(i + 1);
    }
    p = static_cast<unsigned char *>(_TIFFCheckRealloc(tif_, p, 64, 1, "buf"));
    ASSERT_NE(p, nullptr);
    for (int i = 0; i < 4; i++)
    {
        EXPECT_EQ(p[i], i + 1);
    }
    _TIFFfreeExt(tif_, p);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, CheckReallocFailureKeepsOriginal)
{
    void *p = _TIFFCheckMalloc(tif_, 8, 1, "buf");
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(_TIFFCheckRealloc(tif_, p, opaque(TIFF_TMSIZE_T_MAX), 2, "big"),
              nullptr);
    EXPECT_TRUE(capture_.errorsContain("Failed to allocate memory for big"));
    // The original block is untouched and still owned by the caller.
    _TIFFfreeExt(tif_, p);
}

/* ===================================================================== */
/* ported from test/test_overflow_ext.c                                  */
/*                                                                       */
/* The overflow flag of the *Ext() checked arithmetic functions and of   */
/* _TIFFComputeTileExt(): an overflow returns 0, sets the flag and       */
/* reports exactly one error; an exact result leaves the flag alone and  */
/* reports nothing; the flag is never reset, so a chain of operations    */
/* can share it; a NULL flag is accepted; the functions without the      */
/* flag are unchanged.                                                   */
/* ===================================================================== */

TEST_F(AuxTest, ExtArithmeticFlagAndErrorContract)
{
    bool ovf;
    auto errorsBefore = [&] { return capture_.errors().size(); };

    /* Exact results leave the flag alone and report nothing. */
    size_t n = errorsBefore();
    ovf = false;
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 3, 5, "test", &ovf), 15u);
    EXPECT_FALSE(ovf);
    /* A zero product is not an overflow. */
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 0, 5, "test", &ovf), 0u);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 5, 0, "test", &ovf), 0u);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 65535, 65537, "test", &ovf), UINT32_MAX);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(capture_.errors().size(), n);

    /* An overflow returns 0, sets the flag and reports one error. */
    n = errorsBefore();
    ovf = false;
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 65536, 65536, "test", &ovf), 0u);
    EXPECT_TRUE(ovf);
    EXPECT_EQ(capture_.errors().size(), n + 1);

    n = errorsBefore();
    ovf = false;
    EXPECT_EQ(_TIFFAdd64Ext(tif_, 0, 0, "test", &ovf), 0u);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(_TIFFAdd64Ext(tif_, UINT64_MAX - 1, 1, "test", &ovf), UINT64_MAX);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(capture_.errors().size(), n);
    ovf = false;
    EXPECT_EQ(_TIFFAdd64Ext(tif_, UINT64_MAX, 1, "test", &ovf), 0u);
    EXPECT_TRUE(ovf);
    EXPECT_EQ(capture_.errors().size(), n + 1);

    n = errorsBefore();
    ovf = false;
    EXPECT_EQ(_TIFFCastUInt64ToUInt32Ext(tif_, UINT32_MAX, "test", &ovf),
              UINT32_MAX);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(capture_.errors().size(), n);
    ovf = false;
    EXPECT_EQ(_TIFFCastUInt64ToUInt32Ext(tif_, (uint64_t)UINT32_MAX + 1, "test",
                                         &ovf),
              0u);
    EXPECT_TRUE(ovf);
    EXPECT_EQ(capture_.errors().size(), n + 1);

    /* The flag is never reset, so a chain of operations can share it. */
    ovf = false;
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 65536, 65536, "test", &ovf), 0u);
    EXPECT_EQ(_TIFFAdd64Ext(tif_, 2, 3, "test", &ovf), 5u);
    EXPECT_TRUE(ovf);

    /* A NULL flag is accepted, and the functions without it are
     * unchanged. */
    EXPECT_EQ(_TIFFMultiply32Ext(tif_, 65536, 65536, "test", nullptr), 0u);
    EXPECT_EQ(_TIFFMultiply32(tif_, 65536, 65536, "test"), 0u);
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 1, "test"), 0u);
    EXPECT_EQ(_TIFFCastUInt64ToUInt32(tif_, (uint64_t)UINT32_MAX + 1, "test"),
              0u);
}

TEST_F(AuxTest, ComputeTileExtFlagsTileNumberOverflow)
{
    bool ovf;
    /* 17 tiles of 16x16 per row. */
    TIFFSetField(tif_, TIFFTAG_IMAGEWIDTH, 17 * 16);
    TIFFSetField(tif_, TIFFTAG_IMAGELENGTH, 16);
    TIFFSetField(tif_, TIFFTAG_TILEWIDTH, 16);
    TIFFSetField(tif_, TIFFTAG_TILELENGTH, 16);

    /* Tile 0 is a valid result, not an overflow. */
    size_t n = capture_.errors().size();
    ovf = false;
    EXPECT_EQ(_TIFFComputeTileExt(tif_, 0, 0, 0, 0, &ovf), 0u);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(_TIFFComputeTileExt(tif_, 16 * 16, 0, 0, 0, &ovf), 16u);
    EXPECT_FALSE(ovf);
    EXPECT_EQ(capture_.errors().size(), n);

    /* 17 * 0x0FFFFFF0 tiles do not fit in uint32_t. */
    TIFFSetField(tif_, TIFFTAG_IMAGELENGTH, 0xFFFFFF00U);
    n = capture_.errors().size();
    ovf = false;
    EXPECT_EQ(_TIFFComputeTileExt(tif_, 0, 0xFFFFFE00U, 0, 0, &ovf), 0u);
    EXPECT_TRUE(ovf);
    EXPECT_EQ(capture_.errors().size(), n + 1);
    EXPECT_EQ(TIFFComputeTile(tif_, 0, 0xFFFFFE00U, 0, 0), 0u);

    /* Leave the handle in a state that can be closed. */
    TIFFSetField(tif_, TIFFTAG_IMAGELENGTH, 16);
}

/* ===================================================================== */
/* ported from test/test_parse_uint32.c                                  */
/*                                                                       */
/* _TIFFParseUInt32(), the private parser for the                        */
/* LIBTIFF_STRILE_ARRAY_MAX_RESIZE_COUNT and                             */
/* LIBTIFF_JPEG_MAX_ALLOWED_SCAN_NUMBER environment variables: invalid,  */
/* negative and out-of-range input gives the default value.              */
/* ===================================================================== */

TEST(ParseUInt32, ValidMalformedNegativeAndOutOfRangeInput)
{
    struct Case
    {
        const char *str;
        uint32_t maxValue;
        uint32_t expected;
    };
    static const Case kCases[] = {
        /* Valid input. */
        {"0", UINT32_MAX, 0},
        {"100", UINT32_MAX, 100},
        {"  \t42", UINT32_MAX, 42},
        {"+42", UINT32_MAX, 42},
        {"0042", UINT32_MAX, 42},
        {"4294967295", UINT32_MAX, UINT32_MAX},
        {"2147483647", INT_MAX, INT_MAX},
        {"5", 5, 5},
        /* Missing or malformed input. */
        {nullptr, UINT32_MAX, 7},
        {"", UINT32_MAX, 7},
        {"   ", UINT32_MAX, 7},
        {"+", UINT32_MAX, 7},
        {"10x", UINT32_MAX, 7},
        {"10 ", UINT32_MAX, 7},
        {"0x10", UINT32_MAX, 7},
        /* Negative input, which strtoul() would wrap. */
        {"-0", UINT32_MAX, 7},
        {"-1", UINT32_MAX, 7},
        {" -1", UINT32_MAX, 7},
        {"-4294967295", UINT32_MAX, 7},
        {"-18446744073709551615", UINT32_MAX, 7},
        {"-18446744071562067969", INT_MAX, 7},
        /* Out of range. */
        {"4294967296", UINT32_MAX, 7},
        {"18446744073709551617", UINT32_MAX, 7},
        {"2147483648", INT_MAX, 7},
        {"6", 5, 7},
        {"1", 0, 7},
    };
    for (const Case &c : kCases)
    {
        EXPECT_EQ(_TIFFParseUInt32(c.str, 7, c.maxValue), c.expected)
            << "input \"" << (c.str ? c.str : "(null)") << "\" max "
            << c.maxValue;
    }
}
